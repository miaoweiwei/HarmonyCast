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
    run(['node', '--experimental-strip-types', '--test', 'tools/test_lifecycle.ts', 'tools/test_receiver_runtime.ts',
         'tools/test_display_modes.ts'])
    run(['python3', 'tools/verify_airplay_volume.py', '--selftest'])
    run(['python3', 'tools/test_airplay_events.py'])
    with tempfile.TemporaryDirectory(prefix='hc-host-checks-') as folder:
        if shutil.which('javac') and shutil.which('java'):
            run(['javac', '-d', folder, 'compat/vision5/TvLatestFrames.java', 'tools/TvLatestFramesTest.java'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvLatestFramesTest'])
        else:
            print('Skipping Vision 5 frame queue test (requires a JDK).', flush=True)
        pixels = Path(folder) / 'tv_pixels'
        run(['clang', '-std=c11',
             'tools/test_tv_pixels.c', '-o', pixels])
        run([pixels])
        mdns = Path(folder) / 'mdns_names'
        run(['clang', '-std=gnu11', '-pthread', '-ffunction-sections',
             '-Ientry/src/main/cpp', '-Ientry/src/main/cpp/uxplay-lib',
             'tools/test_mdns_names.c', 'entry/src/main/cpp/uxplay-lib/utils.c',
             '-Wl,-dead_strip', '-o', mdns])
        run([mdns])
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
