"""Validate the direct video handoff using a real progressive MP4 and host FFmpeg."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import subprocess
from threading import Thread

from test_receiver_loopback import LOOPBACK, media_request
from test_video_replay import frame_hashes


def replay_movie(port, folder, received_url):
    movie = folder / 'movie.mp4'
    subprocess.run(['ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', 'testsrc2=size=320x180:rate=15',
                    '-frames:v', '15', '-threads', '1', '-c:v', 'libx264', '-movflags', '+faststart',
                    movie], check=True, timeout=20)
    content = movie.read_bytes()

    class Movie(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != '/movie.mp4':
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Type', 'video/mp4')
            self.send_header('Content-Length', str(len(content)))
            self.end_headers()
            self.wfile.write(content)

        def log_message(self, *_args):
            pass

    with ThreadingHTTPServer((LOOPBACK, 0), Movie) as server:
        worker = Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            address = f'http://{LOOPBACK}:{server.server_port}/movie.mp4'
            body = f'Content-Location: {address}\r\n'.encode()
            assert media_request(port, 'POST', '/play', body, **{'Content-Type': 'text/parameters'})[0] == 200
            source = received_url()
            assert source == address
            expected = frame_hashes(movie)
            assert len(expected) == 15 and frame_hashes(source) == expected
            assert media_request(port, 'POST', '/stop')[0] == 200
        finally:
            server.shutdown()
            worker.join()
    print('Direct MP4: 15/15 decoded frames from the receiver-selected HTTP URL match the source (host FFmpeg).')
