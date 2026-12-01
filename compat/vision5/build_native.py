#!/usr/bin/env python3
"""Build the API 8 TV bridge with Huawei's legacy API 7 native toolchain."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import subprocess
import tempfile

from audio_deps import audio_dependencies

COMPAT = Path(__file__).resolve().parent
CPP = COMPAT.parents[1] / 'entry/src/main/cpp'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native-sdk', required=True, type=Path)
    parser.add_argument('--openssl', required=True, type=Path,
                        help='OpenSSL directory with include/openssl and static archives')
    parser.add_argument('--out-dir', required=True, type=Path)
    parser.add_argument('--deps-dir', type=Path, default=COMPAT.parents[1] / '.deps',
                        help='Cache for pinned FDK and FFmpeg sources and API 7 decoder archives')
    args = parser.parse_args()

    tools = args.native_sdk.resolve() / 'llvm/bin'
    sysroot = args.native_sdk.resolve() / 'sysroot'
    ssl = args.openssl.resolve()
    output = args.out_dir.resolve()
    output.mkdir(parents=True, exist_ok=True)

    uxplay = CPP / 'uxplay-lib'
    plist = CPP / 'libplist'
    cmake = (CPP / 'CMakeLists.txt').read_text()
    sources = [uxplay / path for path in re.findall(r'\$\{UX\}/([^\s)]+\.c)\b', cmake)]
    sources.extend(plist / path for path in re.findall(r'\$\{PLIST\}/([^\s)]+\.c)\b', cmake))
    sources.extend(CPP / path for path in (
        'dnssd_ohos.c', 'host_ohos.c', 'cast_server.cpp', 'media_snapshot.cpp', 'direct_video.cpp', 'direct_media.cpp', 'slideshow.cpp', 'airplay_events.cpp'))
    sources.extend([COMPAT / 'receiver.cpp', COMPAT / 'audio.cpp', CPP / 'aac_eld_decoder.c'])
    audio_includes, audio_archives = audio_dependencies(args.native_sdk.resolve(), args.deps_dir.resolve())

    common = ['--target=aarch64-linux-ohos', '--sysroot=' + str(sysroot), '-O2', '-fPIC']
    linker = ['-fuse-ld=lld', '--rtlib=compiler-rt']
    includes = [CPP, uxplay, uxplay / 'playfair', uxplay / 'llhttp',
                uxplay / 'fairplay_v2', plist / 'include', plist / 'src', ssl / 'include']
    defines = ['STANDALONE', 'TARGET_POSIX', '_LINUX', 'NOHOLD', 'PLIST_230',
               '_GNU_SOURCE', '_REENTRANT', '_FILE_OFFSET_BITS=64',
               'OPENSSL_API_COMPAT=0x10101000L', 'OH_LOG_Print=HiLogPrint']
    archives = ssl / 'lib' if (ssl / 'lib/libcrypto.a').is_file() else ssl

    with tempfile.TemporaryDirectory(prefix='flowcast-vision5-') as temporary:
        def compile_source(item):
            index, source = item
            # The legacy hilog header uses C++ enum names in its C declarations.
            cpp = source.suffix == '.cpp' or source.name == 'aac_eld_decoder.c'
            obj = Path(temporary) / f'{index}.o'
            flags = [*common, '-std=c++17' if cpp else '-std=gnu11',
                     '-Wno-deprecated-declarations']
            if cpp:
                flags.extend(['-x', 'c++'])
            flags.extend('-I' + str(path) for path in includes)
            if source.name in ('audio.cpp', 'aac_eld_decoder.c'):
                # FFmpeg's VERSION file otherwise shadows libc++'s <version> on macOS.
                flags.extend('-iquote' + str(path) for path in audio_includes)
            flags.extend('-D' + define for define in defines)
            if plist in source.parents:
                flags.append('-DHAVE_CONFIG_H')
            subprocess.run([tools / ('clang++' if cpp else 'clang'), *flags,
                            '-c', source, '-o', obj], check=True)
            return obj

        with ThreadPoolExecutor(max_workers=8) as pool:
            objects = list(pool.map(compile_source, enumerate(sources)))
        subprocess.run([tools / 'clang++', *common, *linker, '-static-libstdc++',
                        *objects, *audio_archives, archives / 'libssl.a', archives / 'libcrypto.a',
                        '-lc++abi', '-lunwind', '-lm', '-ldl', '-lhilog_ndk.z',
                        '-o', output / 'libflowcast_live.so'], check=True)

    subprocess.run([tools / 'clang', *common, *linker, '-O3', '-shared',
                    COMPAT / 'pixel.cpp', COMPAT / 'layer.cpp', '-std=c++17', '-ldl', '-o', output / 'libflowcastpixel.so'], check=True)


if __name__ == '__main__':
    main()
