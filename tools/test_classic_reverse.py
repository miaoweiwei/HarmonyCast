"""Normal classic AirPlay event socket, alongside its ordinary HTTP control socket."""
import plistlib
import select
import socket
import time
from email.parser import BytesHeaderParser


def headers(stream):
    lines = []
    while True:
        line = stream.readline()
        if line == b'\r\n':
            return BytesHeaderParser().parsebytes(b''.join(lines))
        assert line, 'unexpected EOF while reading PTTH headers'
        lines.append(line)


def check_reverse(port, command, media_request, png):
    session = 'classic-presentation'
    identity = {'X-Apple-Session-ID': session}
    other = {'X-Apple-Session-ID': 'other-presentation'}
    with socket.create_connection(('127.0.0.1', port), timeout=4) as peer, peer.makefile('rb') as stream:
        peer.sendall(('POST /reverse HTTP/1.1\r\nConnection: Upgrade\r\nUpgrade: PTTH/1.0\r\n'
                      f'X-Apple-Session-ID: {session}\r\nContent-Length: 0\r\n\r\n').encode())
        line = stream.readline()
        assert line.startswith(b'HTTP/1.1 101 '), line
        upgrade = headers(stream)
        assert upgrade['Upgrade'] == 'PTTH/1.0' and upgrade['Connection'] == 'Upgrade'
        assert 'Content-Length' not in upgrade
        assert media_request(port, 'POST', '/reverse', Connection='Upgrade', Upgrade='PTTH/1.0',
                             **identity)[0] == 409

        def event(category, state):
            assert stream.readline() == b'POST /event HTTP/1.1\r\n'
            info = headers(stream)
            assert info['X-Apple-Session-ID'] == session
            item = plistlib.loads(stream.read(int(info['Content-Length'])))
            assert (item['category'], item['state']) == (category, state), item
            assert isinstance(item['sessionID'], int) and item['sessionID'] > 0
            peer.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n')
            return item['sessionID']

        assert media_request(port, 'PUT', '/photo', png, **identity)[0] == 200
        assert media_request(port, 'POST', '/stop', **identity)[0] == 200
        event('photo', 'stopped')
        body = plistlib.dumps({'Content-Location': 'http://127.0.0.1:53123/movie.mp4'}, fmt=plistlib.FMT_BINARY)
        assert media_request(port, 'POST', '/play', body, **identity)[0] == 200
        video = event('video', 'loading')
        assert command(b'v') == 1
        assert event('video', 'playing') == video
        # Each control request used a short-lived HTTP connection. The sender
        # still has its event channel and its movie must continue uninterrupted.
        status, _ = media_request(port, 'POST', '/play', body, **other)
        assert status == 409, f'competing play returned {status} while the first movie was playing'
        assert media_request(port, 'POST', '/rate?value=0', **identity)[0] == 200
        assert command(b'v') == 1
        assert event('video', 'paused') == video
        assert media_request(port, 'POST', '/stop', **identity)[0] == 200
        assert event('video', 'stopped') == video

        # Two nearby presentations can use the same network interface independently.
        assert media_request(port, 'POST', '/play', body, **other)[0] == 200
        assert command(b'v') == 1
        assert media_request(port, 'POST', '/stop', **other)[0] == 200
        assert not select.select([peer], [], [], 0.2)[0], 'event from a different presentation'
        assert media_request(port, 'PUT', '/photo', png, **identity)[0] == 200
    # Closing just the event socket leaves the named photo session displayed.
    assert command(b'p') == 1
    # Once the receiver observes that disconnect, a different presentation can
    # take over the last displayed photo without waiting for the old sender.
    deadline = time.monotonic() + 3
    while True:
        status, _ = media_request(port, 'POST', '/play', body, **other)
        if status == 200:
            break
        assert status == 409 and time.monotonic() < deadline, status
        time.sleep(0.02)
    assert command(b'v') == 1
    assert media_request(port, 'POST', '/stop', **other)[0] == 200
    print('Classic PTTH passed: acknowledged media state, separate presenters and event socket disconnect.')
