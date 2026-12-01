#!/usr/bin/env python3
"""通过 HDC 读取 HarmonyOS 设备界面并执行最小点击。

仅使用公开的 uitest/hdc 命令，不注入、不绕过锁屏。
脚本每次点击前读取当前布局，通过匹配条件或 Toggle 序号选定控件。
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

DEFAULT_HDC = '/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/hdc'
HDC_ERROR = re.compile(r'^\s*(?:\[fail(?:ed)?\]|fail(?:ed)?\b|error\b)', re.IGNORECASE | re.MULTILINE)


def hdc_path(explicit=None):
    if explicit:
        return explicit
    found = shutil.which('hdc')
    if found:
        return found
    if Path(DEFAULT_HDC).exists():
        return DEFAULT_HDC
    raise SystemExit('hdc not found; pass --hdc or add DevEco toolchains to PATH')


def run(cmd, timeout=30):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def check_hdc(result, action):
    message = (result.stdout + result.stderr).strip()
    if result.returncode or HDC_ERROR.search(message):
        raise SystemExit(action + ' failed: ' + (message or str(result.returncode)))


def require_target(hdc, serial):
    targets = run([hdc, 'list', 'targets'])
    check_hdc(targets, 'hdc list targets')
    if serial == '[Empty]' or serial not in (line.strip() for line in targets.stdout.splitlines()):
        raise SystemExit('requested HDC target is not connected')


def dump_layout(hdc, serial, tmp_dir):
    remote = '/data/local/tmp/hc-ui-' + str(abs(hash(tmp_dir))) + '.json'
    try:
        check_hdc(run([hdc, '-t', serial, 'shell', 'uitest', 'dumpLayout', '-p', remote]), 'dumpLayout')
        local = Path(tmp_dir) / 'layout.json'
        check_hdc(run([hdc, '-t', serial, 'file', 'recv', remote, str(local)]), 'file recv')
        if not local.is_file():
            raise SystemExit('file recv failed: missing layout.json')
        return json.loads(local.read_text(encoding='utf-8'))
    finally:
        run([hdc, '-t', serial, 'shell', 'rm', '-f', remote])


def nodes(tree):
    """Support both flat legacy nodes and the current attributes/children tree."""
    for item in tree if isinstance(tree, list) else [tree]:
        yield item.get('attributes', item)
        yield from nodes(item.get('children') or [])


def find(tree, **want):
    hits = []
    for attrs in nodes(tree):
        if all(attrs.get(k) == v for k, v in want.items()):
            hits.append(attrs)
    return hits


def center(attrs):
    box = attrs.get('bounds') or {}
    if isinstance(box, str):
        match = re.fullmatch(r'\[(-?\d+),\s*(-?\d+)\]\[(-?\d+),\s*(-?\d+)\]', box)
        if not match:
            raise SystemExit('unrecognized UI bounds')
        left, top, right, bottom = map(int, match.groups())
    else:
        try:
            left, top, right, bottom = (int(box[k]) for k in ('left', 'top', 'right', 'bottom'))
        except (TypeError, KeyError, ValueError) as error:
            raise SystemExit('unrecognized UI bounds') from error
    x, y = (left + right) // 2, (top + bottom) // 2
    if right <= left or bottom <= top or x < 0 or y < 0:
        raise SystemExit('UI bounds have no tappable center')
    return x, y


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['dump', 'tap', 'tap-toggle'])
    parser.add_argument('--serial', required=True)
    parser.add_argument('--hdc')
    parser.add_argument('--text', help='tap: 唯一匹配的文本')
    parser.add_argument('--type', help='tap: 唯一匹配的控件类型，如 Button/Toggle')
    parser.add_argument('--index', type=int, default=0, help='tap-toggle: 第几个 Toggle')
    args = parser.parse_args(argv)
    hdc = hdc_path(args.hdc)
    require_target(hdc, args.serial)
    with tempfile.TemporaryDirectory(prefix='hc-ui-') as tmp:
        tree = dump_layout(hdc, args.serial, tmp)
    if args.action == 'dump':
        for attrs in nodes(tree):
            text = attrs.get('text') or attrs.get('type')
            if text:
                print(attrs.get('type'), '|', text, '|', attrs.get('bounds'))
        return 0
    if args.action == 'tap-toggle':
        toggles = [a for a in nodes(tree) if a.get('type') == 'Toggle']
        if not 0 <= args.index < len(toggles):
            raise SystemExit('toggle index out of range; dump first')
        x, y = center(toggles[args.index])
    else:
        want = {}
        if args.text:
            want['text'] = args.text
        if args.type:
            want['type'] = args.type
        if not want:
            raise SystemExit('tap needs --text and/or --type')
        hits = find(tree, **want)
        if len(hits) != 1:
            raise SystemExit('expected exactly one match, got ' + str(len(hits)))
        x, y = center(hits[0])
    out = run([hdc, '-t', args.serial, 'shell', 'uitest', 'uiInput', 'click', str(x), str(y)])
    check_hdc(out, 'click')
    print('tap', x, y, (out.stdout or '').strip())
    return 0


if __name__ == '__main__':
    sys.exit(main())
