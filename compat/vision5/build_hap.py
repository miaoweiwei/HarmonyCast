#!/usr/bin/env python3
"""Package FlowCast's Java FA sources with the project's Hvigor 2.4 and signing settings."""
import argparse
from contextlib import contextmanager, ExitStack
import fcntl
import os
from pathlib import Path
import re
import subprocess

SOURCES = Path(__file__).resolve().parent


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
        for task in ['clean', 'assembleHap']:
            subprocess.run([*hvigor, task, '--no-daemon'], cwd=project, env=env, check=True)


if __name__ == '__main__':
    main()
