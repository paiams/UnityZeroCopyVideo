"""Opt-in DirectShow H.264 test. One physical camera, anonymous pipe, no display or saved media."""
import argparse
import os
from pathlib import Path
import re
import subprocess as sp

cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('benchmark', type=Path)
cli.add_argument('--device', required=True, help='Exact DirectShow video device name')
cli.add_argument('--ffmpeg', default='ffmpeg')
cli.add_argument('--seconds', type=int, default=30)
cli.add_argument('--streams', type=int, choices=(1, 4), default=1, help='Decoder copies of this single camera')
args = cli.parse_args()
if not 5 <= args.seconds <= 3600 or not args.benchmark.is_file() or not args.device.strip():
    cli.error('Provide an existing benchmark, camera name and 5 to 3600 seconds')

# Some UVC drivers omit the keyframe flag even when the Annex-B data contains an IDR.
command = [args.ffmpeg, '-nostdin', '-hide_banner', '-loglevel', 'error', '-f', 'dshow',
           '-vcodec', 'h264', '-video_size', '1920x1080', '-framerate', '30',
           '-i', 'video=' + args.device, '-map', '0:v:0', '-an', '-c:v', 'copy', '-copyinkf',
           '-frames:v', str(30 * args.seconds), '-flush_packets', '1', '-f', 'h264', 'pipe:1']
# Even an empty FFREPORT enables an on-disk diagnostic log.
environment = os.environ.copy()
environment.pop('FFREPORT', None)
with sp.Popen(command, stdout=sp.PIPE, creationflags=sp.CREATE_NO_WINDOW, env=environment) as source:
    try:
        result = sp.run([str(args.benchmark.resolve()), '--h264', '-', '--streams', str(args.streams),
                         '--fps', '120', '--backend', 'auto'], stdin=source.stdout, stdout=sp.PIPE,
                        timeout=30 + args.seconds * 1.5, creationflags=sp.CREATE_NO_WINDOW)
        metrics = result.stdout.decode('ascii')
        print(metrics, end='')
        result.check_returncode()
        rows = re.findall(r'^stream=\d+ resolution=1920x1080 backend=\w+ zero_copy=1 packets=(\d+) ', metrics, re.M)
        if len(rows) != args.streams or any(int(n) != 30 * args.seconds for n in rows):
            raise RuntimeError('Unexpected resolution, packet count or zero-copy state')
        if source.wait(timeout=4):
            raise RuntimeError('Camera input stopped with an error')
    finally:
        if source.poll() is None:
            source.kill()
