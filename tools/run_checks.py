#!/usr/bin/env python3
"""Run offline host regressions. Never connects to a phone or active AirPlay sender."""
import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile
from prepare_deps import ROOT, native_sdk


def run(command):
    print('+ ' + ' '.join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=ROOT, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root')
    args = parser.parse_args()
    sdk = native_sdk(args.sdk_root)
    for tool in ['node', 'clang', 'clang++']:
        if not shutil.which(tool):
            raise SystemExit('Required host tool not found: ' + tool)
    run(['node', '--experimental-strip-types', '--test', 'tools/test_lifecycle.ts', 'tools/test_receiver_runtime.ts'])
    run(['python3', 'tools/verify_airplay_volume.py', '--selftest'])
    run(['python3', 'tools/test_airplay_events.py'])
    with tempfile.TemporaryDirectory(prefix='hc-host-checks-') as folder:
        for name in ['audio_mute', 'display_request', 'video_dimensions']:
            output = Path(folder) / name
            run(['clang++', '-std=c++17', '-pthread', '-idirafter', sdk/'sysroot/usr/include',
                 '-I'+str(ROOT/'entry/src/main/cpp/uxplay-lib'),
                 '-I'+str(ROOT/'.deps/openssl-aarch64/include'),
                 'tools/test_'+name+'.cpp', '-Wl,-dead_strip', '-o', output])
            run([output])
    print('All offline host checks passed.')


if __name__ == '__main__':
    main()
