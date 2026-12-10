import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent


class SessionToolsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.calls = self.root / 'calls.jsonl'
        self.hdc = self.root / 'test hdc'
        self.hdc.write_text("""#!/usr/bin/env python3
import json, os, sys
args = sys.argv[1:]
with open(os.environ['TEST_CALLS'], 'a') as log:
    print(json.dumps(args), file=log)
if args == ['list', 'targets']:
    print(os.environ.get('TARGETS', 'device:8710'))
elif args[:3] != ['-t', 'device:8710', 'shell']:
    sys.exit(2)
elif 'pidof' in args:
    print('3456')
elif 'hilog' in args:
    print(os.environ.get('LOG_MESSAGE', '投屏日志'), flush=True)
elif 'start' in args and 'START_MESSAGE' in os.environ:
    print(os.environ['START_MESSAGE'])
""")
        self.hdc.chmod(0o755)

    def invoke(self, script, *args, **extra):
        return subprocess.run(['sh', TOOLS / script, *args], cwd=self.root, encoding='utf-8',
                              capture_output=True, timeout=10, env=dict(os.environ, HDC=str(self.hdc),
                              TEST_CALLS=str(self.calls), **extra))

    def requests(self):
        return [json.loads(line) for line in self.calls.read_text().splitlines()]

    def test_restart_and_capture_preserve_arguments(self):
        serial = 'device:8710'
        result = self.invoke('hc_restart.sh', serial, self.hdc)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('pid=3456', result.stdout)
        self.assertIn(['-t', serial, 'shell', 'aa', 'start', '-a', 'EntryAbility', '-b',
                       'com.miaoweiwei.flowcast'], self.requests())
        self.assertEqual(self.requests()[-1], ['-t', serial, 'shell', 'hilog', '-x', '-T',
                                               'FlowCast,HarmonyCast', '-P', '3456'])
        output = self.root / '投屏 log.txt'
        result = self.invoke('hc_capture.sh', serial, '3456', output)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(output.read_text(), '投屏日志\n')
        self.assertEqual(self.requests()[-1], ['-t', serial, 'shell', 'hilog', '-T',
                                               'FlowCast,HarmonyCast', '-P', '3456'])

    def test_disconnected_capture_preserves_previous_log(self):
        output = self.root / 'existing.log'
        output.write_text('previous run')
        result = self.invoke('hc_capture.sh', 'device:8710', '3456', output, TARGETS='[Empty]')
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(output.read_text(), 'previous run')
        self.assertEqual(self.requests(), [['list', 'targets']])

    def test_failed_ability_launch_never_reports_a_pid(self):
        result = self.invoke('hc_restart.sh', 'device:8710', self.hdc, START_MESSAGE='error: ability not found')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('ability not found', result.stderr)
        self.assertFalse(any('pidof' in args for args in self.requests()))

    def test_hdc_stream_error_does_not_replace_a_good_capture(self):
        output = self.root / 'existing.log'
        for message in ('[Fail] device offline', '\n [Fail] device offline', ' \t'):
            with self.subTest(message=message):
                output.write_text('previous run')
                result = self.invoke('hc_capture.sh', 'device:8710', '3456', output, LOG_MESSAGE=message)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(output.read_text(), 'previous run')

    def test_missing_arguments_never_run_hdc(self):
        for script in ('hc_restart.sh', 'hc_capture.sh'):
            result = self.invoke(script)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('usage', result.stderr.lower())
            self.assertFalse(self.calls.exists())

    def test_summary_recognizes_device_messages_and_counts_decoder_samples(self):
        log = self.root / 'session.log'
        log.write_text('private-device display handshake request 1920x1080 maxFPS=60\n'
                       'native display request 3840x2160 queued result=-2\n'
                       'vdec in=200 ok=170 again=4 err=2 out=165 q=1\n'
                       'vdec in=400 ok=380 again=6 err=2 out=377 q=0\n'
                       'unrelated err=5\n'
                       '后台任务已申请 id=85\n'
                       'FROZEN_AFTER_ENTER_BG\n'
                       'AirPlay event closed session=3 cause=5 errno=0 peek=0 kind=0\n')
        result = subprocess.run([sys.executable, TOOLS / 'summarize_log.py', log], text=True,
                                capture_output=True, check=True)
        for category in ('grant', 'freeze', 'close', 'handshake'):
            self.assertIn(category + ' count=1', result.stdout)
        self.assertIn('1920x1080 maxFPS=60', result.stdout)
        self.assertIn('display_request count=1', result.stdout)
        self.assertIn('3840x2160 queued result=-2', result.stdout)
        self.assertIn('decoder samples with nonzero err: 2', result.stdout)
        self.assertNotIn('private-device', result.stdout)


if __name__ == '__main__':
    unittest.main()
