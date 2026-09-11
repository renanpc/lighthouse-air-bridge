"""Capture the bridge's raw solved poses without changing tracking state."""
import argparse
import json
import math
import socket
import statistics
import struct
import time
from pathlib import Path


def exact(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError("Bridge disconnected")
        data.extend(chunk)
    return data


def describe(rows):
    result = {}
    for source in (1, 2, 3):
        points = [r for r in rows if r['source'] == source]
        if not points:
            result[str(source)] = {'samples': 0}
            continue
        steps = [math.dist(a['p'], b['p']) for a, b in zip(points, points[1:])]
        deltas = [(b['ticks'] - a['ticks']) / 48e6 for a, b in zip(points, points[1:])]
        speeds = [d / dt for d, dt in zip(steps, deltas) if dt > 0]
        result[str(source)] = {
            'samples': len(points),
            'axis_range_m': [max(r['p'][i] for r in points) - min(r['p'][i] for r in points) for i in range(3)],
            'step_median_m': statistics.median(steps) if steps else 0,
            'step_max_m': max(steps, default=0),
            'steps_over_10cm': sum(d > .1 for d in steps),
            'reordered_or_duplicate_times': sum(dt <= 0 for dt in deltas),
            'sample_dt_median_ms': 1000 * statistics.median(deltas) if deltas else 0,
            'speed_p99_m_s': sorted(speeds)[int(.99 * (len(speeds) - 1))] if speeds else 0,
        }
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--port', type=int, required=True)
    parser.add_argument('--seconds', type=float, default=15)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--include-inputs', action='store_true',
                        help='Also record controller buttons/axes for physical source identification')
    args = parser.parse_args()
    rows = []
    inputs = []
    deadline = time.monotonic() + args.seconds
    with socket.create_connection(('127.0.0.1', args.port), timeout=3) as sock:
        sock.settimeout(args.seconds + 1)
        try:
            while time.monotonic() < deadline:
                header = exact(sock, 22)
                magic, version, kind, source, flags, seq, ns, size = struct.unpack('>IBBBBIQH', header)
                if magic != 0x504c4842 or version != 1 or size > 4096:
                    raise ValueError('Invalid frame')
                payload = exact(sock, size)
                if kind == 3 and size == 64:
                    ticks, *pose = struct.unpack('>Q7d', payload)
                    rows.append({'source': source, 'ticks': ticks, 'ns': ns, 'p': pose[:3], 'q': pose[3:]})
                elif args.include_inputs and kind == 4 and size == 144:
                    buttons, touches, battery, connected, *axes = struct.unpack('>4i16d', payload)
                    inputs.append({'source': source, 'ns': ns, 'buttons': buttons,
                                   'touches': touches, 'battery': battery,
                                   'connected': connected, 'axes': axes})
        except (TimeoutError, EOFError) as error:
            print(str(error))
    summary = describe(rows)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    result = {'summary': summary, 'poses': rows}
    if args.include_inputs:
        result['inputs'] = inputs
        result['input_counts'] = {str(source): sum(r['source'] == source for r in inputs)
                                  for source in (1, 2)}
    args.output.write_text(json.dumps(result), encoding='utf-8')
    print(json.dumps(summary, indent=2))
