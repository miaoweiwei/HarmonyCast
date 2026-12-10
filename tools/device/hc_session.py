"""Restart the Stage receiver or capture its live hilog on an explicit HDC target."""
import argparse
from contextlib import ExitStack
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from hc_ui import HDC_ERROR, check_hdc, hdc_path, require_target, run


BUNDLE = 'com.miaoweiwei.flowcast'
# Older installed builds emit the pre-rename tag. hilog -T accepts a comma-separated list.
RECEIVER_LOG_TAGS = 'FlowCast,HarmonyCast'


def restart(shell):
    check_hdc(run([*shell, 'aa', 'force-stop', BUNDLE]), 'aa force-stop')
    check_hdc(run([*shell, 'aa', 'start', '-a', 'EntryAbility', '-b', BUNDLE]), 'aa start')
    for attempt in range(6):
        if attempt:
            time.sleep(0.5)
        result = run([*shell, 'pidof', BUNDLE])
        pid = result.stdout.strip()
        if result.returncode == 1 and not (pid or result.stderr.strip()):
            continue
        check_hdc(result, 'pidof')
        if re.fullmatch(r'[1-9][0-9]*', pid):
            print('pid=' + pid)
            logs = run([*shell, 'hilog', '-x', '-T', RECEIVER_LOG_TAGS, '-P', pid])
            check_hdc(logs, 'hilog')
            print('\n'.join(logs.stdout.splitlines()[-40:]))
            return
        if pid:
            raise SystemExit('pidof returned no unique receiver PID')
    raise SystemExit('receiver PID not found after launch')


def capture(shell, pid, output):
    if not re.fullmatch(r'[1-9][0-9]*', pid):
        raise SystemExit('expected a positive receiver PID')
    print('capturing receiver logs to ' + str(output) + ' (Ctrl-C to stop)', flush=True)
    with subprocess.Popen([*shell, 'hilog', '-T', RECEIVER_LOG_TAGS, '-P', pid], stdout=subprocess.PIPE) as reader, \
            ExitStack() as files:
        log = None
        try:
            for line in reader.stdout:
                # HDC also reports transport errors on stdout with status zero.
                if log is None and not line.strip():
                    continue
                message = line.decode('utf-8', errors='replace')
                if HDC_ERROR.match(message):
                    raise SystemExit('hilog failed: ' + message.strip())
                if log is None:
                    log = files.enter_context(output.open('wb'))
                log.write(line)
                log.flush()
            if reader.wait():
                raise SystemExit('hilog exited with status ' + str(reader.returncode))
            if log is None:
                raise SystemExit('hilog ended before returning a log record')
        finally:
            if reader.poll() is None:
                reader.terminate()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest='action', required=True)
    start = actions.add_parser('restart', usage='hc_restart.sh SERIAL [HDC]')
    start.add_argument('serial')
    start.add_argument('hdc', nargs='?')
    record = actions.add_parser('capture', usage='hc_capture.sh SERIAL PID OUT')
    record.add_argument('serial')
    record.add_argument('pid')
    record.add_argument('output', type=Path)
    args = parser.parse_args()
    hdc = hdc_path(getattr(args, 'hdc', None) or os.getenv('HDC'))
    require_target(hdc, args.serial)
    shell = [hdc, '-t', args.serial, 'shell']
    if args.action == 'restart':
        restart(shell)
    else:
        capture(shell, args.pid, args.output)


if __name__ == '__main__':
    try:
        main()
    except KeyboardInterrupt:
        sys.exit(130)
