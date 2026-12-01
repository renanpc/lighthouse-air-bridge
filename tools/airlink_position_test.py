"""Supervised, bounded Airlink position diagnostic. All artifacts stay in the repo.

Mode 15 uses Lighthouse positions; mode 16 adds 25 cm to native controller Y.
Both change only position bytes in a valid native controller state. This does
not establish Index-only operation, input isolation, or visual test success.
"""
import argparse
import datetime
import hashlib
import json
import re
import subprocess
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
PACKAGE = 'com.pimax.vrstreaming'
COMPANION = 'com.pimax.lighthousebridge'
MODE = '/data/local/tmp/pimax_lighthouse_test_mode.txt'
APK = '/system/priv-app-vr/PimaxVrStreaming/PimaxVrStreaming.apk'
APK_HASH = 'adf2bc8a54e519378b2316617159744da3472dee72075ada78a24d11ee90d96b'
DEFAULT_AGENT = REPO / 'artifacts/native/libpimax_lighthouse_airlink_position_test.so'


def validate_reader(status):
    if 'Native solver: running, USB devices=3 ' not in status or 'poll=0' not in status:
        raise RuntimeError('Reader is not running with three USB devices and poll=0.')
    age = re.search(r'Pose age ms: HMD=(-?\d+), left=(-?\d+), right=(-?\d+)', status)
    if not age or any(not 0 <= int(value) <= 150 for value in age.groups()):
        raise RuntimeError('Fresh headset and both Index poses are required. Wake the devices and check coverage.')
    identity = re.search(r'Model identity \(last seen\): left=(.*?); right=(.*?);', status)
    if not identity or 'subtype=5' not in identity[1] or 'subtype=4' not in identity[2]:
        raise RuntimeError('Model-based left/right identity is not confirmed. Install companion test5 or newer.')


