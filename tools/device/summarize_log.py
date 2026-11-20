#!/usr/bin/env python3
"""把真机日志压缩成可粘贴的摘要：握手、解码统计、音频、关闭原因。

用法: python3 tools/device/summarize_log.py LOG
不做任何结论性判断，只统计出现次数与首末行。
"""
import re
import sys
from collections import Counter

PATTERNS = {
    'handshake': re.compile(r'request (\d+)x(\d+)'),
    'picture': re.compile(r'video picture=(\d+)x(\d+)'),
    'decoder': re.compile(r'vdec in=(\d+) ok=(\d+) .*out=(\d+)'),
    'audio': re.compile(r'aac-eld ok frames=(\d+)'),
    'close': re.compile(r'event channel closed.*'),
    'grant': re.compile(r'background task (?:granted|id=)\S*'),
    'freeze': re.compile(r'Freeze'),
}


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    counts = Counter()
    first = {}
    last = {}
    errors = 0
    with open(sys.argv[1], encoding='utf-8', errors='replace') as handle:
        for line in handle:
            if ' err=' in line:
                match = re.search(r'err=(\d+)', line)
                if match and match.group(1) != '0':
                    errors += 1
            for name, pattern in PATTERNS.items():
                match = pattern.search(line)
                if match:
                    counts[name] += 1
                    first.setdefault(name, line.strip())
                    last[name] = line.strip()
    for name in PATTERNS:
        if counts[name]:
            print(name, 'count=' + str(counts[name]))
            print('  first:', first[name][:160])
            print('  last :', last[name][:160])
    print('decoder errors:', errors)


if __name__ == '__main__':
    main()
