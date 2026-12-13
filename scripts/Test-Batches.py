"""Feed groups of synthetic H.264 access units to the D3D12 pipe benchmark. No capture device."""
import argparse
from pathlib import Path
import re
import subprocess as sp
import time


cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('benchmark', type=Path)
cli.add_argument('--ffmpeg', default='ffmpeg')
cli.add_argument('--batch', type=int, choices=(1, 2, 3), default=3)
cli.add_argument('--rate', type=int, choices=(30, 60), default=30)
cli.add_argument('--render', type=int, choices=(60, 120), default=120)
cli.add_argument('--seconds', type=int, default=15)
cli.add_argument('--streams', type=int, choices=(1, 4), default=1)
args = cli.parse_args()
if not 5 <= args.seconds <= 600 or not args.benchmark.is_file():
    cli.error('Provide a benchmark and 5 to 600 seconds')

# Tiny P frames let several pictures reach the decoder in a single pipe read.
clip = sp.check_output([args.ffmpeg, '-nostdin', '-v', 'error', '-f', 'lavfi', '-i',
    f'color=c=blue:size=1920x1080:rate={args.rate}', '-frames:v', '300', '-c:v', 'libx264',
    '-x264-params', 'aud=1:threads=1:repeat-headers=1', '-bf', '0', '-g', str(args.rate),
    '-preset', 'ultrafast', '-tune', 'zerolatency', '-f', 'h264', 'pipe:1'], creationflags=sp.CREATE_NO_WINDOW)
indices = [m.start() for m in re.finditer(rb'\x00\x00\x00?\x01\x09', clip)] + [len(clip)]
if len(indices) != 301 or indices[0] != 0:
    raise RuntimeError('Expected 300 access units with delimiters')
packets = [clip[a:b] for a, b in zip(indices, indices[1:])]
count = args.seconds * args.rate
with sp.Popen([str(args.benchmark.resolve()), '--h264', '-', '--fps', str(args.render),
               '--streams', str(args.streams)], stdin=sp.PIPE, stdout=sp.PIPE,
              creationflags=sp.CREATE_NO_WINDOW) as runner:
    try:
        time.sleep(1)  # Keep initial device setup out of the input pipe.
        start = time.perf_counter()
        for k in range(0, count, args.batch):
            group = b''.join(packets[(k+j) % len(packets)] for j in range(args.batch))
            # Sweep the input phase across a 60 Hz render tick.
            phase = (k // args.batch % 33) * .0005
            time.sleep(max(0, start + k / args.rate + phase - time.perf_counter()))
            runner.stdin.write(group)
            runner.stdin.flush()
        runner.stdin.close()
        if runner.wait(timeout=15):
            raise RuntimeError('Benchmark failed')
        metrics = runner.stdout.read().decode('ascii')
        print(metrics, end='')
        streams = re.findall(rf'^stream=\d+ resolution=1920x1080 backend=cuda zero_copy=1 packets={count} '
                             rf'packet_drops=0 decoded={count} ', metrics, re.M)
        if len(streams) != args.streams:
            raise RuntimeError('Unexpected packet count or output state')
        drops = sum(int(n) for n in re.findall(r'\bdropped=(\d+)', metrics))
        first = int(re.search(r'drops_first_sec=(\d+)', metrics)[1])
        print(f'fps={args.rate} render={args.render} batch={args.batch} dropped={drops} after_first_sec={drops-first}')
    finally:
        if runner.poll() is None:
            runner.kill()
