"""Run the phone's AirPlay core and the Vision 5 receiver on Linux loopback.

Requires a GNU-compatible linker, C/C++ compilers and host OpenSSL headers
and libcrypto. Run with python3 tools/test_receiver_loopback.py.
"""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from email.parser import BytesHeaderParser
from http.client import HTTPConnection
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
    sources += [CPP / name for name in ('cast_server.cpp', 'media_snapshot.cpp', 'direct_video.cpp', 'direct_media.cpp', 'slideshow.cpp', 'host_ohos.c', 'dnssd_ohos.c', 'airplay_events.cpp')]
    sources += [ROOT / 'compat/vision5/receiver.cpp', ROOT / 'tools/receiver_loopback_platform.c',
                ROOT / 'tools/receiver_loopback_main.cpp', ROOT / 'tools/test_direct_video.cpp']
    include = [CPP, ux, ux / 'playfair', ux / 'fairplay_v2', ux / 'llhttp', plist / 'include', plist / 'src']
    flags = ['-DSTANDALONE', '-DTARGET_POSIX', '-D_LINUX', '-DNOHOLD', '-DPLIST_230',
             '-D_GNU_SOURCE', '-D_FILE_OFFSET_BITS=64', '-DOPENSSL_API_COMPAT=0x10101000L',
             '-pthread', *['-I' + str(path) for path in include]]
    cc, cxx = os.environ.get('CC', 'cc'), os.environ.get('CXX', 'c++')

    def compile_source(source):
        obj = folder / (source.name + '.o')
        if source == ux / 'raop.c':
            # The music fixture includes raop.c to exercise the private RTSP handlers.
            source = ROOT / 'tools/test_music_transport.c'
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
                    '-Wl,--wrap=bind', '-Wl,--wrap=send', '-Wl,--wrap=connect', '-o', executable], check=True)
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
    features = info['features']
    for bit in (0, 1, 5, 7, 9):  # Direct movie, photo, Classic slideshow, mirroring, audio.
        assert features & (1 << bit), (bit, features)
    for bit in (2, 4):  # Protected movies and reverse-HLS playlists.
        assert not features & (1 << bit), (bit, features)
    display, = info['displays']
    assert (display['width'], display['height']) == (width, height), display
    assert (display['widthPixels'], display['heightPixels']) == (width, height), display
    assert display['maxFPS'] == fps and math.isclose(display['refreshRate'], 1 / fps), display
    return features


def check_server_info(port, expected_features):
    status, xml = media_request(port, 'GET', '/server-info')
    assert status == 200
    assert plistlib.loads(xml)['features'] == expected_features


# Complete 1x1 PNG, including the compressed pixel and IEND.
PNG = bytes.fromhex('89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de'
                    '0000000c49444154789c63f8cfc0000003010100c9fe92ef0000000049454e44ae426082')

JPEG = base64.b64decode(
    '/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAgGBgcGBQgHBwcJCQgKDBQNDAsLDBkSEw8UHRofHh0aHBwgJC4nICIsIxwc'
    'KDcpLDAxNDQ0Hyc5PTgyPC4zNDL/2wBDAQkJCQwLDBgNDRgyIRwhMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIyMjIy'
    'MjIyMjIyMjIyMjIyMjIyMjIyMjL/wAARCAADAAQDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAX/xAAUEAEA'
    'AAAAAAAAAAAAAAAAAAAA/8QAFAEBAAAAAAAAAAAAAAAAAAAABv/EABQRAQAAAAAAAAAAAAAAAAAAAAD/2gAMAwEAAhED'
    'EQA/AIABUHP/2Q==')


def media_request(port, method, route, body=b'', **headers):
    peer = HTTPConnection(LOOPBACK, port, timeout=3)
    try:
        peer.request(method, route, body, headers={'X-Apple-Session-ID': 'flowcast-test', **headers})
        reply = peer.getresponse()
        return reply.status, reply.read()
    finally:
        peer.close()


