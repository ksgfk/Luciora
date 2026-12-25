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
    window = next((item for item in samples(trace) if item['phase'] == 'flight'), None)
    if window is None:
        return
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
    # Depth timers measure only the extra passes, so the cost at K=0 is zero.
    result = []
    for key, phases in sorted(series.items()):
        if not all(k in phases for k in (1, 2, 4)):
            continue
        source, mode, window, profiled, build_id = key
        row = dict(source=source, mode=mode, window=window, profiled=profiled, buildId=build_id)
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
            identity_path = session / 'identity.json'
            if not identity_path.is_file():
                continue
            identity = read_json(identity_path)
            stats = read_json(verified)
            config = identity.get('config')
            if not isinstance(config, dict) or 'source' not in config or 'mode' not in identity:
                continue
            source = config['source']
            depth = identity.get('depth', 0)
            profiled = identity.get('profiler', False)
            build_id = identity.get('rhiBuildId', '')
            for phase in ('steady', 'flight'):
                if phase not in stats:
                    continue
                sample = stats[phase]
                group = (source, identity['mode'], phase, profiled, build_id)
                row = dict(session=folder.name + '/' + session.name, source=source, mode=identity['mode'],
                           window=phase, depth=depth, profiled=profiled, buildId=build_id,
                           luisaCommit=identity.get('luisaCommit', ''), **sample, **coverage(sample))
                if depth:
                    if not all(k in sample for k in ('depthPlanNsMean', 'depthRecordNsMean', 'depthGpuNsMean', 'depthCallsMean')):
                        raise ValueError(f'Missing depth measurement in {session}')
                    row['depthCpuUs'] = (sample['depthPlanNsMean'] + sample['depthRecordNsMean']) / 1000
                    row['depthGpuUs'] = sample['depthGpuNsMean'] / 1000
                    if min(row['depthCpuUs'], row['depthGpuUs'], row['depthCallsMean']) <= 0:
                        raise ValueError(f'Missing depth measurement in {session}')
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
