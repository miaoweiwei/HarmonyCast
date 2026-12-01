"""Run the phone's AirPlay core and the Vision 5 receiver on Linux loopback.

Requires a GNU-compatible linker, C/C++ compilers and host OpenSSL headers
and libcrypto. Run with python3 tools/test_receiver_loopback.py.
"""
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from email.parser import BytesHeaderParser
import math
import os
from pathlib import Path
import plistlib
import re
import select
import socket
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
CPP = ROOT / 'entry/src/main/cpp'
LOOPBACK = '127.0.0.1'
DEVICE_ID = '02:48:43:00:00:01'


def build(folder):
    ux = CPP / 'uxplay-lib'
    plist = CPP / 'libplist'
    cmake = (CPP / 'CMakeLists.txt').read_text()
    # Use the same protocol and plist source lists as the device build.
    sources = [ux / path for path in re.findall(r'\$\{UX\}/([^\s)]+\.c)\b', cmake)]
    sources += [plist / path for path in re.findall(r'\$\{PLIST\}/([^\s)]+\.c)\b', cmake)]
    sources += [CPP / name for name in ('cast_server.cpp', 'host_ohos.c', 'dnssd_ohos.c', 'airplay_events.cpp')]
    sources += [ROOT / 'compat/vision5/receiver.cpp', ROOT / 'tools/receiver_loopback_platform.c',
                ROOT / 'tools/receiver_loopback_main.cpp']
    include = [CPP, ux, ux / 'playfair', ux / 'fairplay_v2', ux / 'llhttp', plist / 'include', plist / 'src']
    flags = ['-DSTANDALONE', '-DTARGET_POSIX', '-D_LINUX', '-DNOHOLD', '-DPLIST_230',
             '-D_GNU_SOURCE', '-D_FILE_OFFSET_BITS=64', '-DOPENSSL_API_COMPAT=0x10101000L',
             '-pthread', *['-I' + str(path) for path in include]]
    cc, cxx = os.environ.get('CC', 'cc'), os.environ.get('CXX', 'c++')

    def compile_source(source):
        obj = folder / (source.name + '.o')
        compiler = [cxx, '-std=c++17'] if source.suffix == '.cpp' else [cc, '-std=gnu11']
        extra = ['-DHAVE_CONFIG_H'] if plist in source.parents else []
        if source.name == 'receiver.cpp':
            extra.append('-Dmain=vision5_receiver_main')
        if source.name == 'dnssd_ohos.c':
            extra.append('-Dgetifaddrs=test_no_interfaces')
        subprocess.run([*compiler, *flags, *extra, '-c', source, '-o', obj], check=True)
        return obj

    with ThreadPoolExecutor(max_workers=4) as pool:
        objects = list(pool.map(compile_source, sources))
    executable = folder / 'receiver'
    subprocess.run([cxx, *objects, '-pthread', '-lcrypto', '-lm', '-Wl,--wrap=socket',
                    '-Wl,--wrap=bind', '-Wl,--wrap=connect', '-o', executable], check=True)
    return executable


def read_exact(stream, count):
    data = stream.read(count)
    if len(data) != count:
        raise EOFError(f'received {len(data)} of {count} bytes')
    return data


class Bridge:
    def __init__(self, sock, stream):
        self.sock = sock
        self.stream = stream

    def command(self, code, arg=0, value=0):
        self.sock.sendall(struct.pack('!iii', code, arg, value))

    def response(self, expected):
        while True:
            kind, first, second, timestamp = struct.unpack('!iiiQ', read_exact(self.stream, 20))
            if kind == -1:
                assert timestamp <= 0xffffffff  # Stats carry the native event-channel generation.
            else:
                assert timestamp == 0
            if kind == 0:  # Asynchronous connection-count notification.
                continue
            assert kind == expected, (kind, expected)
            return first, second

    def stats(self):
        self.command(4)
        discovery, idle = self.response(-1)
        assert discovery == 1  # Offline with multicast disabled.
        values = struct.unpack('!12I', read_exact(self.stream, 48))
        assert values[-1] == 0  # Did not request an advertised name.
        return idle, values[8]  # Number of visible clients.

    def stop_if_idle(self, request_id):
        self.command(6, request_id)
        identifier, stopped = self.response(-7)
        assert identifier == request_id
        return stopped


@contextmanager
def receiver(executable, folder, name, width, height, fps, mode):
    with socket.socket() as listener:
        listener.bind((LOOPBACK, 0))
        listener.listen(1)
        listener.settimeout(5)
        process = subprocess.Popen([executable, str(listener.getsockname()[1]), folder / 'receiver.pem',
                                    name, DEVICE_ID, str(width), str(height), '0', str(fps), str(mode)])
        try:
            sock, _ = listener.accept()
            with sock, sock.makefile('rb') as stream:
                sock.settimeout(5)
                port, length = struct.unpack('!II', read_exact(stream, 8))
                assert 0 < port <= 65535 and 0 < length <= 63
                assert read_exact(stream, length).decode() == name
                yield Bridge(sock, stream), port
            assert process.wait(timeout=5) == 0
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()


