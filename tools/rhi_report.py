"""Reduce verified Tideworn runs. Retired batches are counted over complete windows."""
import argparse
import csv
from collections import defaultdict
from pathlib import Path
from statistics import median, linear_regression

from native import read_json


def samples(path):
    with path.open(encoding='utf-8', newline='') as stream:
        yield from csv.DictReader(stream)


def coverage(stats):
    # Source packets can be mixed. GPU counters are recorded after fallback selection.
    result = {}
    for kind in ('rigid', 'particle'):
        source = stats.get(kind + 'QuadsMean', 0)
        drawn = stats.get('gpu' + kind.title() + 'QuadsMean')
        if source and drawn is not None:
            result[kind + 'InstancedPct'] = 100 * drawn / source
    return result


def flight_trace(session):
    trace = session / 'windows.csv'
    if not trace.exists():
        return
    window = next(item for item in samples(trace) if item['phase'] == 'flight')
    start, end = int(window['startMs']), int(window['endMs'])
    buckets = defaultdict(list)
    for item in samples(session / 'memory.csv'):
        stamp = int(item['utcMs'])
        if start <= stamp < end:
            buckets[(stamp - start) // 5000].append(item)
    for bucket, items in sorted(buckets.items()):
        row = dict(session=session.parent.name + '/' + session.name, startSecond=bucket * 5)
        for field in ('workingSetBytes', 'sampledGpuDedicatedBytes', 'sampledGpuCommittedBytes'):
            values = [int(i[field]) / 2**20 for i in items if i.get(field)]
            if values:
                row[field + 'MiB'] = median(values)
                row[field + 'PeakMiB'] = max(values)
        yield row


def slopes(series):
    # Depth timers directly measure only the extra passes. Include K=0 as a zero-cost control.
    result = []
    for key, phases in sorted(series.items()):
        if not all(k in phases for k in (1, 2, 4)):
            continue
        row = dict(zip(('source', 'mode', 'window', 'pageMiB', 'indexed', 'profiled', 'buildId'), key))
        for field in ('depthCpuUs', 'depthGpuUs'):
            values = [0.0, *(median(r[field] for r in phases[k]) for k in (1, 2, 4))]
            fit = linear_regression([0, 1, 2, 4], values)
            row[field + 'Slope'] = fit.slope
            row[field + 'K4'] = values[-1]
        row['cpuUnder300us'] = row['depthCpuUsK4'] < 300
        result.append(row)
    return result


def reduce_runs(folders):
    table, memory = [], []
    series = defaultdict(lambda: defaultdict(list))
    for folder in folders:
        for verified in sorted(folder.glob('*/verified.json')):
            session = verified.parent
            identity = read_json(session / 'identity.json')
            stats = read_json(verified)
            source = identity['config']['source']
            for phase in ('steady', 'flight'):
                sample = stats[phase]
                depth = identity['depth']
                group = (source, identity['mode'], phase, identity.get('tagPageMiB', 32),
                         identity.get('indexedPages', False), identity['profiler'], identity.get('rhiBuildId', ''))
                row = dict(session=folder.name + '/' + session.name, source=source, mode=identity['mode'],
                           window=phase, depth=depth, pageMiB=group[3], indexed=group[4],
                           profiled=group[5], buildId=group[6], control=identity.get('control', 'normal'),
                           luisaCommit=identity.get('luisaCommit', ''), **sample, **coverage(sample))
                if depth:
                    row['depthCpuUs'] = (sample['depthPlanNsMean'] + sample['depthRecordNsMean']) / 1000
                    row['depthGpuUs'] = sample['depthGpuNsMean'] / 1000
                    if min(row['depthCpuUs'], row['depthGpuUs'], row['depthCallsMean']) <= 0:
                        raise ValueError(f'Missing depth measurement in {session}')
                    if row['control'] == 'normal':
                        series[group][depth].append(row)
                table.append(row)
            memory.extend(flight_trace(session))
    if not table:
        raise ValueError('No verified runs')
    return table, memory, slopes(series)


def write(path, rows):
    with path.open('w', encoding='utf-8', newline='') as stream:
        csv_file = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(k for row in rows for k in row)))
        csv_file.writeheader()
        csv_file.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folders', nargs='+', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    table, memory, fits = reduce_runs(args.folders)
    args.output.mkdir(parents=True, exist_ok=True)
    write(args.output / 'windows.csv', table)
    write(args.output / 'memory.csv', memory)
    write(args.output / 'depth.csv', fits)


if __name__ == '__main__':
    main()