class Diagnostic:
    def __init__(self, adb, endpoint, output):
        self.adb, self.endpoint, self.output = adb, endpoint, output
        self.actions = []

    def run(self, *args, check=True, timeout=15):
        proc = subprocess.run([self.adb, '-s', self.endpoint, *args],
                              capture_output=True, text=True, timeout=timeout)
        result = proc.stdout.strip()
        if check and proc.returncode:
            raise RuntimeError(f'ADB {args}: {proc.stderr.strip()} {result}')
        return result

    def write_mode(self, contents):
        # Atomic publication; the agent treats absent/invalid/expired files as 0.
        with tempfile.TemporaryDirectory(prefix='pimax-position-') as directory:
            local = Path(directory) / 'mode.txt'
            local.write_text(contents + '\n', encoding='ascii')
            self.run('push', str(local), MODE + '.pending')
            self.run('shell', 'mv', MODE + '.pending', MODE)
        self.actions.append({'mode_contents': contents, 'at': time.time()})

    def pid(self):
        value = self.run('shell', 'pidof', PACKAGE, check=False)
        if not re.fullmatch(r'\d+', value):
            raise RuntimeError('Open Pimax Airlink and connect it before this test.')
        return value

    def agent_logs(self, pid):
        return self.run('shell', 'logcat', '-d', '-v', 'brief', f'--pid={pid}', '-s', 'PimaxLHAirlink:I')

    def process_identity(self, pid):
        boot = self.run('shell', 'cat', '/proc/sys/kernel/random/boot_id')
        stat = self.run('shell', 'cat', f'/proc/{pid}/stat')
        # The parenthesized process name can contain spaces; field 22 is the
        # start tick, counting from field 3 after the final closing parenthesis.
        start = stat.rpartition(')')[2].split()[19]
        if not start.isdigit() or not re.fullmatch(r'[0-9a-f-]{36}', boot):
            raise RuntimeError('Could not identify this Airlink process lifetime.')
        return {'boot_id': boot, 'pid': pid, 'start_ticks': start}

    def receipt_path(self):
        endpoint = re.sub(r'[^a-zA-Z0-9._-]', '_', self.endpoint)
        return REPO / 'test-artifacts' / f'airlink-attachment-{endpoint}.json'

    def receipt_matches(self, pid, digest=None):
        try:
            receipt = json.loads(self.receipt_path().read_text(encoding='utf-8'))
        except (OSError, ValueError):
            return False
        return (receipt.get('endpoint') == self.endpoint and
                (digest is None or receipt.get('agent_sha256') == digest) and
                receipt.get('process') == self.process_identity(pid))

    def preflight(self, require_reader=True):
        model = self.run('shell', 'getprop', 'ro.product.model')
        if model != 'Pimax_Crystal':
            raise RuntimeError(f'Unexpected headset: {model}')
        package = self.run('shell', 'dumpsys', 'package', PACKAGE)
        if not re.search(r'versionName=1\.0\.0\.08(?:\s|$)', package):
            raise RuntimeError('Unsupported Airlink version.')
        if self.run('shell', 'sha256sum', APK).split()[0].lower() != APK_HASH:
            raise RuntimeError('Airlink APK differs from the verified build.')
        power = self.run('shell', 'dumpsys', 'power')
        if 'mWakefulness=Awake' not in power:
            raise RuntimeError('Keep the headset awake for this test.')
        if require_reader:
            status = self.run('shell', 'run-as', COMPANION, 'cat', 'files/bridge-status.txt')
            validate_reader(status)
        pid = self.pid()
        return pid, self.agent_logs(pid)

    def snapshot(self, name):
        result = {}
        commands = {
            'mode': ('shell', 'cat', MODE),
            'reader': ('shell', 'run-as', COMPANION, 'cat', 'files/bridge-status.txt'),
            'airlink_pid': ('shell', 'pidof', PACKAGE),
            'companion_pid': ('shell', 'pidof', COMPANION),
            'boot_id': ('shell', 'cat', '/proc/sys/kernel/random/boot_id'),
            'boot_reason': ('shell', 'getprop', 'sys.boot.reason'),
            'boot_reason_history': ('shell', 'getprop', 'persist.sys.boot.reason.history'),
            'battery': ('shell', 'dumpsys', 'battery'),
            'power': ('shell', 'dumpsys', 'power'),
        }
        for key, command in commands.items():
            try:
                result[key] = self.run(*command)
            except Exception as error:
                result[key] = {'error': str(error)}
        (self.output / f'{name}.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
        return result

    def collect_logs(self):
        try:
            logs = self.run('shell', 'logcat', '-d', '-v', 'threadtime', '-t', '2000',
                            'PimaxLHAirlink:I', 'PimaxLHUpload:I', 'PimaxLHNative:I', 'PimaxLHBridge:I',
                            'AndroidRuntime:E', 'libc:F', '*:S')
            (self.output / 'device.log').write_text(logs, encoding='utf-8')
        except Exception as error:
            self.actions.append({'log_error': str(error)})

    def attach(self, agent, native_only=False):
        pid, logs = self.preflight(require_reader=False) if native_only else self.preflight()
        if 'controller hook installed' in logs or self.receipt_matches(pid):
            raise RuntimeError('An Airlink test adapter is already loaded. Recover/reconnect before another attach.')
        digest = hashlib.sha256(agent.read_bytes()).hexdigest()
        identity = self.process_identity(pid)
        remote = f'/data/local/tmp/libpimax_lighthouse_airlink_position_{digest[:12]}.so'
        self.write_mode('0')
        self.run('push', str(agent), remote)
        self.run('shell', 'chmod', '755', remote)
        self.run('shell', 'cmd', 'activity', 'attach-agent', pid, remote)
        # run-as cannot inspect this system-UID package. The adapter checks its
        # import slots for existing hooks and acknowledges its own library path.
        deadline = time.monotonic() + 8
        while True:
            logs = self.agent_logs(pid)
            if self.pid() != pid or 'position diagnostic refused' in logs:
                raise RuntimeError('Adapter installation refused or Airlink restarted; inspect device.log.')
            if f'position diagnostic ready library={remote}' in logs:
                break
            if time.monotonic() >= deadline:
                raise RuntimeError('Attach was requested in mode 0 but hooks are not confirmed. Connect Airlink and inspect logs; do not repeat attach.')
            time.sleep(.5)
        if self.process_identity(pid) != identity:
            raise RuntimeError('Airlink process lifetime changed during attach.')
        self.receipt_path().parent.mkdir(parents=True, exist_ok=True)
        self.receipt_path().write_text(json.dumps({
            'endpoint': self.endpoint, 'process': identity, 'agent_sha256': digest,
            'confirmed_log': f'position diagnostic ready library={remote}',
            'evidence_directory': str(self.output),
        }, indent=2), encoding='utf-8')
        self.actions.append({'attached_pid': pid, 'agent_sha256': digest})
        print('Adapter attached in passthrough. Confirm the image stays animated before the position test.', flush=True)

    def position(self, seconds, agent, mode=15):
        if mode not in (15, 16) or not 5 <= seconds <= 45:
            raise ValueError('Only modes 15/16 with a 5–45 second lease are allowed.')
        pid, logs = self.preflight(require_reader=False) if mode == 16 else self.preflight()
        digest = hashlib.sha256(agent.read_bytes()).hexdigest()
        expected = f'/data/local/tmp/libpimax_lighthouse_airlink_position_{digest[:12]}.so'
        if (f'position diagnostic ready library={expected}' not in logs and
                not self.receipt_matches(pid, digest)):
            raise RuntimeError('This exact diagnostic adapter is not loaded. Run attach first.')
        if self.run('shell', 'cat', MODE).strip() != '0':
            raise RuntimeError('Set passthrough first with the stop command.')
        uptime = float(self.run('shell', 'cat', '/proc/uptime').split()[0])
        deadline_ns = int((uptime + seconds) * 1e9)
        started = time.monotonic()
        try:
            self.write_mode(f'{mode} {deadline_ns}')
            instruction = ('Keep stock controllers stationary: native Y is shifted +25 cm. Lighthouse alignment is bypassed.'
                           if mode == 16 else
                           'Hold the headset still until registration is confirmed, then move the Index controllers.')
            print(f'Position-only window: {seconds}s. {instruction} Timing and HMD poses stay native.', flush=True)
            while time.monotonic() - started < seconds:
                time.sleep(1)
                if self.pid() != pid:
                    raise RuntimeError('Airlink process changed during the test.')
        finally:
            self.write_mode('0')
        print('Returned to passthrough. Visual positioning and rendering require your observation; inspect device.log for applied counts.', flush=True)

    def recover(self):
        self.write_mode('0')
        self.run('shell', 'am', 'force-stop', PACKAGE)
        print('Airlink stopped to unload all hooks. Reopen Airlink on the headset and reconnect. No adapter is automatically reattached.', flush=True)

    def probe(self, native_only=False):
        pid, _ = self.preflight(require_reader=False) if native_only else self.preflight()
        if self.run('shell', 'cat', MODE).strip() != '0':
            raise RuntimeError('Return to passthrough before arming the read-only upload probe.')
        agent = REPO / 'artifacts/native/libpimax_airlink_upload_probe.so'
        digest = hashlib.sha256(agent.read_bytes()).hexdigest()
        remote = f'/data/local/tmp/libpimax_airlink_upload_probe_{digest[:12]}.so'
        existing = self.run('shell', 'sha256sum', remote, check=False).split()
        # Never overwrite an already loaded library. Same-hash rearm uses the
        # existing file; a different probe cannot stack over the constructor hook.
        if not existing or existing[0].lower() != digest:
            self.run('push', str(agent), remote)
            self.run('shell', 'chmod', '755', remote)
        self.run('shell', 'cmd', 'activity', 'attach-agent', pid, remote)
        self.actions.append({'probe_pid': pid, 'probe_sha256': digest})
        print('Read-only upload logging armed for 60 seconds. Controller and HMD data are forwarded unchanged.', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('status', 'attach', 'position', 'offset', 'stop', 'recover', 'probe'))
    parser.add_argument('--adb', default='adb')
    parser.add_argument('--endpoint', required=True)
    parser.add_argument('--agent', type=Path, default=DEFAULT_AGENT)
    parser.add_argument('--seconds', type=int, choices=range(5, 46), default=20)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--native-only', action='store_true',
                        help='For attach/probe only: skip Lighthouse reader requirements for the native-offset test.')
    args = parser.parse_args()
    if args.native_only and args.action not in ('attach', 'probe'):
        parser.error('--native-only applies only to attach/probe; offset bypasses the reader automatically.')
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%S.%fZ')
    output = args.output or REPO / 'test-artifacts' / f'airlink-{args.action}-{stamp}'
    output.mkdir(parents=True, exist_ok=False)
    diagnostic = Diagnostic(args.adb, args.endpoint, output)
    try:
        before = diagnostic.snapshot('before')
        if args.action == 'status':
            print(json.dumps(before, indent=2))
        elif args.action == 'attach':
            diagnostic.attach(args.agent, native_only=args.native_only)
        elif args.action == 'position':
            diagnostic.position(args.seconds, args.agent)
        elif args.action == 'offset':
            diagnostic.position(args.seconds, args.agent, mode=16)
        elif args.action == 'stop':
            diagnostic.write_mode('0')
            print('Passthrough requested. Hooks stay loaded until Airlink is restarted.')
        elif args.action == 'probe':
            diagnostic.probe(native_only=args.native_only)
        else:
            diagnostic.recover()
    finally:
        diagnostic.snapshot('after')
        diagnostic.collect_logs()
        (output / 'actions.json').write_text(json.dumps(diagnostic.actions, indent=2), encoding='utf-8')
        print(f'Artifacts: {output}', flush=True)


if __name__ == '__main__':
    main()
