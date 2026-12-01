import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('airlink_position_test', ROOT / 'tools/airlink_position_test.py')
diagnostic = importlib.util.module_from_spec(spec)
spec.loader.exec_module(diagnostic)

VALID = ('Native solver: running, USB devices=3 (adoptions=3), poll=0\n'
         'Pose age ms: HMD=1, left=8, right=4 (-1=no samples)\n'
         'Model identity (last seen): left=WM1/LHR-left subtype=5; right=WM0/LHR-right subtype=4;')


class Preconditions(unittest.TestCase):
    def test_reversed_receiver_order_is_valid(self):
        diagnostic.validate_reader(VALID)

    def test_offline_snapshot_preserves_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            d = diagnostic.Diagnostic('adb', 'test', Path(directory))
            with patch.object(d, 'run', side_effect=RuntimeError('device offline')):
                snapshot = d.snapshot('offline')
            self.assertEqual(len(snapshot), 9)
            for item in snapshot.values():
                self.assertEqual(item, {'error': 'device offline'})

    def test_stale_or_missing_poses_are_rejected(self):
        for invalid in ('left=151', 'left=-1'):
            with self.subTest(invalid=invalid), self.assertRaises(RuntimeError):
                diagnostic.validate_reader(VALID.replace('left=8', invalid))

    def test_old_reader_or_wrong_hand_identity_is_rejected(self):
        for invalid in (VALID.split('Model identity')[0], VALID.replace('subtype=5', 'subtype=4'),
                        VALID.replace('USB devices=3', 'USB devices=0'), VALID.replace('poll=0', 'poll=-1')):
            with self.subTest(status=invalid), self.assertRaises(RuntimeError):
                diagnostic.validate_reader(invalid)

    def test_process_change_restores_passthrough(self):
        with tempfile.TemporaryDirectory() as directory:
            agent = Path(directory) / 'agent.so'
            agent.write_bytes(b'test agent')
            digest = diagnostic.hashlib.sha256(agent.read_bytes()).hexdigest()
            d = diagnostic.Diagnostic('adb', 'test', Path(directory))
            logs = f'position diagnostic ready library=/data/local/tmp/libpimax_lighthouse_airlink_position_{digest[:12]}.so'
            with patch.object(d, 'preflight', return_value=('100', logs)), \
                 patch.object(d, 'run', side_effect=['0', '1234.00 567.00']), \
                 patch.object(d, 'write_mode') as write, \
                 patch.object(d, 'pid', return_value='101'), \
                 patch.object(diagnostic.time, 'sleep'):
                with self.assertRaisesRegex(RuntimeError, 'process changed'):
                    d.position(20, agent)
                self.assertEqual(write.call_args_list[0].args, ('15 1254000000000',))
                self.assertEqual(write.call_args_list[-1].args, ('0',))

    def test_attach_refuses_existing_hook_before_any_mutation(self):
        d = diagnostic.Diagnostic('adb', 'test', Path('.'))
        with patch.object(d, 'preflight', return_value=('100', 'controller hook installed')), \
             patch.object(d, 'write_mode') as write:
            with self.assertRaisesRegex(RuntimeError, 'already loaded'):
                d.attach(Path('unused.so'))
            write.assert_not_called()

    def test_offset_bypasses_reader_and_restores_mode_on_process_change(self):
        with tempfile.TemporaryDirectory() as directory:
            agent = Path(directory) / 'agent.so'
            agent.write_bytes(b'offset agent')
            d = diagnostic.Diagnostic('adb', 'test', Path(directory))
            with patch.object(d, 'preflight', return_value=('100', '')) as preflight, \
                 patch.object(d, 'receipt_matches', return_value=True), \
                 patch.object(d, 'run', side_effect=['0', '1234.00 567.00']), \
                 patch.object(d, 'write_mode') as write, \
                 patch.object(d, 'pid', return_value='101'), \
                 patch.object(diagnostic.time, 'sleep'):
                with self.assertRaisesRegex(RuntimeError, 'process changed'):
                    d.position(20, agent, mode=16)
                preflight.assert_called_once_with(require_reader=False)
                self.assertEqual(write.call_args_list[0].args, ('16 1254000000000',))
                self.assertEqual(write.call_args_list[-1].args, ('0',))

    def test_native_preflight_still_checks_model_version_hash_and_awake(self):
        d = diagnostic.Diagnostic('adb', 'test', Path('.'))
        valid = ['Pimax_Crystal', 'versionName=1.0.0.08\n', diagnostic.APK_HASH + '  app.apk', 'mWakefulness=Awake']
        with patch.object(d, 'run', side_effect=valid) as run, \
             patch.object(d, 'pid', return_value='100'), \
             patch.object(d, 'agent_logs', return_value='log'):
            self.assertEqual(d.preflight(require_reader=False), ('100', 'log'))
            self.assertEqual(run.call_count, 4)  # no reader query
        for index, bad in enumerate(['Other', 'versionName=2', 'wrong app.apk', 'mWakefulness=Asleep']):
            responses = valid.copy()
            responses[index] = bad
            with self.subTest(index=index), patch.object(d, 'run', side_effect=responses):
                with self.assertRaises(RuntimeError):
                    d.preflight(require_reader=False)

    def test_invalid_modes_and_durations_rejected_before_adb(self):
        d = diagnostic.Diagnostic('adb', 'test', Path('.'))
        with patch.object(d, 'preflight') as preflight:
            for seconds, mode in [(4,16),(46,16),(20,13),(20,17)]:
                with self.subTest(seconds=seconds,mode=mode), self.assertRaises(ValueError):
                    d.position(seconds, Path('unused'), mode)
            preflight.assert_not_called()

    def test_offset_rejects_wrong_adapter_before_writing_mode(self):
        with tempfile.TemporaryDirectory() as directory:
            agent = Path(directory) / 'agent.so'
            agent.write_bytes(b'new agent')
            d = diagnostic.Diagnostic('adb', 'test', Path(directory))
            with patch.object(d, 'preflight', return_value=('100','')), \
                 patch.object(d, 'receipt_matches', return_value=False), \
                 patch.object(d, 'write_mode') as write:
                with self.assertRaisesRegex(RuntimeError, 'exact diagnostic adapter'):
                    d.position(20,agent,mode=16)
                write.assert_not_called()

    def test_receipt_rejects_restart_reboot_and_wrong_binary(self):
        with tempfile.TemporaryDirectory() as directory:
            d = diagnostic.Diagnostic('adb', 'test', Path(directory))
            receipt = Path(directory) / 'receipt.json'
            identity = {'boot_id': 'boot-one', 'pid': '100', 'start_ticks': '25'}
            receipt.write_text(diagnostic.json.dumps({'endpoint': 'test', 'process': identity,
                                                     'agent_sha256': 'verified'}))
            with patch.object(d, 'receipt_path', return_value=receipt), \
                 patch.object(d, 'process_identity', return_value=identity) as process:
                self.assertTrue(d.receipt_matches('100', 'verified'))
                self.assertTrue(d.receipt_matches('100'))
                self.assertFalse(d.receipt_matches('100', 'different'))
                for changed in ({**identity, 'start_ticks': '99'}, {**identity, 'boot_id': 'boot-two'}):
                    process.return_value = changed
                    self.assertFalse(d.receipt_matches('100', 'verified'))


if __name__ == '__main__':
    unittest.main()
