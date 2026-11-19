#!/usr/bin/env python3
"""Exercise a running receiver over RTSP; restore its previous volume afterwards.

Run only with no active sender: this starts a new RAOP session and can
disconnect an existing Mac because the receiver enables nohold takeover.
It temporarily changes receiver gain and tests protocol values, not sound.
Do not import Receiver to adjust volume during an active playback test.

  verify_airplay_volume.py --allow-session-takeover 192.0.2.10 5000
  verify_airplay_volume.py --selftest          # offline, against a stub receiver
"""
import argparse
import math
import plistlib
import socket
import threading


class Receiver:
    def __init__(self, host, port, *, allow_session_takeover=False):
        if not allow_session_takeover:
            raise ValueError("Receiver requires allow_session_takeover=True; disconnect senders first")
        self.sock = socket.create_connection((host, port), timeout=5)
        self.file = self.sock.makefile("rb")
        self.sequence = 0

    def request(self, method, path="/", body=b"", content_type=None):
        self.sequence += 1
        headers = [f"{method} {path} RTSP/1.0", f"CSeq: {self.sequence}",
                   "User-Agent: HarmonyCast-volume-regression",
                   f"Content-Length: {len(body)}"]
        # raop_handler_info returns early for ANY request carrying Content-Type,
        # so GET /info must omit the header to get initialVolume.
        if content_type:
            headers.append(f"Content-Type: {content_type}")
        self.sock.sendall(("\r\n".join(headers) + "\r\n\r\n").encode() + body)
        status = self.file.readline().decode().strip()
        if len(status.split()) < 2 or status.split()[1] != "200":
            raise RuntimeError(f"{method}: {status}")
        reply_headers = {}
        while True:
            line = self.file.readline()
            if line == b"\r\n":
                break
            if not line:
                raise RuntimeError("receiver closed while reading headers")
            key, value = line.decode().split(":", 1)
            reply_headers[key.lower()] = value.strip()
        length = int(reply_headers.get("content-length", "0"))
        data = self.file.read(length)
        if len(data) != length:
            raise RuntimeError("receiver closed while reading body")
        return data

    def volume(self):
        body = self.request("GET_PARAMETER", body=b"volume\r\n",
                            content_type="text/parameters").decode()
        return float(body.split(":", 1)[1].strip())

    def set_volume(self, value):
        self.request("SET_PARAMETER", body=f"volume: {value}\r\n".encode(),
                     content_type="text/parameters")

    def check(self, expected):
        actual = self.volume()
        info = plistlib.loads(self.request("GET", "/info"))  # no Content-Type: full plist
        assert math.isclose(actual, expected, abs_tol=1e-5), (actual, expected)
        initial = info["initialVolume"]
        assert math.isclose(initial, expected, abs_tol=1e-5), (initial, expected)
        return actual

    def close(self):
        self.file.close()
        self.sock.close()


CASES = [(-24, -24), (-12, -12), (-144, -144), (0, 0),
         (3, 0), (-200, -144), (-6, -6),
         ("nan", -6), ("inf", -6), ("-inf", -6)]


def clamp(text):
    """Same rule as audio_renderer_set_volume_db: non-finite ignored, clamp to [-144, 0]."""
    try:
        db = float(text)
    except ValueError:
        return None
    if not math.isfinite(db):
        return None
    return min(0.0, max(-144.0, db))


def run_cases(receiver, cases=CASES):
    original = receiver.volume()
    try:
        for sent, expected in cases:
            receiver.set_volume(sent)
            actual = receiver.check(expected)
            print(f"PASS set={sent}, GET_PARAMETER={actual}, initialVolume={actual}")
    finally:
        # Restore even if a protocol assertion fails partway through the run.
        receiver.set_volume(original)
        receiver.check(original)
        print(f"RESTORED {original} dB")


