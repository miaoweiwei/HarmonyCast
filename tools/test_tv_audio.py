#!/usr/bin/env python3
"""Run the Vision 5 audio bridge with host AAC/FFmpeg, or build its pinned codecs offline."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys
import tempfile

from prepare_deps import ROOT, native_sdk

TV = ROOT / 'compat/vision5'
sys.path.insert(0, str(TV))
from audio_deps import FFMPEG, prepare_source


def pinned_codecs(deps, sdk):
    fdk_pin = json.loads((ROOT / 'third_party/sources.json').read_text())['fdk-aac']
    for name, pin in [('fdk-aac', fdk_pin), ('ffmpeg', FFMPEG)]:
        archive = deps / 'cache' / (name + '-' + pin['version'] + '.tar.gz')
        if not archive.is_file():
            raise SystemExit('Missing offline audio source archive: ' + str(archive))
    compiler = subprocess.check_output(['clang++', '--version'])
    key = hashlib.sha256(Path(__file__).read_bytes() + compiler + platform.machine().encode()
                         + str(deps).encode() + fdk_pin['sha256'].encode() + FFMPEG['sha256'].encode())
    build = ROOT / '.deps' / ('host-tv-audio-' + key.hexdigest()[:16])
    build.mkdir(parents=True, exist_ok=True)
    with (build / 'build.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        (deps / 'sources').mkdir(exist_ok=True)
        fdk = prepare_source(deps, 'fdk-aac', fdk_pin)
        ffmpeg = prepare_source(deps, 'ffmpeg', FFMPEG)
        fdk_build = build / 'fdk'
        av_build = build / 'ffmpeg'
        av_build.mkdir(exist_ok=True)
        libs = [av_build / 'libavcodec/libavcodec.a', av_build / 'libavutil/libavutil.a',
                fdk_build / 'libfdk-aac.a']
        if not (build / 'complete').exists() or not all(lib.is_file() for lib in libs):
            cmake = sdk / 'build-tools/cmake/bin/cmake'
            if not cmake.is_file():
                cmake = 'cmake'
            subprocess.run([cmake, '-S', fdk, '-B', fdk_build, '-G', 'Unix Makefiles',
                            '-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++',
                            '-DBUILD_SHARED_LIBS=OFF', '-DCMAKE_BUILD_TYPE=Release'], check=True)
            subprocess.run([cmake, '--build', fdk_build, '--target', 'fdk-aac', '--parallel', '4'], check=True)
            subprocess.run([ffmpeg / 'configure', '--cc=clang', '--disable-everything', '--disable-autodetect',
                            '--disable-programs', '--disable-doc', '--disable-network', '--disable-asm',
                            '--disable-swscale', '--disable-swresample', '--disable-avdevice', '--disable-avformat',
                            '--disable-avfilter', '--disable-postproc', '--disable-debug', '--disable-pthreads',
                            '--enable-small', '--enable-decoder=alac', '--enable-encoder=alac'],
                           cwd=av_build, check=True)
            subprocess.run(['make', '-j4', 'libavcodec/libavcodec.a', 'libavutil/libavutil.a'],
                           cwd=av_build, check=True)
            (build / 'complete').touch()
    includes = [ffmpeg, av_build, fdk / 'libAACdec/include', fdk / 'libAACenc/include', fdk / 'libSYS/include']
    return ['-iquote' + str(path) for path in includes], libs


def system_codecs():
    packages = ['fdk-aac', 'libavcodec >= 59.37.100', 'libavutil >= 57.28.100']
    if not shutil.which('pkg-config') or subprocess.run(['pkg-config', '--exists', *packages]).returncode:
        print('Skipping Vision 5 AAC playback. Install host FDK-AAC and FFmpeg development libraries '
              'or set FLOWCAST_TV_AUDIO_DEPS to a Vision 5 source cache.')
        raise SystemExit(77)
    def flags(option):
        return shlex.split(subprocess.check_output(['pkg-config', option, *packages], text=True))
    fdk_include = subprocess.check_output(['pkg-config', '--variable=includedir', 'fdk-aac'], text=True).strip()
    return [*flags('--cflags'), '-I' + str(Path(fdk_include) / 'fdk-aac')], flags('--libs')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root')
    parser.add_argument('--deps-dir', type=Path, default=os.getenv('FLOWCAST_TV_AUDIO_DEPS'),
                        help='Vision 5 dependency cache containing pinned fdk-aac and ffmpeg archives')
    args = parser.parse_args()
    sdk = native_sdk(args.sdk_root)
    includes, libs = pinned_codecs(args.deps_dir.resolve(), sdk) if args.deps_dir else system_codecs()
    cpp = ROOT / 'entry/src/main/cpp'
    with tempfile.TemporaryDirectory(prefix='flowcast-tv-audio-') as folder:
        test = Path(folder) / 'test_tv_audio'
        subprocess.run(['clang++', '-std=c++17', '-pthread', '-I' + str(cpp), '-I' + str(TV), *includes,
                        '-idirafter', sdk / 'sysroot/usr/include', '-x', 'c++', cpp / 'aac_eld_decoder.c',
                        '-x', 'none', TV / 'audio.cpp', ROOT / 'tools/test_tv_audio.cpp', *libs, '-lm', '-o', test],
                       check=True)
        subprocess.run([test], check=True)


if __name__ == '__main__':
    main()
