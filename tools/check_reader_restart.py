"""Bounded companion stop/start smoke test. Never changes the Airlink route/mode."""
import argparse
import datetime
import json
import subprocess
import time
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--adb', required=True)
    parser.add_argument('--endpoint', required=True)
    parser.add_argument('--cycles', type=int, choices=range(1, 6), default=3)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    result = {'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
              'cycles': [], 'passed': False,
              'scope': 'Service teardown/start and USB re-adoption only; not physical sleep/wake, fault recovery, tracking accuracy or visual validation.'}

    def adb(*words):
        proc = subprocess.run([args.adb, '-s', args.endpoint, *words],
                              text=True, capture_output=True, timeout=12, check=True)
        return proc.stdout.strip()

    def status():
        return adb('shell', 'run-as', 'com.pimax.lighthousebridge', 'cat', 'files/bridge-status.txt')

    def command(name):
        return adb('shell', 'am', 'broadcast', '-a', 'com.pimax.lighthousebridge.COMMAND',
                   '-n', 'com.pimax.lighthousebridge/.CommandReceiver', '--es', 'command', name)

    def await_status(fragment):
        deadline = time.monotonic() + 15
        latest = ''
        while time.monotonic() < deadline:
            latest = status()
            if fragment in latest:
                return latest
            time.sleep(.5)
        raise RuntimeError('Timed out waiting for '+fragment+'; last status: '+latest)

    try:
        mode = adb('shell', 'cat', '/data/local/tmp/pimax_lighthouse_test_mode.txt')
        if mode != '0':
            raise RuntimeError('Refusing restart test: injection mode is not 0')
        result['initial_status'] = status()
        initial_pid = adb('shell', 'pidof', 'com.pimax.vrstreaming')
        companion_pid = adb('shell', 'pidof', 'com.pimax.lighthousebridge')
        result['airlink_pid'] = initial_pid
        result['companion_pid'] = companion_pid
        for index in range(args.cycles):
            cycle = {'index': index+1}
            result['cycles'].append(cycle)
            start = time.monotonic()
            command('stop')
            cycle['stopped'] = await_status('Bridge stopped')
            cycle['stop_seconds'] = time.monotonic()-start
            start = time.monotonic()
            command('start')
            cycle['started'] = await_status('Native solver: running')
            cycle['start_seconds'] = time.monotonic()-start
            # Allow USB configuration to settle; asleep devices may remain absent.
            time.sleep(2)
            cycle['settled'] = status()
            cycle['airlink_pid_unchanged'] = adb('shell', 'pidof', 'com.pimax.vrstreaming') == initial_pid
            cycle['companion_pid_unchanged'] = adb('shell', 'pidof', 'com.pimax.lighthousebridge') == companion_pid
            if not cycle['airlink_pid_unchanged'] or not cycle['companion_pid_unchanged']:
                raise RuntimeError('A process restarted unexpectedly; stop test and inspect logs')
            print('Cycle', index+1, 'stop/start completed; both process IDs unchanged.', flush=True)
        result['final_status'] = status()
        result['final_mode'] = adb('shell', 'cat', '/data/local/tmp/pimax_lighthouse_test_mode.txt')
        if result['final_mode'] != '0':
            raise RuntimeError('Injection mode changed during test')
        result['passed'] = True
    except Exception as error:
        result['error'] = str(error)
        raise
    finally:
        args.output.write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(result['final_status'])


if __name__ == '__main__':
    main()
