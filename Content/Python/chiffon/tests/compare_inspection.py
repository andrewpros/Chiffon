"""Compare two inspection folders using stock Python. Only GPU timings may differ."""
import csv
from itertools import zip_longest
import json
from pathlib import Path
import sys


def measurements(folder):
    report = json.loads((folder / 'report.json').read_text(encoding='utf-8'))
    del report['gpu']
    for groups in report['cases'].values():
        for group in groups:
            if 'last' in group:
                del group['last']['gpu_ms']
    return report


def compare(before, after):
    config = measurements(before)['config']
    n = config['plan']['gravity']['frames']
    groups = len(config['cards'])
    expected = (1 + sum(v['frames'] for v in config['plan'].values())) * groups
    reused = count = 0
    with (before / 'frames.csv').open(newline='') as a, (after / 'frames.csv').open(newline='') as b:
        left, right = csv.reader(a), csv.reader(b)
        header = next(left)
        if next(right) != header or header[-1] != 'gpu_ms':
            raise AssertionError('Incompatible columns')
        for x, y in zip_longest(left, right):
            if not x or not y or len(x) != len(header) or len(y) != len(header):
                raise AssertionError(f'Incorrect row length at row {count + 1}')
            if x[:-1] != y[:-1]:
                diff = [(k, i, j) for k, i, j in zip(header[:-1], x, y) if i != j]
                raise AssertionError(f'Difference at {x[:6]}: {diff}')
            if x[0] != 'gravity' and config['plan'].get(x[0], {}).get('gravity') and int(x[1]) < n:
                if float(y[-1]) != -1:
                    raise AssertionError('Reused frame was timed as a new GPU dispatch')
                reused += 1
            count += 1
    if count != expected:
        raise AssertionError(f'Expected {expected} rows, got {count}')
    if measurements(before) != measurements(after):
        raise AssertionError('Different inspection settings, summaries or case results')
    if (before / 'inspection.html').read_bytes() != (after / 'inspection.html').read_bytes():
        raise AssertionError('Heatmaps differ')
    print(f'Matched {count} rows, {count // groups} frames, {reused // groups} reused, summaries and heatmaps')


if __name__ == '__main__':
    compare(Path(sys.argv[1]), Path(sys.argv[2]))
