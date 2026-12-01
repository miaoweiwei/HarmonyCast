#!/usr/bin/env python3
"""Package FlowCast's Java FA sources with the project's Hvigor 2.4 and signing settings."""
import argparse
from contextlib import contextmanager, ExitStack
import fcntl
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

SOURCES = Path(__file__).resolve().parent
OUTPUT_DIR = Path('entry/build/default/outputs/default')
NATIVE_LIBS = ('libflowcast_live.so', 'libflowcastpixel.so')


def ability_source():
    # This Hvigor release compiles its generated page.temp as a single Java input.
    # Keep authored classes in normal source files and combine only at build time.
    imports = set()
    classes = []
    for source in [SOURCES / 'MainAbility.java', *sorted(SOURCES.glob('Tv*.java'))]:
        body = source.read_text()
        imports.update(re.findall(r'^import [^;]+;', body, re.MULTILINE))
        body = re.sub(r'^(package|import) [^;]+;\s*', '', body, flags=re.MULTILINE)
        classes.append(body.strip())
    return '\n\n'.join(['package com.miaoweiwei.flowcast;', '\n'.join(sorted(imports)), *classes]) + '\n'


@contextmanager
def temporary_template(path, value):
    previous = path.read_bytes()
    path.write_text(value)
    try:
        yield
    finally:
        path.write_bytes(previous)


def run_hvigor(command, task, project, env):
    # Hvigor 2.4 can exit with code zero after reporting a failed task.
    failed = False
    with subprocess.Popen([*command, task, '--no-daemon'], cwd=project, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, errors='replace') as process:
        for line in process.stdout:
            print(line, end='', flush=True)
            if 'BUILD FAILED' in line and re.match(r'^\s*>?\s*hvigor\b', line):
                failed = True
        code = process.wait()
    if failed or code:
        raise SystemExit(f'Hvigor {task} failed (exit code {code}). See the task output above.')


def verify_tv_hap(path, project):
    libraries = {f'libs/arm64-v8a/{name}': project / 'entry/libs/arm64-v8a' / name for name in NATIVE_LIBS}
    required = {'config.json', 'classes.dex', *libraries}
    files = {}
    try:
        with zipfile.ZipFile(path) as built:
            for item in built.infolist():
                data = built.read(item)  # Reading every entry also checks its CRC.
                if item.filename in required:
                    files[item.filename] = data
        manifest = json.loads(files['config.json'])
        app, module = manifest['app'], manifest['module']
        if (app['bundleName'] != 'com.miaoweiwei.flowcast' or app['apiVersion']['compatible'] != 8
                or module['deviceType'] != ['tv'] or module['distro']['moduleType'] != 'entry'
                or module['distro']['moduleName'] != 'entry' or module['mainAbility'] != '.MainAbility'):
            raise ValueError('manifest does not describe the API 8 FlowCast TV entry application')
        if not files['classes.dex'].startswith(b'dex\n') or b'Lcom/miaoweiwei/flowcast/MainAbility;' not in files['classes.dex']:
            raise ValueError('missing compiled FA MainAbility')
        for name, source in libraries.items():
            if not files[name] or files[name] != source.read_bytes():
                raise ValueError(f'{name} differs from the current build')
    except (zipfile.BadZipFile, ValueError, KeyError, TypeError, OSError) as error:
        raise SystemExit(f'Hvigor assembleHap produced an invalid HAP: {path.name} ({error})') from error


def assemble(command, project, env):
    pattern = '*/build/*/outputs/*/*.hap'
    previous = list(project.glob(pattern))
    # clean removes existing signed as well as unsigned packages. Keep them
    # outside its output tree until the current invocation produces a package.
    with tempfile.TemporaryDirectory(prefix='.previous-haps-', dir=project) as temporary:
        backups = {}
        try:
            for index, package in enumerate(previous):
                backup = Path(temporary) / str(index)
                package.replace(backup)
                backups[package] = backup
            run_hvigor(command, 'clean', project, env)
            run_hvigor(command, 'assembleHap', project, env)
            outputs = project / OUTPUT_DIR
            packages = [outputs / f'entry-default-{kind}.hap' for kind in ('signed', 'unsigned')]
            generated = [path for path in packages if path.is_file()]
            if not generated:
                raise SystemExit('Hvigor assembleHap finished without generating a signed or unsigned TV entry HAP.')
            for package in generated:
                verify_tv_hap(package, project)
        except BaseException:
            for package in project.glob(pattern):
                if package not in previous:
                    package.unlink()
            for package, backup in backups.items():
                package.parent.mkdir(parents=True, exist_ok=True)
                backup.replace(package)
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('project', type=Path, help='FA project with SDK and local Hvigor dependencies')
    parser.add_argument('--node', default='node')
    args = parser.parse_args()
    project = args.project.resolve()
    modules = project / 'node_modules'
    templates = (modules / '@ohos/hvigor-ohos-plugin/res/template/ability').resolve()
    if project not in templates.parents:
        parser.error('use a project-local installation of the legacy Hvigor plugin')
    hvigor = [args.node, str(modules / '@ohos/hvigor/bin/hvigor-simple.js')]
    shell = templates / 'shell/page-shell.temp'
    # Hvigor consumes both templates during clean + assemble. Serialize other builds
    # in this isolated project until the original plugin templates are restored.
    with shell.open('rb') as guard, ExitStack() as stack:
        fcntl.flock(guard, fcntl.LOCK_EX)
        stack.enter_context(temporary_template(templates / 'page.temp', ability_source()))
        stack.enter_context(temporary_template(shell, (SOURCES / 'page-shell.java.in').read_text()))
        # D8 in this SDK needs names for the synthetic parameters emitted by
        # recent javac versions for a nested codec callback.
        env = os.environ.copy()
        env['JDK_JAVAC_OPTIONS'] = (env.get('JDK_JAVAC_OPTIONS', '') + ' -parameters').strip()
        assemble(hvigor, project, env)


if __name__ == '__main__':
    main()
