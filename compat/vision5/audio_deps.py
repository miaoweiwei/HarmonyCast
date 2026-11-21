"""Build the two TV audio decoders against the legacy aarch64 sysroot."""
from concurrent.futures import ThreadPoolExecutor
import fcntl
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from prepare_deps import archive_for, extract_source

FFMPEG = {
    'version': '7.1.5',
    'url': 'https://ffmpeg.org/releases/ffmpeg-7.1.5.tar.gz',
    'sha256': 'a3cc1c02de1e25e7ff988600c901a4f5c5303651565a2feaf8e59a25d5af782d',
}
FDK_MODULES = ('libAACdec', 'libArithCoding', 'libDRCdec', 'libFDK', 'libMpegTPDec',
               'libPCMutils', 'libSACdec', 'libSBRdec', 'libSYS')


def prepare_source(deps, name, pin):
    source = deps / 'sources' / (name + '-' + pin['version'])
    extract_source(archive_for(name, pin, deps), source, pin['sha256'])
    return source


def build_fdk(source, build, llvm, flags, jobs):
    modules = [source / name for name in FDK_MODULES]
    includes = [path / 'include' for path in modules] + [source / 'libAACdec/src', source / 'libSACdec/src']
    files = [cpp for path in modules for cpp in sorted((path / 'src').glob('*.cpp'))]

    def compile_file(item):
        index, cpp = item
        obj = build / f'fdk-{index}.o'
        subprocess.run([llvm / 'clang++', *flags, '-O2', '-fPIC', '-std=c++11',
                        '-fno-rtti', '-fno-exceptions', '-w', *['-I' + str(p) for p in includes],
                        '-c', cpp, '-o', obj], check=True)
        return obj

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        objects = list(pool.map(compile_file, enumerate(files)))
    subprocess.run([llvm / 'llvm-ar', 'rcs', build / 'libfdk-aac.a', *objects], check=True)


def build_ffmpeg(source, build, llvm, sysroot, jobs):
    # The API 7 sysroot declares mmap() in sys/mman.h and MAP_PRIVATE in linux/mman.h.
    subprocess.run([source / 'configure', '--disable-everything', '--disable-autodetect',
                    '--disable-programs', '--disable-doc', '--disable-network', '--disable-swscale',
                    '--disable-swresample', '--disable-avdevice', '--disable-avformat',
                    '--disable-avfilter', '--disable-postproc', '--disable-asm', '--disable-pthreads',
                    '--enable-small', '--enable-pic', '--enable-decoder=alac', '--enable-cross-compile',
                    '--arch=aarch64', '--target-os=linux', '--cc=' + str(llvm / 'clang'),
                    '--ar=' + str(llvm / 'llvm-ar'), '--ranlib=' + str(llvm / 'llvm-ranlib'),
                    '--sysroot=' + str(sysroot),
                    '--extra-cflags=--target=aarch64-linux-ohos -include linux/mman.h',
                    '--extra-ldflags=--target=aarch64-linux-ohos -fuse-ld=lld --rtlib=compiler-rt'],
                   cwd=build, check=True)
    subprocess.run(['make', f'-j{jobs}', 'libavcodec/libavcodec.a', 'libavutil/libavutil.a'],
                   cwd=build, check=True)


def audio_dependencies(sdk, deps, jobs=8):
    deps.mkdir(parents=True, exist_ok=True)
    (deps / 'sources').mkdir(exist_ok=True)
    fdk_pin = json.loads((ROOT / 'third_party/sources.json').read_text())['fdk-aac']
    llvm = sdk / 'llvm/bin'
    sysroot = sdk / 'sysroot'
    compiler = subprocess.check_output([llvm / 'clang', '--version'])
    key = hashlib.sha256(Path(__file__).read_bytes() + compiler + str(sdk).encode()
                         + fdk_pin['sha256'].encode()).hexdigest()[:16]
    cached = deps / ('vision5-audio-' + key)
    with (deps / 'vision5-audio.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        ffmpeg = prepare_source(deps, 'ffmpeg', FFMPEG)
        fdk = prepare_source(deps, 'fdk-aac', fdk_pin)
        if not cached.is_dir():
            with tempfile.TemporaryDirectory(dir=deps, prefix='build-tv-audio-') as temporary:
                build = Path(temporary)
                build_ffmpeg(ffmpeg, build, llvm, sysroot, jobs)
                build_fdk(fdk, build, llvm, ['--target=aarch64-linux-ohos', '--sysroot=' + str(sysroot)], jobs)
                install = build / 'install'
                (install / 'libavutil').mkdir(parents=True)
                for item in ('libavcodec/libavcodec.a', 'libavutil/libavutil.a', 'libfdk-aac.a'):
                    shutil.copy2(build / item, install)
                shutil.copy2(build / 'libavutil/avconfig.h', install / 'libavutil')
                install.rename(cached)
    return ([ffmpeg, cached, fdk / 'libAACdec/include', fdk / 'libSYS/include'],
            [cached / 'libavcodec.a', cached / 'libavutil.a', cached / 'libfdk-aac.a'])
