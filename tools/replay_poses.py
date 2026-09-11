"""Run saved poses through the actual native filter, outside Airlink."""
import argparse
import json
import math
import statistics
import subprocess
from pathlib import Path
from capture_poses import describe


def details(rows):
    result = describe(rows)
    for source in (1, 2, 3):
        points = [r for r in rows if r['source'] == source]
        if len(points) < 2:
            continue
        steps = []
        angles = []
        for a, b in zip(points, points[1:]):
            an = math.sqrt(sum(v*v for v in a['q']))
            bn = math.sqrt(sum(v*v for v in b['q']))
            dot = abs(sum(v*w for v, w in zip(a['q'], b['q']))/(an*bn)) if an*bn else 1
            angle = math.degrees(2*math.acos(min(1, dot)))
            angles.append(angle)
            steps.append((math.dist(a['p'], b['p']), (b['ticks']-a['ticks'])/48000, angle))
        result[str(source)].update({
            'position_std_m': [statistics.pstdev(r['p'][i] for r in points) for i in range(3)],
            'angular_step_max_degrees': max(angles),
            'angular_step_median_degrees': statistics.median(angles),
            'largest_steps_m_ms_degrees': sorted(steps, reverse=True)[:5],
        })
    return result


def replay(adb, endpoint, path):
    data = json.loads(path.read_text(encoding='utf-8'))
    rows = data['poses']
    text = ''.join(' '.join(map(str, [r['source'], r['ticks'], r['ns'], *r['p'], *r['q']]))+'\n' for r in rows)
    command = [adb, '-s', endpoint, 'shell', '/data/local/tmp/pimax_replay_tracking']
    proc = subprocess.run(command, input=text, text=True, capture_output=True, timeout=45, check=True)
    filtered, counters = [], {}
    for line in proc.stdout.splitlines():
        fields = line.split()
        if fields and fields[0] == 'POSE':
            p = list(map(float, fields[4:]))
            filtered.append({'source': int(fields[1]), 'ticks': int(fields[2]), 'ns': int(fields[3]), 'p': p[:3], 'q': p[3:]})
        elif fields and fields[0] == 'STAT':
            counters[fields[1]] = dict(zip(('accepted', 'invalid', 'reordered', 'outliers', 'reacquired'), map(int, fields[2:])))
    if not counters:
        raise RuntimeError('Replay returned no counters: '+proc.stdout+proc.stderr)
    return {'file': str(path), 'raw': details(rows), 'filtered': details(filtered), 'filter_counters': counters,
            'note': 'Saved-data replay with zero transport delay; not a live rendering or motion-latency test.'}


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--adb', required=True)
    parser.add_argument('--endpoint', required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('captures', type=Path, nargs='+')
    args = parser.parse_args()
    results = [replay(args.adb, args.endpoint, p) for p in args.captures]
    args.output.write_text(json.dumps(results, indent=2), encoding='utf-8')
    for result in results:
        print(Path(result['file']).name)
        for source in ('1', '2'):
            raw, filtered = result['raw'][source], result['filtered'][source]
            print(source, 'raw max step:', raw.get('step_max_m'), 'filtered:', filtered.get('step_max_m'),
                  'raw range:', raw.get('axis_range_m'), 'filtered:', filtered.get('axis_range_m'),
                  'counters:', result['filter_counters'][source])
