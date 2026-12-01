"""Exercise the TV app's media wire format over a live receiver socket."""
import plistlib
import struct
import zlib

from test_receiver_loopback import PNG, media_request, read_exact, receiver


def media_state(bridge):
    bridge.command(7)
    stream = bridge.stream

    def unpack(fmt):
        return struct.unpack(fmt, read_exact(stream, struct.calcsize(fmt)))

    chunks = {}
    while True:
        kind, audio, reserved, revision = unpack('!iiiQ')
        if kind in (-9, -10):
            total, offset, identifier = audio, reserved, revision
            data = chunks.setdefault(identifier, bytearray())
            assert len(data) == offset and 32768 < total <= 8 * 1024 * 1024
            data.extend(read_exact(stream, min(32768, total - offset)))
        elif kind != 0:
            break
    assert kind == -8 and reserved == 0 and revision
    artwork = []
    for _ in range(2):
        identifier, length = unpack('!Qi')
        assert -1 <= length <= 8 * 1024 * 1024
        if length == -1:
            blob = bytes(chunks.pop(identifier))
        else:
            blob = read_exact(stream, length)
        artwork.append((identifier, len(blob), blob))
    assert not chunks
    texts = []
    for limit in (1024, 1024, 1024, 4096):
        length, = unpack('!I')
        assert length <= limit
        texts.append(read_exact(stream, length).decode())
    position, duration, video, seek_revision, start, seek, rate = unpack('!qqQQddd')
    return artwork, texts[3], video, seek_revision, start, seek, rate


def exercise_tv_media(executable, folder):
    with receiver(executable, folder, 'TV Media', 1920, 1080, 30, 0) as (bridge, port):
        assert media_request(port, 'PUT', '/photo', PNG, **{'Content-Type': 'image/png'})[0] == 200
        art, url, video, *_ = media_state(bridge)
        assert art[0][0] > 0 and art[0][1:] == (len(PNG), PNG)
        assert art[1] == (0, 0, b'') and not url and not video
        bridge.command(7)
        bridge.stats()  # A second photo packet would precede the stats reply and fail here.
        # A valid PNG with a large ancillary text chunk needs three separate wire records.
        text = b'Comment\x00' + b'a' * 70000
        chunk = struct.pack('!I', len(text)) + b'tEXt' + text + struct.pack('!I', zlib.crc32(b'tEXt' + text))
        large = PNG[:-12] + chunk + PNG[-12:]
        assert media_request(port, 'PUT', '/photo', large, **{'Content-Type': 'image/png'})[0] == 200
        assert media_state(bridge)[0][0][2] == large
        assert media_request(port, 'POST', '/stop')[0] == 200
        assert media_state(bridge)[0] == [(0, 0, b''), (0, 0, b'')]

        location = 'http://127.0.0.1:53123/room.mp4'
        body = plistlib.dumps({'Content-Location': location, 'Start-Position': 0.25}, fmt=plistlib.FMT_BINARY)
        assert media_request(port, 'POST', '/play', body, **{'Content-Type': 'application/x-apple-binary-plist'})[0] == 200
        art, url, video, _, start, _, rate = media_state(bridge)
        assert url == location and video and start == 0.25 and rate == 1
        bridge.sock.sendall(struct.pack('!iQdddI', 8, video, 12.75, 60, 1, 1))
        bridge.stats()  # Wait for the native receiver to consume the playback sample.
        code, xml = media_request(port, 'GET', '/playback-info')
        playback = plistlib.loads(xml)
        assert code == 200 and playback['position'] == 12.75 and playback['duration'] == 60
        assert media_request(port, 'POST', '/scrub?position=20')[0] == 200
        assert media_request(port, 'POST', '/rate?value=0')[0] == 200
        _, _, token, seek_revision, _, seek, rate = media_state(bridge)
        assert token == video and seek_revision and seek == 20 and rate == 0
        bridge.sock.sendall(struct.pack('!iQ', 9, video))
        assert media_state(bridge)[2] == 0
    print('Vision 5 media bridge passed: PNG delivery, unchanged poll, start, report, seek, pause and completion.')