def check_info(sock, stream, sequence, name, width, height, fps):
    sock.sendall(f'GET /info RTSP/1.0\r\nCSeq: {sequence}\r\n\r\n'.encode('ascii'))
    assert stream.readline() == b'RTSP/1.0 200 OK\r\n'
    lines = []
    while True:
        line = stream.readline()
        if line == b'\r\n':
            break
        if not line:
            raise EOFError('incomplete RTSP headers')
        lines.append(line)
    headers = BytesHeaderParser().parsebytes(b''.join(lines))
    assert headers['CSeq'] == str(sequence)
    assert headers['Content-Type'] == 'application/x-apple-binary-plist'
    info = plistlib.loads(read_exact(stream, int(headers['Content-Length'])), fmt=plistlib.FMT_BINARY)
    assert info['name'] == name and info['deviceID'].upper() == DEVICE_ID
    display, = info['displays']
    assert (display['width'], display['height']) == (width, height), display
    assert (display['widthPixels'], display['heightPixels']) == (width, height), display
    assert display['maxFPS'] == fps and math.isclose(display['refreshRate'], 1 / fps), display


def exercise(executable, folder, name, fps, mode):
    with receiver(executable, folder, name, 1920, 1080, fps, mode) as (bridge, port):
        assert bridge.stats() == (1, 0)
        with socket.create_connection((LOOPBACK, port), timeout=5) as peer, peer.makefile('rb') as stream:
            check_info(peer, stream, 1, name, 1920, 1080, fps)
            assert bridge.stats() == (0, 1 if mode == 0 else 0)
            assert bridge.stop_if_idle(1) == 0
            bridge.command(1, 3840, 2160)
            bridge.stats()  # Barrier: the receiver has consumed the display change.
            check_info(peer, stream, 2, name, 3840, 2160, 30)
        deadline = time.monotonic() + 5
        while bridge.stats() != (1, 0):
            if time.monotonic() > deadline:
                raise AssertionError('receiver stayed busy after the sender disconnected')
            time.sleep(0.02)
        assert bridge.stop_if_idle(2) == 1
        try:
            with socket.create_connection((LOOPBACK, port), timeout=2):
                raise AssertionError('listener still accepted a connection after idle stop')
        except ConnectionRefusedError:
            pass


def exercise_phone(executable, folder):
    process = subprocess.Popen([executable, '--phone', folder / 'phone.pem'],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def command(code):
        process.stdin.write(code)
        process.stdin.flush()
        if not select.select([process.stdout], [], [], 5)[0]:
            raise AssertionError('phone receiver lifecycle operation timed out')
        return int(process.stdout.readline())

    try:
        stop_times = []
        open_fds = []
        for _ in range(2):
            port = command(b's')
            with socket.create_connection((LOOPBACK, port), timeout=5) as peer, peer.makefile('rb') as stream:
                check_info(peer, stream, 1, 'Loopback Phone', 1920, 1080, 60)
                start = time.monotonic()
                assert command(b'h') == 0
                assert peer.recv(1) == b'', 'connected sender did not receive EOF'
                stop_times.append(time.monotonic() - start)
            try:
                with socket.create_connection((LOOPBACK, port), timeout=2):
                    raise AssertionError('hidden receiver still accepted a sender')
            except ConnectionRefusedError:
                pass
            open_fds.append(len(list(Path(f'/proc/{process.pid}/fd').iterdir())))
        # A single loaded-host outlier is fine; waiting out the 1 s RTSP poll
        # on every foreground transition blocks the application's UI thread.
        assert min(stop_times) < 0.8, f'shutdown waited for the poll timeout: {stop_times}'
        assert open_fds[0] == open_fds[1], f'descriptors leaked across restart: {open_fds}'
        process.stdin.close()
        assert process.wait(timeout=5) == 0
        print('Phone active-sender shutdown (host):', ', '.join(f'{duration * 1000:.1f} ms' for duration in stop_times))
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        process.stdin.close()
        process.stdout.close()


def main():
    with tempfile.TemporaryDirectory(prefix='flowcast-loopback-') as temp:
        folder = Path(temp)
        executable = build(folder)
        exercise(executable, folder, 'Loopback TV', 30, 1)
        exercise(executable, folder, 'Renamed TV', 60, 0)
        exercise_phone(executable, folder)
    print('Vision 5 loopback passed: paired preflight, busy/idle stop, relaunch and 1080p/4K display offers.')
    print('Phone loopback passed: stopped active TCP senders and reconnected in the same process.')


if __name__ == '__main__':
    main()
