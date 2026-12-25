"""Measure CPU and GPU zone overlap in the interior of a recorded flight."""
import argparse
import csv
from collections import defaultdict
from pathlib import Path
import subprocess

from native import read_json


def union(events, start, end):
    result = []
    for left, right in sorted(events):
        left, right = max(left, start), min(right, end)
        if right <= left:
            continue
        if result and left <= result[-1][1]:
            result[-1] = result[-1][0], max(right, result[-1][1])
        else:
            result.append((left, right))
    return result


def total(events):
    return sum(right - left for left, right in events)


def overlap(left, right):
    i = j = duration = 0
    while i < len(left) and j < len(right):
        a, b = left[i]
        c, d = right[j]
        duration += max(0, min(b, d) - max(a, c))
        if b < d:
            i += 1
        else:
            j += 1
    return duration


def export(tool, trace, flags, keep):
    with subprocess.Popen([tool, *flags, trace], stdout=subprocess.PIPE, text=True, encoding='utf-8',
                          errors='replace') as process:
        lines = csv.reader(process.stdout)
        header = next(lines)
        if header[0] != 'name':
            raise ValueError(f'Unsupported Tracy CSV schema: {header}')
        for row in lines:
            keep(row)
        if process.wait():
            raise RuntimeError(f'Tracy export failed for {trace}')


def measure(tool, trace, count, seconds):
    cpu = defaultdict(list)
    gpu = []
    names = ('WorldRenderer.Capture', 'WorldRenderer.Pack', 'TapeCompiler.Compile', 'Worker.Frame',
             'Frontend.Freeze', 'Frontend.WaitForGpu', 'Frontend.WaitForSubmission', 'Frontend.QueueCapacity')

    def cpu_row(row):
        name = row[0].removeprefix('Luciora.')
        if name in names:
            start, duration = map(int, row[3:5])
            cpu[name].append((start, start + duration))

    def gpu_row(row):
        start, duration = map(int, row[-2:])
        if duration > 0:
            gpu.append((start, start + duration))

    export(tool, trace, ['-u', '-f', 'Luciora.'], cpu_row)
    export(tool, trace, ['-g'], gpu_row)
    # The harness stops after the flight. One managed capture per world frame.
    markers = sorted(t[0] for t in cpu['WorldRenderer.Capture'])
    if len(markers) < count or not gpu:
        raise ValueError(f'Incomplete timeline {trace}')
    first, last = markers[-count], markers[-1]
    if abs((last - first) / 1e9 - seconds) > 1:
        raise ValueError(f'Flight duration mismatch in {trace}: {(last - first) / 1e9:.3f}s')
    start, end = first + 10**9, last - 10**9
    active = union(gpu, start, end)
    if not active or end <= start:
        raise ValueError('No calibrated GPU coverage')
    frames = sum(start <= t < end for t in markers)
    row = dict(session=trace.parent.name, frames=frames, seconds=(end - start) / 1e9,
               gpuZoneOccupancyPct=100 * total(active) / (end - start))
    for name in names:
        work = union(cpu[name], start, end)
        row[name + 'UsPerFrame'] = total(work) / frames / 1000
        row[name + 'Calls'] = len(work)
        if total(work):
            row[name + 'DuringGpuPct'] = 100 * overlap(work, active) / total(work)
    return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tool', type=Path, help='tracy-csvexport executable')
    parser.add_argument('folder', type=Path, help='Profile run from rhi_audit.py')
    args = parser.parse_args()
    rows = []
    for result in sorted(args.folder.glob('*/verified.json')):
        data = read_json(result)
        flight = data.get('flight')
        if not flight:
            continue
        trace = result.parent / 'frame.tracy'
        if trace.exists():
            rows.append(measure(args.tool, trace, flight['frames'], flight['seconds']))
    if not rows:
        parser.error('No verified Tracy captures')
    with (args.folder / 'overlap.csv').open('w', encoding='utf-8', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(k for row in rows for k in row)))
        writer.writeheader()
        writer.writerows(rows)


if __name__ == '__main__':
    main()
