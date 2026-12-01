#!/usr/bin/env python3
"""Replay FDK-encoded AAC music and mirroring packets through the phone PCM output."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from prepare_deps import ROOT, native_sdk
from test_tv_audio import pinned_codecs, system_codecs


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root')
    parser.add_argument('--deps-dir', type=Path, default=os.getenv('FLOWCAST_TV_AUDIO_DEPS'))
    args = parser.parse_args()
    sdk = native_sdk(args.sdk_root)
    includes, libs = pinned_codecs(args.deps_dir.resolve(), sdk) if args.deps_dir else system_codecs()
    cpp = ROOT / 'entry/src/main/cpp'
    with tempfile.TemporaryDirectory(prefix='flowcast-phone-aac-') as temporary:
        test = Path(temporary) / 'phone-aac'
        subprocess.run(['clang++', '-std=c++17', '-pthread', '-I' + str(cpp), *includes,
                        '-idirafter', sdk / 'sysroot/usr/include', '-x', 'c++', cpp / 'aac_eld_decoder.c',
                        cpp / 'alac_decoder.c', '-x', 'none', cpp / 'audio_renderer.cpp',
                        ROOT / 'tools/test_phone_aac.cpp', *libs, '-lm', '-o', test], check=True)
        subprocess.run([test], check=True)


if __name__ == '__main__':
    main()
