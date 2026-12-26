# Aggregates exp05 tables: per technique, A (no guard) vs B (guard) over N rounds.
#   python -I agg05.py <runs_dir> <stamp>
import sys, re, pathlib, collections
runs, stamp = pathlib.Path(sys.argv[1]), sys.argv[2]
row = re.compile(r'^(.{42}) \| (YES|no)\s*\| *(-?\d+)/(\d+)\s*\| (.*)$')

def parse(files):
    stats = collections.OrderedDict()
    for f in files:
        for line in f.read_text(encoding='utf-8', errors='replace').splitlines():
            name = line[:42].strip()
            s = stats.setdefault(name, {'runs': 0, 'skip': 0, 'end_thief': 0, 'lost': 0, 'sent': 0, 'lossy': 0}) if (' | ' in line and not line.startswith('technique')) else None
            if s is None:
                continue
            m = row.match(line)
            if not m:
                s['skip'] += 1
                continue
            lost, sent = int(m.group(3)), int(m.group(4))
            s['runs'] += 1
            s['lost'] += max(lost, 0)   # negative = late replay from the previous case: count as 0 here
            s['sent'] += sent
            s['lossy'] += lost > 0
            s['end_thief'] += 'VICTIM' not in m.group(5)
    return stats

def show(title, files):
    print(f'\n{title}  ({len(files)} files)')
    print(f"{'technique':42} | runs | skip | fg end != victim | runs with loss | keys lost")
    for name, s in parse(files).items():
        pct = 100 * s['lost'] / s['sent'] if s['sent'] else 0
        print(f"{name:42} | {s['runs']:4} | {s['skip']:4} | {s['end_thief']:16} | {s['lossy']:14} | {s['lost']:4}/{s['sent']} ({pct:.0f}%)")

show('A no guard', sorted(runs.glob(f'exp05-{stamp}-A[0-9]*.txt')))
show('B guard', sorted(runs.glob(f'exp05-{stamp}-B[0-9]*.txt')))
show('REAL A no guard', sorted(runs.glob(f'exp05-{stamp}-realA.txt')))
show('REAL B guard', sorted(runs.glob(f'exp05-{stamp}-realB.txt')))
