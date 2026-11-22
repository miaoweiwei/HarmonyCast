#!/usr/bin/env python3
"""Build a Vision 5 HAP from the repository's API 8 FA project template."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import zipfile

from audio_deps import FFMPEG, ROOT, prepare_source

COMPAT = Path(__file__).resolve().parent


def legacy_openssl(sdk, deps, pin):
    llvm = sdk / 'llvm/bin'
    compiler = subprocess.check_output([llvm / 'clang', '--version'])
    identity = hashlib.sha256(compiler + str(sdk).encode() + pin['sha256'].encode()
                              + b'linux-aarch64-no-asm-v1').hexdigest()[:16]
    cached = deps / ('vision5-openssl-' + identity)
    with (deps / 'vision5-openssl.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if cached.is_dir():
            return cached
        source = prepare_source(deps, 'openssl', pin)
        with tempfile.TemporaryDirectory(dir=deps, prefix='build-tv-openssl-') as temporary:
            build = Path(temporary)
            env = dict(os.environ,
                       CC=shlex.join([str(llvm / 'clang'), '--target=aarch64-linux-ohos',
                                      '--sysroot=' + str(sdk / 'sysroot')]),
                       AR=str(llvm / 'llvm-ar'), RANLIB=str(llvm / 'llvm-ranlib'))
            subprocess.run(['perl', source / 'Configure', 'linux-aarch64', 'no-shared', 'no-tests',
                            'no-module', 'no-asm', '--prefix=/usr/local', '--libdir=lib'],
                           cwd=build, env=env, check=True)
            subprocess.run(['make', '-j' + str(min(8, os.cpu_count() or 2)), 'build_libs'],
                           cwd=build, env=env, check=True)
            dest = build / 'install'
            subprocess.run(['make', 'install_dev', 'DESTDIR=' + str(dest)], cwd=build, env=env, check=True)
            (dest / 'usr/local').rename(cached)
    return cached


def build(project, sdk_root, native_sdk, openssl, deps, offline):
    shutil.copytree(COMPAT / 'fa', project)
    media = project / 'entry/src/main/resources/base/media'
    media.mkdir(parents=True)
    shutil.copyfile(ROOT / 'AppScope/resources/base/media/app_icon.png', media / 'icon.png')
    (project / 'local.properties').write_text(f'sdk.dir={sdk_root}/openharmony\nhwsdk.dir={sdk_root}\n')
    npm = ['npm', 'ci', '--no-audit', '--no-fund']
    if offline:
        npm.append('--offline')
    subprocess.run(npm, cwd=project, check=True)
    pins = json.loads((ROOT / 'third_party/sources.json').read_text())
    if offline:
        required = {'ffmpeg': FFMPEG, 'fdk-aac': pins['fdk-aac']}
        if openssl is None:
            required['openssl'] = pins['openssl']
        for name, pin in required.items():
            archive = deps / 'cache' / (name + '-' + pin['version'] + '.tar.gz')
            if not archive.is_file():
                raise SystemExit('Offline build requires the cached source archive ' + str(archive))
    (deps / 'sources').mkdir(parents=True, exist_ok=True)
    if openssl is None:
        openssl = legacy_openssl(native_sdk, deps, pins['openssl'])
    libs = project / 'entry/libs/arm64-v8a'
    subprocess.run([sys.executable, COMPAT / 'build_native.py', '--native-sdk', native_sdk,
                    '--openssl', openssl, '--deps-dir', deps, '--out-dir', libs], check=True)
    subprocess.run([sys.executable, COMPAT / 'build_hap.py', project], check=True)
    hap = project / 'entry/build/default/outputs/default/entry-default-unsigned.hap'
    with zipfile.ZipFile(hap) as package:
        manifest = json.loads(package.read('config.json'))
        if (manifest['app']['bundleName'] != 'com.miaoweiwei.flowcast'
                or manifest['app']['apiVersion']['compatible'] != 8
                or manifest['module']['deviceType'] != ['tv']):
            raise RuntimeError('HAP manifest does not describe the API 8 FlowCast TV application')
        for library in ('libflowcast_live.so', 'libflowcastpixel.so'):
            if package.read('libs/arm64-v8a/' + library) != (libs / library).read_bytes():
                raise RuntimeError('Native library differs from the current build: ' + library)
        if b'Lcom/miaoweiwei/flowcast/MainAbility;' not in package.read('classes.dex'):
            raise RuntimeError('HAP is missing the compiled FA MainAbility')
    return hap


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root', required=True, type=Path,
                        help='API 8 SDK root containing openharmony/8 and hmscore/3.0.0_8')
    parser.add_argument('--native-sdk', required=True, type=Path, help='Huawei API 7 native SDK')
    parser.add_argument('--openssl', type=Path, help='optional existing API 7 static OpenSSL build')
    parser.add_argument('--deps-dir', type=Path, default=ROOT / '.deps/vision5',
                        help='cache of pinned native sources and API 7 static libraries')
    parser.add_argument('--offline', action='store_true', help='use only cached npm and native archives')
    parser.add_argument('--project', type=Path, help='retain the generated project in a new directory')
    parser.add_argument('--output', type=Path, default=ROOT / 'compat/vision5/build/FlowCast-Vision5-unsigned.hap')
    args = parser.parse_args()
    sdk = args.sdk_root.resolve()
    native = args.native_sdk.resolve()
    for required in (sdk / 'openharmony/8/js', sdk / 'openharmony/8/toolchains',
                     sdk / 'hmscore/3.0.0_8/toolchains', native / 'llvm/bin/clang', native / 'sysroot'):
        if not required.exists():
            parser.error('missing SDK component: ' + str(required))
    if args.project and args.project.exists():
        parser.error('--project requires a new directory')
    if args.project and COMPAT / 'fa' in args.project.resolve().parents:
        parser.error('create the generated project outside the source template')
    output = args.output.resolve()
    with tempfile.TemporaryDirectory(prefix='flowcast-tv-fa-') as temporary:
        project = args.project.resolve() if args.project else Path(temporary) / 'fa'
        hap = build(project, sdk, native, args.openssl.resolve() if args.openssl else None,
                    args.deps_dir.resolve(), args.offline)
        output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=output.parent) as staging:
            staged = Path(staging) / output.name
            shutil.copyfile(hap, staged)
            staged.replace(output)
    print('Built ' + str(output), flush=True)


if __name__ == '__main__':
    main()