class StubReceiver:
    """Offline stand-in for uxplay-lib/raop_handlers.h, so the client is testable alone."""

    def __init__(self):
        self.volume = -6.0
        self.info_without_type = 0
        self.info_with_type = 0
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self):
        conn, _ = self.listener.accept()
        stream = conn.makefile("rb")
        try:
            while True:
                line = stream.readline()
                if not line:
                    return
                method, path, _ = line.decode().split()
                headers = {}
                while True:
                    head = stream.readline()
                    if head == b"\r\n" or not head:
                        break
                    key, value = head.decode().split(":", 1)
                    headers[key.strip().lower()] = value.strip()
                body = stream.read(int(headers.get("content-length", "0")))
                payload, ctype = self._handle(method, path, headers, body)
                reply = [f"RTSP/1.0 200 OK", f"CSeq: {headers.get('cseq', '0')}"]
                if ctype:
                    reply.append(f"Content-Type: {ctype}")
                reply.append(f"Content-Length: {len(payload)}")
                conn.sendall(("\r\n".join(reply) + "\r\n\r\n").encode() + payload)
        finally:
            stream.close()
            conn.close()

    def _handle(self, method, path, headers, body):
        if method == "GET" and path == "/info":
            if "content-type" in headers:
                # raop_handlers.h:109 sends the TXT-only plist for any typed request.
                self.info_with_type += 1
                return plistlib.dumps({"txtAirPlay": "features=0x5A7FFFF7"}), "text/x-apple-plist+xml"
            self.info_without_type += 1
            return plistlib.dumps({"deviceID": "AA:BB:CC:DD:EE:FF",
                                   "initialVolume": self.volume}), "text/x-apple-plist+xml"
        if method == "GET_PARAMETER" and body.startswith(b"volume"):
            return f"volume: {self.volume:g}\r\n".encode(), "text/parameters"
        if method == "SET_PARAMETER" and body.startswith(b"volume:"):
            value = clamp(body.split(b":", 1)[1].strip().decode())
            if value is not None:
                self.volume = value
            return b"", None
        return b"", None

    def close(self):
        try:
            self.listener.close()
        except OSError:
            pass


def selftest():
    from unittest.mock import patch

    # Direct imports must also fail before any connection can evict a sender.
    with patch("socket.create_connection") as connect:
        try:
            Receiver("127.0.0.1", 9)
        except ValueError as err:
            assert "allow_session_takeover" in str(err), err
        else:
            raise AssertionError("unacknowledged Receiver construction succeeded")
        connect.assert_not_called()
    print("PASS direct-import guard: no connection opened")
    stub = StubReceiver()
    receiver = Receiver("127.0.0.1", stub.port, allow_session_takeover=True)
    try:
        run_cases(receiver)
        assert stub.info_with_type == 0, f"{stub.info_with_type} typed /info requests"
        assert stub.info_without_type == len(CASES) + 1, stub.info_without_type
        assert stub.volume == -6.0, stub.volume
        # A failed assertion must also restore the original receiver volume.
        try:
            run_cases(receiver, [(-12, -24)])
        except AssertionError:
            pass
        else:
            raise AssertionError("deliberately mismatched volume passed")
        assert stub.volume == -6.0, stub.volume
        # Guard the regression itself: a typed /info gets the TXT-only plist.
        typed = plistlib.loads(receiver.request("GET", "/info",
                                                content_type="text/parameters"))
        assert "initialVolume" not in typed, typed
        assert stub.info_with_type == 1, stub.info_with_type
    finally:
        receiver.close()
        time_thread = stub.thread
        stub.close()
        time_thread.join(timeout=2)
    print("SELFTEST OK")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", nargs="?")
    parser.add_argument("port", nargs="?", type=int)
    parser.add_argument("--selftest", action="store_true",
                        help="run against a local stub instead of a device")
    parser.add_argument("--allow-session-takeover", action="store_true",
                        help="acknowledge this test may disconnect an active sender; use only while idle")
    args = parser.parse_args()
    if args.selftest:
        selftest()
        return
    if not args.host or not args.port:
        parser.error("host and port are required unless --selftest")
    if not args.allow_session_takeover:
        parser.error("live test requires --allow-session-takeover; disconnect senders first")
    receiver = Receiver(args.host, args.port, allow_session_takeover=True)
    try:
        run_cases(receiver)
    finally:
        receiver.close()


if __name__ == "__main__":
    main()
