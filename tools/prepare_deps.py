#!/usr/bin/env python3
"""Fetch checksum-pinned sources and build static OpenSSL for the HarmonyOS arm64 SDK."""
import argparse
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1]


def host_dead_code_flags():
    if sys.platform.startswith('linux'):
        return ['-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections']
    return ['-ffunction-sections', '-Wl,-dead_strip']


def host_libcrypto(sdk):
    override = os.getenv('FLOWCAST_HOST_LIBCRYPTO')
    lib = Path(override) if override else next((sdk / 'llvm/python3/lib').glob('python*/lib/libcrypto.3.dylib'), None)
    if not lib or not lib.is_file():
        raise SystemExit("Native tests need DevEco's Mac host libcrypto or FLOWCAST_HOST_LIBCRYPTO")
    return lib


def native_sdk(hint):
    candidates = [Path(hint)] if hint else []
    if os.environ.get('DEVECO_SDK_HOME'):
        candidates.append(Path(os.environ['DEVECO_SDK_HOME']))
    candidates.append(Path('/Applications/DevEco-Studio.app/Contents/sdk'))
    for base in candidates:
        for suffix in ['', 'default/openharmony/native', 'openharmony/native', 'native']:
            candidate = base / suffix
            if (candidate / 'llvm/bin/aarch64-unknown-linux-ohos-clang').is_file() and (candidate / 'sysroot').is_dir():
                return candidate.resolve()
    raise SystemExit('Native SDK not found. Pass --sdk-root or set DEVECO_SDK_HOME.')


def digest(path):
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def archive_for(name, item, deps):
    cache = deps / 'cache'
    cache.mkdir(parents=True, exist_ok=True)
    archive = cache / (name + '-' + item['version'] + '.tar.gz')
    if not archive.exists():
        print('Downloading ' + name + ' ' + item['version'], flush=True)
        with tempfile.NamedTemporaryFile(dir=cache, delete=False) as output:
            temporary = Path(output.name)
            with urllib.request.urlopen(item['url'], timeout=90) as response:
                shutil.copyfileobj(response, output)
        if digest(temporary) != item['sha256']:
            raise RuntimeError('Downloaded checksum mismatch; untrusted archive retained at ' + str(temporary))
        temporary.rename(archive)
    if digest(archive) != item['sha256']:
        raise RuntimeError('Cached checksum mismatch: ' + str(archive))
    return archive


def extract_source(archive, destination, sha):
    # Keep the original marker names so existing .deps trees can be reused.
    marker = destination / '.harmonycast-source.json'
    if destination.exists():
        if marker.is_file() and json.loads(marker.read_text())['sha256'] == sha:
            return
        raise RuntimeError('Existing source was not prepared from the pinned archive: ' + str(destination))
    temporary = Path(tempfile.mkdtemp(prefix='extract-', dir=destination.parent))
    with tarfile.open(archive, 'r:gz') as source:
        members = source.getmembers()
        roots = {PurePosixPath(m.name).parts[0] for m in members if PurePosixPath(m.name).parts}
        if len(roots) != 1 or len(members) > 100000 or sum(m.size for m in members) > 512 * 1024 * 1024:
            raise RuntimeError('Unexpected archive shape or size')
        for member in members:
            path = PurePosixPath(member.name)
            if path.is_absolute() or '..' in path.parts or not (member.isfile() or member.isdir()):
                raise RuntimeError('Unsafe archive entry: ' + member.name)
            relative = Path(*path.parts[1:])
            target = temporary / relative
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                target.parent.mkdir(parents=True, exist_ok=True)
                with source.extractfile(member) as src, target.open('xb') as output:
                    shutil.copyfileobj(src, output)
                target.chmod(member.mode & 0o755)
    (temporary / '.harmonycast-source.json').write_text(json.dumps({'sha256': sha}) + chr(10))
    temporary.rename(destination)


def prepare(sdk, jobs):
    deps = ROOT / '.deps'
    (deps / 'sources').mkdir(parents=True, exist_ok=True)
    manifest = json.loads((ROOT / 'third_party/sources.json').read_text())
    for name, item in manifest.items():
        extract_source(archive_for(name, item, deps), deps / 'sources' / (name + '-' + item['version']), item['sha256'])
    prefix = deps / 'openssl-aarch64'
    stamp = prefix / '.harmonycast-build.json'
    identity = {'source': manifest['openssl']['sha256'], 'sdk': str(sdk), 'target': 'linux-aarch64'}
    outputs = [prefix / 'lib/libcrypto.a', prefix / 'lib/libssl.a', prefix / 'include/openssl/ssl.h']
    if stamp.is_file() and json.loads(stamp.read_text()) == identity and all(p.is_file() for p in outputs):
        print('OpenSSL is already prepared.')
        return
    for tool in ['perl', 'make']:
        if not shutil.which(tool):
            raise SystemExit('Required build tool not found: ' + tool)
    source = deps / 'sources' / ('openssl-' + manifest['openssl']['version'])
    llvm = sdk / 'llvm/bin'
    env = os.environ.copy()
    env['CC'] = str(llvm / 'aarch64-unknown-linux-ohos-clang') + ' --sysroot=' + str(sdk / 'sysroot')
    env['AR'] = str(llvm / 'llvm-ar')
    env['RANLIB'] = str(llvm / 'llvm-ranlib')
    env['NM'] = str(llvm / 'llvm-nm')
    env['CROSS_COMPILE'] = ''
    logs = deps / 'logs'
    logs.mkdir(exist_ok=True)
    commands = [
        ['perl', 'Configure', 'linux-aarch64', '--prefix=' + str(prefix), '--libdir=lib',
         'no-shared', 'no-tests', 'no-apps', 'no-docs', 'no-engine', 'no-module', 'no-async', 'no-ssl3', 'no-comp'],
        ['make', '-j' + str(jobs)], ['make', 'install_sw']
    ]
    print('Building OpenSSL; log: ' + str(logs / 'openssl.log'), flush=True)
    with (logs / 'openssl.log').open('w') as log:
        for command in commands:
            subprocess.run(command, cwd=source, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    if not all(p.is_file() for p in outputs):
        raise RuntimeError('OpenSSL install did not produce the expected static libraries and headers')
    stamp.write_text(json.dumps(identity, indent=2) + chr(10))
    print('Dependencies ready: ' + str(deps))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root', help='Native SDK directory or DevEco SDK root')
    parser.add_argument('--jobs', type=int, default=min(8, os.cpu_count() or 2))
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be positive')
    prepare(native_sdk(args.sdk_root), args.jobs)
