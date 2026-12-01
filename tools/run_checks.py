#!/usr/bin/env python3
"""Run offline host regressions. Never connects to a phone or active AirPlay sender."""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from prepare_deps import ROOT, host_dead_code_flags, host_libcrypto, native_sdk


def run(command, allow_skip=False):
    print('+ ' + ' '.join(map(str, command)), flush=True)
    result = subprocess.run(list(map(str, command)), cwd=ROOT)
    if allow_skip and result.returncode == 77:
        return False
    result.check_returncode()
    return True


def media_test_library(folder):
    # The focused native tests also run on macOS, where the Linux socket harness
    # is unavailable. Compile the shared receiver helpers and their plist parser once.
    cpp = ROOT / 'entry/src/main/cpp'
    plist = cpp / 'libplist'
    cmake = (cpp / 'CMakeLists.txt').read_text()
    units = [plist / name for name in re.findall(r'\$\{PLIST\}/([^\s)]+\.c)\b', cmake)]
    ux = cpp / 'uxplay-lib'
    units.extend(ux / name for name in ('http_request.c', 'http_response.c', 'llhttp/api.c',
                                          'llhttp/http.c', 'llhttp/llhttp.c'))
    units.extend(cpp / name for name in ('media_snapshot.cpp', 'direct_media.cpp', 'direct_video.cpp', 'slideshow.cpp'))
    objects = []
    for i, unit in enumerate(units):
        obj = Path(folder) / f'media-{i}.o'
        compiler = ['clang++', '-std=c++17'] if unit.suffix == '.cpp' else ['clang', '-std=gnu11']
        run([*compiler, '-fPIC', '-ffunction-sections', '-fdata-sections', '-DHAVE_CONFIG_H',
             '-I'+str(cpp), '-I'+str(plist/'include'), '-I'+str(plist/'src'), '-c', unit, '-o', obj])
        objects.append(obj)
    library = Path(folder) / 'libmedia-test.a'
    run(['ar', 'rcs', library, *objects])
    return library


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root')
    parser.add_argument('--require-all', action='store_true', help='fail if any host check is skipped')
    args = parser.parse_args()
    sdk = native_sdk(args.sdk_root)
    skipped = []
    for tool in ['node', 'clang', 'clang++']:
        if not shutil.which(tool):
            raise SystemExit('Required host tool not found: ' + tool)
    run(['node', '--experimental-strip-types', '--test', *sorted((ROOT / 'tools').glob('test_*.ts'))])
    run(['python3', '-m', 'unittest', 'discover', '-s', 'tools/device', '-p', 'test_*.py'])
    run(['python3', 'tools/test_vision5_build.py'])
    run(['python3', 'tools/verify_airplay_volume.py', '--selftest'])
    run(['python3', 'tools/test_airplay_events.py'])
    run(['python3', 'tools/test_pin_protocol.py', sdk])
    if sys.platform.startswith('linux'):
        run(['python3', 'tools/test_receiver_loopback.py'])
    else:
        skipped.append('Phone and Vision 5 receiver loopback (requires Linux)')
    if not run(['python3', 'tools/test_tv_audio.py', '--sdk-root', sdk], allow_skip=True):
        skipped.append('Vision 5 AAC playback (requires host codec libraries)')
    if not run(['python3', 'tools/test_phone_aac.py', '--sdk-root', sdk], allow_skip=True):
        skipped.append('Phone AAC playback (requires host codec libraries)')
    with tempfile.TemporaryDirectory(prefix='hc-host-checks-') as folder:
        media_library = media_test_library(folder)
        addon = Path(folder) / 'hc_callbacks_test.node'
        run(['clang++', '-O2', '-std=c++17', '-shared', '-fPIC', '-fvisibility=hidden', '-pthread',
             *host_dead_code_flags(), *(['-undefined', 'dynamic_lookup'] if sys.platform == 'darwin' else []),
             '-idirafter', sdk/'sysroot/usr/include', '-Ientry/src/main/cpp', '-Ientry/src/main/cpp/uxplay-lib',
             'tools/test_napi_callbacks.cpp', media_library, '-o', addon])
        run(['node', '--expose-gc', 'tools/test_napi_callbacks.cjs', addon])
        if shutil.which('javac') and shutil.which('java'):
            run(['javac', '-encoding', 'UTF-8', '-d', folder,
                 'compat/vision5/TvMediaState.java', 'tools/TvMediaStateTest.java',
                 'compat/vision5/TvLatestFrames.java', 'tools/TvLatestFramesTest.java',
                 'compat/vision5/TvPairing.java', 'compat/vision5/TvControlRequest.java', 'tools/TvPairingTest.java',
                 'compat/vision5/TvDisplayModes.java', 'tools/TvDisplayModesTest.java',
                 'compat/vision5/TvSettings.java', 'tools/TvSettingsTest.java',
                 'compat/vision5/TvDiagnostics.java', 'compat/vision5/TvDiagnosticFiles.java',
                 'tools/TvDiagnosticsTest.java',
                 'compat/vision5/TvStandby.java', 'tools/TvStandbyTest.java'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvMediaStateTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvLatestFramesTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvStandbyTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvPairingTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvDisplayModesTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvSettingsTest'])
            run(['java', '-ea', '-cp', folder, 'com.miaoweiwei.flowcast.TvDiagnosticsTest', folder])
        else:
            skipped.append('Vision 5 Java checks (requires a JDK)')
        http_buffer = Path(folder) / 'media_http_buffer'
        llhttp = ROOT / 'entry/src/main/cpp/uxplay-lib/llhttp'
        run(['clang', '-std=gnu11', 'tools/test_media_http_buffer.c',
             llhttp/'api.c', llhttp/'http.c', llhttp/'llhttp.c', '-o', http_buffer])
        run([http_buffer])
        media_state = Path(folder) / 'media_snapshot'
        run(['clang++', '-std=c++17', '-pthread', '-Ientry/src/main/cpp',
             'tools/test_media_snapshot.cpp', media_library, '-o', media_state])
        run([media_state])
        photo = Path(folder) / 'photo_sessions'
        run(['clang++', '-std=c++17', '-pthread', '-Ientry/src/main/cpp', 'tools/test_photo_sessions.cpp',
             media_library, '-o', photo])
        run([photo])
        pixels = Path(folder) / 'tv_pixels'
        run(['clang', '-std=c11',
             'tools/test_tv_pixels.c', '-o', pixels])
        run([pixels])
        crypto = host_libcrypto(sdk)
        for name in ['mdns_names', 'mdns_recovery']:
            output = Path(folder) / name
            run(['clang', '-std=gnu11', '-pthread', *host_dead_code_flags(),
                 '-Ientry/src/main/cpp', '-Ientry/src/main/cpp/uxplay-lib',
                 '-I'+str(ROOT/'.deps/openssl-aarch64/include'),
                 'tools/test_' + name + '.c', 'entry/src/main/cpp/uxplay-lib/utils.c',
                 str(crypto), '-Wl,-rpath,'+str(crypto.parent),
                 '-lresolv', '-o', output])
            run([output])
        for name in ['audio_mute', 'display_request', 'video_dimensions', 'video_lifecycle', 'pin_registry', 'tv_control', 'music_metadata']:
            output = Path(folder) / name
            run(['clang++', '-std=c++17', '-pthread', *host_dead_code_flags(), '-idirafter', sdk/'sysroot/usr/include',
                 '-Ientry/src/main/cpp', '-I'+str(ROOT/'entry/src/main/cpp/uxplay-lib'),
                 '-I'+str(ROOT/'.deps/openssl-aarch64/include'),
                 '-Ientry/src/main/cpp/libplist/include',
                 'tools/test_'+name+'.cpp', media_library, '-o', output])
            run([output, folder] if name in ('pin_registry', 'tv_control') else [output])
    if skipped:
        print('Skipped: ' + ', '.join(skipped), flush=True)
        if args.require_all:
            raise SystemExit('Full host verification requires the skipped checks.')
        print('All executed offline host checks passed.')
    else:
        print('All offline host checks passed.')


if __name__ == '__main__':
    main()
