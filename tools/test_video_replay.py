#!/usr/bin/env python3
"""Replay real AVC and HEVC pictures through the phone decoder adapter (host FFmpeg with libx264/libx265)."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile

from prepare_deps import ROOT, host_dead_code_flags, native_sdk


WIDTH, HEIGHT = 1280, 720
FPS = 30
FRAME_COUNT = 30
KEY_INTERVAL = 15


def encode(folder, codec, encoder, params):
    source = folder / ('source.' + codec)
    subprocess.run(['ffmpeg', '-v', 'error', '-f', 'lavfi', '-i', f'testsrc2=size={WIDTH}x{HEIGHT}:rate={FPS}',
                    '-frames:v', str(FRAME_COUNT), '-c:v', 'lib' + encoder, '-pix_fmt', 'yuv420p',
                    '-threads', '1', '-preset', 'veryfast', '-' + encoder + '-params',
                    params + f'aud=1:repeat-headers=1:keyint={KEY_INTERVAL}:min-keyint={KEY_INTERVAL}:scenecut=0:bframes=0',
                    '-f', codec, source], check=True)
    probe = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-show_entries',
                                                'stream=width,height:packet=size,flags,duration_time',
                                                '-of', 'json', source]))
    stream, = probe['streams']
    if (stream['width'], stream['height']) != (WIDTH, HEIGHT):
        raise RuntimeError(f'{codec}: unexpected video format {stream}')
    packets = probe['packets']
    if any(abs(float(packet['duration_time']) - 1 / FPS) > 0.000001 for packet in packets):
        raise RuntimeError(f'{codec}: unexpected frame duration for {FPS} fps')
    keys = [i for i, packet in enumerate(packets) if 'K' in packet['flags']]
    if len(packets) != FRAME_COUNT or keys != list(range(0, FRAME_COUNT, KEY_INTERVAL)):
        raise RuntimeError(f'{codec}: got {len(packets)} access units with keyframes at {keys}')
    largest = max(int(packet['size']) for packet in packets)
    with (folder / (codec + '.packets')).open('w') as manifest:
        print(WIDTH, HEIGHT, FPS, largest, file=manifest)
        for packet in packets:
            print(packet['size'], int('K' in packet['flags']), file=manifest)
    return largest


def frame_hashes(stream):
    hashes = subprocess.check_output(['ffmpeg', '-v', 'error', '-threads', '1', '-i', stream,
                                      '-f', 'framemd5', '-'], text=True)
    return [line for line in hashes.splitlines() if not line.startswith('#')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-root')
    args = parser.parse_args()
    sdk = native_sdk(args.sdk_root)
    with tempfile.TemporaryDirectory(prefix='flowcast-video-replay-') as tmp:
        folder = Path(tmp)
        test = folder / 'replay'
        subprocess.run(['clang++', '-std=c++17', '-pthread', *host_dead_code_flags(), '-idirafter',
                        sdk / 'sysroot/usr/include', ROOT / 'tools/test_video_lifecycle.cpp', '-o', test], check=True)
        max_packet = {
            'hevc': encode(folder, 'hevc', 'x265', 'pools=none:frame-threads=1:log-level=error:'),
            'h264': encode(folder, 'h264', 'x264', ''),
        }
        subprocess.run([test, '--replay'], cwd=folder, check=True)
        for codec, largest in max_packet.items():
            source = frame_hashes(folder / ('source.' + codec))
            forwarded = frame_hashes(folder / ('forwarded.' + codec))
            if len(source) != FRAME_COUNT or source != forwarded:
                raise RuntimeError(f'{codec}: receiver output differs from original pictures')
            print(f'PASS {codec}: {WIDTH}x{HEIGHT} at {FPS} fps, {FRAME_COUNT} decoded frame hashes match, '
                  f'{len(range(0, FRAME_COUNT, KEY_INTERVAL))} keyframes, largest access unit {largest} bytes')


if __name__ == '__main__':
    main()
