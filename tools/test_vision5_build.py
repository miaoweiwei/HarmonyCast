#!/usr/bin/env python3
"""Exercise the legacy Vision 5 packaging wrapper with a local Hvigor stand-in."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile


WRAPPER = Path(__file__).resolve().parents[1] / 'compat/vision5/build_hap.py'
DRIVER = r"""
from pathlib import Path
import os, sys, zipfile

task, mode = sys.argv[1], os.environ['FAKE_HVIGOR_MODE']
output = Path('entry/build/default/outputs/default/entry-default-signed.hap')
if mode == 'other-module':
    output = Path('feature/build/default/outputs/default/feature-default-signed.hap')
if mode == 'unsigned':
    output = output.with_name('entry-default-unsigned.hap')
with Path('tasks').open('a') as record:
    print(task, file=record)
if mode == 'failed-clean' and task == 'clean':
    print('> hvigor \x1b[91mERROR: BUILD FAILED in 10 ms\x1b[39m', file=sys.stderr)
elif task == 'assembleHap' and mode != 'missing':
    output.parent.mkdir(parents=True, exist_ok=True)
    if mode == 'bad-zip':
        output.write_bytes(b'partial package')
    else:
        with zipfile.ZipFile(output, 'w') as package:
            manifest = Path('entry/src/main/config.json').read_bytes()
            package.writestr('config.json', b'{}' if mode == 'empty-manifest' else manifest)
            if mode != 'missing-dex':
                package.writestr('classes.dex', b'dex\n035\x00Lcom/miaoweiwei/flowcast/MainAbility;')
            for library in Path('entry/libs/arm64-v8a').iterdir():
                if mode != 'missing-lib' or library.name != 'libflowcastpixel.so':
                    data = b'old build' if mode == 'stale-libs' else library.read_bytes()
                    package.writestr('libs/arm64-v8a/' + library.name, data)
    if mode == 'failed-assemble':
        print('> hvigor \x1b[91mERROR: BUILD FAILED in 10 ms\x1b[39m', file=sys.stderr)
    elif mode == 'exit-error':
        sys.exit(2)
    else:
        print('> hvigor BUILD SUCCESSFUL in 12 ms')
else:
    print('> hvigor BUILD SUCCESSFUL in 12 ms')
"""


class PackagingTest(unittest.TestCase):
    def build(self, project, mode):
        modules = project / 'node_modules/@ohos'
        script = modules / 'hvigor/bin/hvigor-simple.js'
        script.parent.mkdir(parents=True)
        script.write_text(DRIVER)
        templates = modules / 'hvigor-ohos-plugin/res/template/ability'
        (templates / 'shell').mkdir(parents=True)
        original = (templates / 'shell/page-shell.temp', templates / 'page.temp')
        for file in original:
            file.write_bytes(b'original')
        hap = project / 'entry/build/default/outputs/default/entry-default-signed.hap'
        hap.parent.mkdir(parents=True)
        hap.write_bytes(b'previous package')
        manifest = project / 'entry/src/main/config.json'
        manifest.parent.mkdir(parents=True)
        shutil.copy(WRAPPER.parent / 'fa/entry/src/main/config.json', manifest)
        libraries = project / 'entry/libs/arm64-v8a'
        libraries.mkdir(parents=True)
        for name in ('libflowcast_live.so', 'libflowcastpixel.so'):
            (libraries / name).write_bytes(name.encode())
        process = subprocess.run([sys.executable, WRAPPER, project, '--node', sys.executable],
                                 env=dict(os.environ, FAKE_HVIGOR_MODE=mode),
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=10)
        for file in original:
            self.assertEqual(file.read_bytes(), b'original')
        return process, hap, (project / 'tasks').read_text().splitlines()

    def test_failure_restores_prior_signed_package_and_reports_the_failed_task(self):
        for mode, task in [('failed-clean', 'clean'), ('failed-assemble', 'assembleHap'),
                           ('exit-error', 'assembleHap'), ('missing', 'assembleHap'),
                           ('bad-zip', 'assembleHap'), ('empty-manifest', 'assembleHap'),
                           ('missing-dex', 'assembleHap'), ('missing-lib', 'assembleHap'),
                           ('stale-libs', 'assembleHap'), ('other-module', 'assembleHap')]:
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as directory:
                result, hap, calls = self.build(Path(directory), mode)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(task, result.stdout)
                self.assertNotIn('FileNotFoundError', result.stdout)
                self.assertEqual(calls, ['clean'] if task == 'clean' else ['clean', 'assembleHap'])
                self.assertEqual(hap.read_bytes(), b'previous package')

    def test_success_keeps_fresh_package(self):
        for mode in ('signed', 'unsigned'):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as directory:
                result, hap, calls = self.build(Path(directory), mode)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertEqual(calls, ['clean', 'assembleHap'])
                with zipfile.ZipFile(hap.with_name(f'entry-default-{mode}.hap')) as package:
                    self.assertEqual(package.read('config.json'),
                                     (Path(directory) / 'entry/src/main/config.json').read_bytes())


if __name__ == '__main__':
    unittest.main()
