"""Audit diagnostic DSH_PROFILE_SNAPSHOT=1 replays separately from FPS samples."""
import argparse
import re
import statistics
from pathlib import Path


def check(path):
    log = path.read_text(errors='replace')
    rows = [{k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", line)}
            for line in log.splitlines() if line.startswith('FrameCost ')]
    n = len(rows)
    if n < 12 or [r['id'] for r in rows] != list(range(1, n + 1)):
        raise ValueError(f"{path}: missing or unordered snapshot measurements")
    if f"published={n} collected={n} swapped={n} outstanding=0 rejected=0" not in log:
        raise ValueError(f"{path}: missing retirement")
    if 'fixture=pressure' in log or 'fixture=editor' in log:
        pressure = 'fixture=pressure' in log
        if rows[0]['copies'] != (4097 if pressure else 129):
            raise ValueError(f"{path}: incomplete first snapshot")
        for row in rows[10:]:
            if row['copies'] > (256 if pressure else 1) or row['patched'] != 1:
                raise ValueError(f"{path}: rebuilt unchanged proxies at frame {row['id']}")
    elif 'fixture=solar-follow' in log and 'beltShadows=1' in log:
        if 'belt=1200 ' not in log:
            raise ValueError(f"{path}: expected a 1200-body belt")
        for r in rows[10:]:
            if r['faces'] != 6 or r['tested'] != 7200 or not 0 < r['drawn'] < r['tested']:
                raise ValueError(f"{path}: ineffective light-view filtering at frame {r['id']}")
        if not sum(r['shadow'] for r in rows):
            raise ValueError(f"{path}: missing deferred GPU timing")
    elif 'fixture=solar-follow' in log and 'beltShadows=0' in log:
        if any(r['tested'] or r['drawn'] for r in rows):
            raise ValueError(f"{path}: unexpected belt shadows")
    else:
        raise ValueError(f"{path}: unknown workload")
    print(path.parent.name, n, 'ok', 'mean ms after warmup',
          {k: round(statistics.mean(r[k] for r in rows[10:-1])/1e6, 4)
           for k in ('copy', 'extract', 'apply', 'ui', 'swap', 'shadow')})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs', type=Path, nargs='+')
    for path in parser.parse_args().logs:
        check(path)
