"""Drive the receiver with a classic AirPlay sender's control and reverse asset sockets."""
from contextlib import contextmanager
from http.client import parse_headers
import plistlib
import socket
import time

from test_receiver_loopback import JPEG, LOOPBACK, PNG, media_request, read_exact


def control(port, session_id, state):
    values = {'state': state}
    if state == 'playing':
        values['settings'] = {'theme': 'Classic', 'slideDuration': 1}
    status, body = media_request(port, 'PUT', '/slideshows/1', plistlib.dumps(values),
                                 **{'X-Apple-Session-ID': session_id, 'Content-Type': 'text/x-apple-plist+xml'})
    assert status == 200, (state, status)
    assert plistlib.loads(body) == {}


@contextmanager
def reverse_channel(port, session_id, purpose):
    with socket.create_connection((LOOPBACK, port), timeout=5) as peer, peer.makefile('rb') as stream:
        peer.sendall(('POST /reverse HTTP/1.1\r\nUpgrade: PTTH/1.0\r\nConnection: Upgrade\r\n'
                      f'X-Apple-Purpose: {purpose}\r\nContent-Length: 0\r\n'
                      f'X-Apple-Session-ID: {session_id}\r\n\r\n').encode('ascii'))
        assert stream.readline().split()[:2] == [b'HTTP/1.1', b'101']
        assert parse_headers(stream)['Upgrade'].lower() == 'ptth/1.0'
        yield peer, stream


def get_asset(stream, session_id):
    assert stream.readline() == b'GET /slideshows/1/assets/1 HTTP/1.1\r\n'
    headers = parse_headers(stream)
    assert headers['X-Apple-Session-ID'] == session_id
    assert headers['Accept'] == 'application/x-apple-binary-plist'
    assert int(headers.get('Content-Length', 0)) == 0


def send_asset(peer, identifier, data):
    body = plistlib.dumps({'data': data, 'info': {'id': identifier, 'key': '1'}}, fmt=plistlib.FMT_BINARY)
    peer.sendall(('HTTP/1.1 200 OK\r\nContent-Type: application/x-apple-binary-plist\r\n'
                  f'Content-Length: {len(body)}\r\n\r\n').encode('ascii') + body)


def expect_event(channel, session_id, state, asset_id):
    peer, stream = channel
    line = stream.readline()
    assert line == b'POST /event HTTP/1.1\r\n', (session_id, state, line)
    headers = parse_headers(stream)
    assert headers['X-Apple-Session-ID'] == session_id
    body = plistlib.loads(read_exact(stream, int(headers['Content-Length'])))
    assert body['category'] == 'slideshow' and body['state'] == state, body
    assert isinstance(body['sessionID'], int) and body['sessionID'] > 0
    assert body['lastAssetID'] == asset_id, body
    peer.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n')
    return body['sessionID']


def wait_photo(phone_command, width):
    until = time.monotonic() + 5
    while phone_command(b'p') != width:
        if time.monotonic() >= until:
            raise AssertionError(f'timed out waiting for a slide of width {width}')
        time.sleep(0.01)
    return time.monotonic()


def check_slideshows(port, phone_command):
    status, body = media_request(port, 'GET', '/slideshow-features')
    assert status == 200, status
    themes = plistlib.loads(body)['themes']
    assert [theme['key'] for theme in themes] == ['Classic'] and themes[0]['name']

    session_id = 'slides-stop'
    with (reverse_channel(port, session_id, 'event') as events,
          reverse_channel(port, session_id, 'slideshow') as (peer, stream)):
        control(port, session_id, 'playing')
        token = expect_event(events, session_id, 'loading', 0)
        get_asset(stream, session_id)
        first = time.monotonic()
        send_asset(peer, 11, PNG)
        wait_photo(phone_command, 1)
        assert expect_event(events, session_id, 'playing', 11) == token
        get_asset(stream, session_id)
        send_asset(peer, 12, JPEG)
        second = wait_photo(phone_command, 4)
        assert second - first >= 0.75, 'preloaded picture shortened the selected one-second slide'
        assert expect_event(events, session_id, 'playing', 12) == token
        get_asset(stream, session_id)
        control(port, session_id, 'stopped')
        wait_photo(phone_command, 0)
        assert expect_event(events, session_id, 'stopped', 12) == token
        # The requested third picture crossed the stop command on a separate connection.
        # Leave enough time for the receiver to read it and for the old deadline to pass.
        try:
            send_asset(peer, 13, PNG)
        except (BrokenPipeError, ConnectionResetError):
            pass  # The receiver can also retire the outstanding request by closing the channel.
        until = time.monotonic() + 1.15
        while time.monotonic() < until:
            assert phone_command(b'p') == 0, 'late slide revived a stopped presentation'
            time.sleep(0.025)

    session_id = 'slides-finite'
    with reverse_channel(port, session_id, 'slideshow') as (peer, stream):
        control(port, session_id, 'playing')
        get_asset(stream, session_id)
        first = time.monotonic()
        send_asset(peer, 21, JPEG)
        wait_photo(phone_command, 4)
        get_asset(stream, session_id)
        peer.sendall(b'HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n')
        finished = wait_photo(phone_command, 0)
        assert finished - first >= 0.75, 'end of assets shortened the final slide'
    print('Classic slideshow passed: timed PNG/JPEG, explicit stop, late reply, finite end.')
