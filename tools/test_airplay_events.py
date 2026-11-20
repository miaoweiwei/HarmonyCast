"""Independent TCP/plist tests. No device or active AirPlay control socket is contacted."""
import json
import pathlib
import plistlib
import socket
import subprocess
import tempfile
import time

root = pathlib.Path(__file__).resolve().parents[1]
cpp = root / 'entry/src/main/cpp'
plist = cpp / 'libplist'
fields = ['ready', 'busy', 'status', 'request_width', 'request_height', 'ack_width', 'ack_height', 'request_id', 'completed_id', 'session', 'close_count', 'close_session', 'close_reason', 'close_errno', 'close_bytes', 'close_kind']
original = dict(uuid='e0ff8a27-6738-3d56-8a16-cc53aacee925', width=1920, height=1080, widthPixels=1920, heightPixels=1080, widthPhysical=0, heightPhysical=0, features=14, maxFPS=60, refreshRate=1/60, rotation=False)

class Receiver:
    def __init__(self, executable, descriptor, setup_first=False, fps=60):
        self.original = plistlib.loads(descriptor.read_bytes())['displays'][0]
        self.fps = fps
        self.process = subprocess.Popen([str(executable), str(descriptor), 'setup-first' if setup_first else 'info-first', str(fps)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        line = self.process.stdout.readline()
        assert line.startswith('PORT '), line
        self.peer = socket.create_connection(('127.0.0.1', int(line.split()[1])), timeout=3)
        self.peer.settimeout(3)
        # A second connection cannot replace the admitted sender's event stream.
        with socket.create_connection(('127.0.0.1', int(line.split()[1])), timeout=3) as other:
            other.settimeout(2)
            assert other.recv(1) == b''
        if setup_first:
            assert self.command('UPDATE 1280 720') == 'QUEUE -2'
            assert self.command('INFO') == 'INFO OK'
        self.wait(lambda s: s['ready'])

    def command(self, line):
        self.process.stdin.write(line + '\n'); self.process.stdin.flush()
        reply = self.process.stdout.readline().strip()
        assert reply, self.process.poll()
        return reply

    def state(self):
        line = self.command('STATE').split()
        assert line[0] == 'STATE'
        return dict(zip(fields, map(int, line[1:])))

    def wait(self, predicate, seconds=5):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            state = self.state()
            if predicate(state): return state
            time.sleep(0.02)
        raise AssertionError(state)

    def request(self, width, height, expected_fps=60):
        assert self.command(f'UPDATE {width} {height}') == 'QUEUE 0'
        data = b''
        while b'\r\n\r\n' not in data:
            part = self.peer.recv(4096); assert part
            data += part
        header, body = data.split(b'\r\n\r\n', 1)
        lines = header.split(b'\r\n')
        assert lines[0] == b'POST /command RTSP/1.0'
        headers = {key.lower(): value.strip() for key, value in (line.split(b':', 1) for line in lines[1:])}
        assert headers[b'content-type'] == b'application/x-apple-binary-plist'
        length = int(headers[b'content-length'])
        while len(body) < length:
            part = self.peer.recv(length-len(body)); assert part
            body += part
        expected = dict(self.original, width=width, height=height, widthPixels=width, heightPixels=height, maxFPS=expected_fps, refreshRate=1/expected_fps)
        assert plistlib.loads(body) == dict(type='updateDisplayInfo', displays=[expected])
        return int(headers[b'cseq'])

    def reply(self, sequence, body=b'', status=200):
        packet = b'RTSP/1.0 ' + str(status).encode() + b' OK\r\nCSeq: ' + str(sequence).encode() + b'\r\nContent-Length: ' + str(len(body)).encode() + b'\r\n\r\n' + body
        self.peer.sendall(packet[:12]); time.sleep(0.02); self.peer.sendall(packet[12:])

    def close(self):
        self.peer.close()
        if self.process.poll() is None:
            self.process.communicate(input='QUIT\n', timeout=5)
        assert self.process.returncode == 0

with tempfile.TemporaryDirectory(prefix='hc-events-test-') as directory:
    temporary = pathlib.Path(directory)
    objects = []
    for name in ['plist', 'bplist', 'xplist', 'jplist', 'base64', 'bytearray', 'hashtable', 'ptrarray', 'time64', 'jsmn', 'common', 'node', 'node_list']:
        obj = temporary / (name + '.o')
        subprocess.run(['clang', '-std=gnu11', '-D_DARWIN_C_SOURCE', '-DHAVE_CONFIG_H', '-I'+str(plist/'src'), '-I'+str(plist/'include'), '-c', str(plist/'src'/(name+'.c')), '-o', str(obj)], check=True, timeout=30)
        objects.append(str(obj))
    executable = temporary / 'events'
    subprocess.run(['clang++', '-std=c++17', '-pthread', '-I'+str(cpp), '-I'+str(plist/'include'), str(cpp/'airplay_events.cpp'), str(root/'tools/test_airplay_events.cpp')] + objects + ['-o', str(executable)], check=True, timeout=30)
    descriptor = temporary / 'display.bplist'
    descriptor.write_bytes(plistlib.dumps(dict(type='updateDisplayInfo', displays=[original]), fmt=plistlib.FMT_BINARY))
    for setup_first in (False, True):
        receiver = Receiver(executable, descriptor, setup_first)
        try:
            start = receiver.state(); session = start['session']
            assert receiver.command('UPDATE 0 720') == 'QUEUE -1'
            assert receiver.command('UPDATE 65536 720') == 'QUEUE -1'
            receiver.peer.settimeout(0.2)
            try: raise AssertionError(('unexpected automatic message', receiver.peer.recv(1)))
            except socket.timeout: pass
            receiver.peer.settimeout(3)
            first = receiver.request(1280, 720)
            assert receiver.command('UPDATE 1920 1080') == 'QUEUE -3'
            receiver.reply(first, plistlib.dumps(dict(status=0), fmt=plistlib.FMT_BINARY))
            state = receiver.wait(lambda s: s['completed_id'] == first)
            assert state['status'] == 200 and not state['busy'] and state['ack_width'] == 1280 and state['session'] == session
            second = receiver.request(1920, 1080); assert second > first
            receiver.reply(second)
            state = receiver.wait(lambda s: s['completed_id'] == second)
            assert state['status'] == 200 and state['ack_width'] == 1920 and state['session'] == session
            if setup_first:
                third = receiver.request(1280, 720)
                receiver.reply(third + 1)
                state = receiver.wait(lambda s: s['completed_id'] == third)
                assert state['close_reason'] == 7
                assert state['status'] == -4 and not state['ready'] and not state['busy'] and state['ack_width'] == 1920
                assert receiver.command('UPDATE 1280 720') == 'QUEUE -2'
            else:
                receiver.request(1280, 720)
                assert receiver.command('END') == 'END OK'
                state = receiver.state()
                assert state['session'] == state['ready'] == state['busy'] == state['ack_width'] == 0
                assert receiver.command('UPDATE 1280 720') == 'QUEUE -2'
                receiver.peer.close()
                port = int(receiver.command('REOPEN').split()[1])
                receiver.peer = socket.create_connection(('127.0.0.1', port), timeout=3)
                receiver.peer.settimeout(3)
                state = receiver.wait(lambda s: s['ready'])
                assert state['session'] != session and state['ack_width'] == 0
                fresh = receiver.request(1920, 1080)
                assert fresh > second
                receiver.reply(fresh)
                state = receiver.wait(lambda s: s['completed_id'] == fresh)
                assert state['status'] == 200 and state['ack_width'] == 1920
                print('PASS natural reconnect with reused owner address', flush=True)
            print('PASS handshake order', 'SETUP-first' if setup_first else 'info-first', flush=True)
        finally: receiver.close()
    receiver = Receiver(executable, descriptor)
    try:
        first = receiver.request(1920, 1080)
        receiver.reply(first)
        receiver.wait(lambda s: s['completed_id'] == first)
        rejected = receiver.request(1280, 720)
        receiver.reply(rejected, status=500)
        state = receiver.wait(lambda s: s['completed_id'] == rejected)
        assert state['status'] == 500 and state['ready'] and not state['busy'] and state['ack_width'] == 1920
        retry = receiver.request(1280, 720)
        receiver.reply(retry, plistlib.dumps(dict(status=-50), fmt=plistlib.FMT_BINARY))
        state = receiver.wait(lambda s: s['completed_id'] == retry)
        assert state['status'] == -6 and not state['busy'] and state['ack_width'] == 1920
        print('PASS HTTP rejection and error plist preserve last acknowledged dimensions', flush=True)
    finally: receiver.close()
    receiver = Receiver(executable, descriptor)
    try:
        sequence = receiver.request(1280, 720)
        state = receiver.wait(lambda s: s['completed_id'] == sequence)
        assert state['close_reason'] == 6
        assert state['status'] == -1 and not state['ready'] and not state['busy'] and state['ack_width'] == 0
        print('PASS reply timeout without automatic retry', flush=True)
    finally: receiver.close()
    for packet, reason, kind in [(b'OPTIONS * RTSP/1.0\r\nCSeq: 700\r\nContent-Length: 0\r\n\r\n', 2, 3), (b'RTSP/1.0 200 OK\r\n', 2, 1), (bytes([0, 255, 1, 2]), 2, 4), (b'', 1, 0)]:
        receiver = Receiver(executable, descriptor)
        try:
            owner = receiver.state()['session']
            if packet:
                receiver.peer.sendall(packet)
            else:
                receiver.peer.shutdown(socket.SHUT_WR)
            state = receiver.wait(lambda s: s['close_count'] > 0)
            assert state['close_reason'] == reason and state['close_kind'] == kind, state
            assert state['close_session'] == owner and state['ready'] == 0
            assert 0 <= state['close_bytes'] <= 16
            port = int(receiver.command('REOPEN').split()[1])
            receiver.peer.close()
            receiver.peer = socket.create_connection(('127.0.0.1', port), timeout=3)
            fresh = receiver.wait(lambda s: s['ready'])
            assert fresh['close_reason'] == reason and fresh['close_session'] == owner
        finally:
            receiver.close()
    print('PASS bounded idle-input class, EOF, invalid-reply and timeout reasons survive owner replacement', flush=True)
    # Begin with an already capped 4K30 descriptor. The uncapped configuration
    # must still restore the lower-resolution 60 fps capability, in either order.
    high_descriptor = temporary / '4k30.bplist'
    high = dict(original, width=3840, height=2160, widthPixels=3840, heightPixels=2160, maxFPS=30, refreshRate=1/30)
    high_descriptor.write_bytes(plistlib.dumps(dict(type='updateDisplayInfo', displays=[high]), fmt=plistlib.FMT_BINARY))
    for setup_first in (False, True):
        receiver = Receiver(executable, high_descriptor, setup_first)
        try:
            session = receiver.state()['session']
            for width, height, fps in [(1920,1080,60), (3840,2160,30), (1080,1920,60), (2560,1440,30), (3840,2160,30), (1920,1080,60)]:
                seq = receiver.request(width, height, fps)
                receiver.reply(seq)
                state = receiver.wait(lambda s: s['completed_id'] == seq)
                assert state['session'] == session and state['ack_width'] == width and state['status'] == 200
        finally: receiver.close()
    receiver = Receiver(executable, high_descriptor, fps=24)
    try:
        for width, height in [(3840,2160), (1920,1080)]:
            seq = receiver.request(width, height, 24)
            receiver.reply(seq)
            receiver.wait(lambda s: s['completed_id'] == seq)
    finally: receiver.close()
    print('PASS 4K30/1080p60 round trips, portrait pixel budget and lower configured limits, with preserved descriptor/owner', flush=True)
print('PASS native event framing, descriptor preservation, busy guard, acknowledgements, stale response rejection, owner cleanup and timeout')
