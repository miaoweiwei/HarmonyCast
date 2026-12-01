#!/usr/bin/env python3
"""把真机日志压缩成可粘贴的摘要：握手、解码统计、音频、关闭原因。

用法: python3 tools/device/summarize_log.py LOG
统计出现次数，输出首末次匹配的诊断字段。
"""
import re
import sys
from collections import Counter

PATTERNS = {
    'handshake': re.compile(r'display handshake request \d+x\d+(?: maxFPS=\d+)?'),
    'display_request': re.compile(r'native display request \d+x\d+ queued result=-?\d+'),
    'picture': re.compile(r'video picture=\d+x\d+(?: buffer=\d+x\d+)?'),
    'decoder': re.compile(r'vdec in=\d+ ok=\d+(?: again=\d+)? err=(?P<errors>\d+) out=\d+(?: q=\d+)?'),
    'audio': re.compile(r'aac-eld ok frames=\d+(?: (?:samples|spf|peak|rpeak|ring|state|vol|restarts)=[\d.-]+)*'),
    'close': re.compile(r'(?:event channel closed|AirPlay event closed)(?: (?:session|cause|errno|peek|kind)=-?\d+)*'),
    'grant': re.compile(r'后台任务已申请 id=-?\d+|background task (?:granted(?: id=\d+)?|id=\d+)'),
    'freeze': re.compile(r'\b(?:FROZEN_AFTER_ENTER_BG|Freeze)\b', re.IGNORECASE),
}


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    counts = Counter()
    first = {}
    last = {}
    error_samples = 0
    with open(sys.argv[1], encoding='utf-8', errors='replace') as handle:
        for line in handle:
            for name, pattern in PATTERNS.items():
                match = pattern.search(line)
                if match:
                    counts[name] += 1
                    first.setdefault(name, match.group())
                    last[name] = match.group()
                    if name == 'decoder' and int(match.group('errors')) != 0:
                        error_samples += 1
    for name in PATTERNS:
        if counts[name]:
            print(name, 'count=' + str(counts[name]))
            print('  first:', first[name][:160])
            print('  last :', last[name][:160])
    print('decoder samples with nonzero err:', error_samples)


if __name__ == '__main__':
    main()
