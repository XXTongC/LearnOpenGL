"""Validate six triplets of old threaded / new single / new threaded captures.

Run after measure_production_frames.ps1 -PreviousExe ... -Rounds 6.
Accept several directories with separate workloads. Each must contain
all six permutations for its workloads and the same executable hashes.
"""
from pathlib import Path
import argparse
import csv
import itertools
import re
import statistics

from analyze_production_frames import CASES, METRICS, check_run, require

VARIANTS = ('prior', 'single', 'threaded')
ORDER = ('prior single threaded', 'threaded single prior', 'single threaded prior',
         'prior threaded single', 'threaded prior single', 'single prior threaded')


def read_triplets(directories):
    stats, captures, intervals = {}, {}, {}
    versions, resolutions = set(), set()
    for directory in directories:
        version = tuple((directory / name).read_text().strip().lower()
                        for name in ('previous-SHA256.txt', 'SHA256.txt'))
        require(all(re.fullmatch('[a-f0-9]{64}', h) for h in version)
                and version[0] != version[1], f'{directory}: invalid versions')
        versions.add(version)
        names = [line.split()[0] for line in (directory / 'done.txt').read_text().splitlines()]
        cases = list(dict.fromkeys(name.rsplit('-', 2)[0] for name in names))
        require(cases and set(cases).issubset(CASES), f'{directory}: unknown cases')
        expected = [f'{case}-{r}-{variant}' for r, order in enumerate(ORDER, 1)
                    for case in cases for variant in order.split()]
        require(names == expected, f'{directory}: missing run or unexpected test order')
        for case, r in itertools.product(cases, range(1, 7)):
            for variant in VARIANTS:
                work = directory / f'{case}-{r}-{variant}'
                key = case, r, variant
                require(key not in stats, f'{key}: duplicate workload')
                mode = 'threaded' if variant == 'prior' else variant
                stats[key], captures[key], intervals[key] = check_run(work, case, mode)
                size = captures[key]['firstSize']
                resolutions.add(size)
                require(size == captures[key]['lastSize'], f'{work}: size change')
                log = (work / 'out.log').read_text(errors='replace')
                require('FrameCost ' not in log, f'{work}: profiler active')
                if variant != 'prior':
                    require(f'FrameSurface requested={size} actual={size}' in log,
                            f'{work}: framebuffer mismatch')
                require(captures[key] == captures[case, r, 'prior'], f'{work}: image/replay mismatch')
    require(len(versions) == len(resolutions) == 1, 'versions or resolution changed')
    return stats, captures, intervals


def summarize(stats):
    for case in dict.fromkeys(key[0] for key in stats):
        for metric in METRICS:
            data = {v: [stats[case, r, v][metric] for r in range(1, 7)] for v in VARIANTS}
            row = dict(case=case, metric=metric)
            for v, seq in data.items():
                row[v] = statistics.median(seq)
            for base in ('prior', 'single'):
                changes = [100*(a/b-1) for a, b in zip(data['threaded'], data[base])]
                row[base + 'DeltaPct'] = statistics.median(changes)
                row[base + 'Wins'] = sum(x > 0 if metric == 'fps' else x < 0 for x in changes)
            yield row


def save(path, rows):
    with path.open('w', encoding='utf-8-sig', newline='') as f:
        columns = list(dict.fromkeys(k for row in rows for k in row))
        writer = csv.DictWriter(f, fieldnames=columns)
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directories', type=Path, nargs='+')
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    stats, captures, intervals = read_triplets(args.directories)
    args.output.mkdir(parents=True, exist_ok=True)
    rows = list(summarize(stats))
    save(args.output / 'summary.csv', rows)
    save(args.output / 'runs.csv', [dict(case=c, round=r, variant=v, **s, **captures[c, r, v])
                                    for (c, r, v), s in stats.items()])
    with (args.output / 'intervals.csv').open('w', encoding='utf-8-sig', newline='') as f:
        writer = csv.writer(f)
        writer.writerow(['case', 'round', 'variant', 'frame', 'ms'])
        for key, seq in intervals.items():
            writer.writerows((*key, i, t) for i, t in enumerate(seq, 121))
    print('Validated', len(stats), 'runs and', sum(map(len, intervals.values())), 'intervals')
    for row in rows:
        print(row['case'], row['metric'], *(round(x, 3) for x in list(row.values())[2:]))


if __name__ == '__main__':
    main()