def check_direct_media(port, phone_command):
    # Each call opens a new TCP connection, as independent HTTP requests from a sender can.
    asset = {'X-Apple-AssetKey': 'first', 'Content-Type': 'image/png'}
    assert media_request(port, 'PUT', '/photo', PNG, **asset, **{'x-apple-assetaction':'cacheOnly'})[0] == 200
    assert phone_command(b'p') == 0
    assert media_request(port, 'PUT', '/photo', **asset, **{'X-Apple-AssetAction':'displayCached'})[0] == 200
    assert phone_command(b'p') == 1
    assert phone_command(b'i') == 0  # A displayed photo survives a standby settings change.
    assert media_request(port, 'POST', '/stop')[0] == 200
    assert phone_command(b'p') == 0
    assert media_request(port, 'PUT', '/photo', **asset, **{'X-Apple-AssetAction':'displayCached'})[0] == 412
    assert media_request(port, 'PUT', '/photo', PNG, **asset)[0] == 200
    assert phone_command(b'p') == 1
    assert media_request(port, 'POST', '/stop')[0] == 200
    assert media_request(port, 'PUT', '/photo', JPEG, **{'Content-Type': 'image/jpeg'})[0] == 200
    assert phone_command(b'p') == 4
    assert media_request(port, 'PUT', '/photo', JPEG[:-2])[0] == 415
    assert phone_command(b'p') == 4  # Incomplete replacement leaves the current photo displayed.
    assert media_request(port, 'POST', '/stop')[0] == 200
    address = 'http://127.0.0.1:53123/movie.mp4'
    body = plistlib.dumps({'Content-Location': address, 'Start-Position': 0.25}, fmt=plistlib.FMT_BINARY)
    assert media_request(port, 'POST', '/play', body, **{'Content-Type':'application/x-apple-binary-plist'})[0] == 200
    assert phone_command(b'v') == 1
    code, body = media_request(port, 'GET', '/playback-info')
    assert code == 200 and plistlib.loads(body)['position'] == 7.5
    assert media_request(port, 'POST', '/rate?value=0')[0] == 200
    assert media_request(port, 'POST', '/scrub?position=12')[0] == 200
    assert media_request(port, 'POST', '/stop')[0] == 200
    assert phone_command(b'v') == 0


def exercise(executable, folder, name, fps, mode):
    with receiver(executable, folder, name, 1920, 1080, fps, mode) as (bridge, port):
        assert bridge.stats() == (1, 0)
        if mode:
            assert media_request(port, 'PUT', '/photo', PNG)[0] == 470
            assert media_request(port, 'POST', '/reverse', Connection='Upgrade', Upgrade='PTTH/1.0')[0] == 470
        with socket.create_connection((LOOPBACK, port), timeout=5) as peer, peer.makefile('rb') as stream:
            features = check_info(peer, stream, 1, name, 1920, 1080, fps)
            stats = bridge.stats()
            assert stats == (0, 1 if mode == 0 else 0), stats
            assert bridge.stop_if_idle(1) == 0
            bridge.command(1, 3840, 2160)
            bridge.stats()  # Barrier: the receiver has consumed the display change.
            assert check_info(peer, stream, 2, name, 3840, 2160, 30) == features
            # This opens a second TCP connection, counted until the receiver consumes its EOF.
            check_server_info(port, features)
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


def exercise_phone(executable, folder, replay_mp4=False):
    process = subprocess.Popen([executable, '--phone', folder / 'phone.pem'],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def reply(code):
        process.stdin.write(code)
        process.stdin.flush()
        if not select.select([process.stdout], [], [], 5)[0]:
            raise AssertionError('phone receiver lifecycle operation timed out')
        return process.stdout.readline().strip()

    def command(code):
        return int(reply(code))

    try:
        stop_times = []
        open_fds = []
        for _ in range(2):
            port = command(b's')
            check_direct_media(port, command)
            if not stop_times:
                from test_slideshow_loopback import check_slideshows
                check_slideshows(port, command)
            from test_classic_reverse import check_reverse
            check_reverse(port, command, media_request, PNG)
            if replay_mp4:
                from test_direct_media_replay import replay_movie
                replay_movie(port, folder, lambda: reply(b'u').decode())
                replay_mp4 = False
            with socket.create_connection((LOOPBACK, port), timeout=5) as peer, peer.makefile('rb') as stream:
                features = check_info(peer, stream, 1, 'Loopback Phone', 1920, 1080, 60)
                check_server_info(port, features)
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--replay-mp4', action='store_true', help='decode a real sender-hosted MP4 with host FFmpeg')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='flowcast-loopback-') as temp:
        folder = Path(temp)
        executable = build(folder)
        subprocess.run([executable, '--direct-video'], check=True, timeout=10)
        subprocess.run([executable, '--music-transport'], check=True, timeout=10)
        exercise(executable, folder, 'Loopback TV', 30, 1)
        exercise(executable, folder, 'Renamed TV', 60, 0)
        from test_tv_media_bridge import exercise_tv_media
        exercise_tv_media(executable, folder)
        exercise_phone(executable, folder, args.replay_mp4)
    print('Vision 5 loopback passed: paired preflight, busy/idle stop, relaunch and 1080p/4K display offers.')
    print('Phone loopback passed: stopped active TCP senders and reconnected in the same process.')


if __name__ == '__main__':
    main()
