"""Overload raw input or reconnect a synthetic sender on loopback with a different resolution."""
import argparse
import ctypes as c
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time


class Stats(c.Structure):
    _fields_ = [(n, c.c_uint64) for n in ('received', 'decoded', 'rendered', 'dropped', 'rejected')] + [
        (n, c.c_int32) for n in ('width', 'height', 'backend', 'zero_copy', 'color', 'range', 'queued')]


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def raw_recovery(lib, args):
    lib.uzcv_push_packet.argtypes = [c.c_int32, c.c_char_p, c.c_size_t, c.c_int64, c.c_uint32]
    for codec, encoder, fmt in [(1, 'libx264', 'h264'), (2, 'libx265', 'hevc')]:
        def clip(size, count):
            options = ['-x264-params', 'aud=1:threads=1:repeat-headers=1'] if codec == 1 else [
                '-x265-params', 'aud=1:log-level=error:pools=none:frame-threads=1:repeat-headers=1']
            data = subprocess.check_output([args.ffmpeg, '-nostdin', '-v', 'error', '-f', 'lavfi', '-i',
                'testsrc2=size=' + size + ':rate=60', '-frames:v', str(count), '-c:v', encoder,
                '-preset', 'ultrafast', '-g', '300', '-bf', '0', *options, '-f', fmt, 'pipe:1'])
            packets = []
            for nal in re.split(b'\x00\x00\x00?\x01', data):
                if not nal:
                    continue
                kind = (nal[0] & 31) if codec == 1 else (nal[0] >> 1) & 63
                if kind == (9 if codec == 1 else 35):
                    packets.append([])
                packets[-1].append((kind, b'\x00\x00\x00\x01' + nal))
            check(len(packets) == count, 'Unexpected access-unit count')
            return packets

        old = clip('1920x1080', 110)
        new = clip('320x256', 12)
        sets = {7, 8} if codec == 1 else {32, 33, 34}
        standalone = [nal for kind, nal in new[0] if kind in sets]
        check(len(standalone) == len(sets), 'Missing parameter sets')
        new[0] = [(kind, nal) for kind, nal in new[0] if kind not in sets]
        for cycle in range(args.cycles):
            handle = lib.uzcv_create_stream(c.byref((c.c_int32 * 6)(24, codec, 6, 1, 0, 3)))
            check(handle > 0, 'Raw stream creation failed')
            def push(packet):
                check(lib.uzcv_push_packet(handle, packet, len(packet), -(1 << 63), 0) == 0, 'Packet rejected')

            def wait_width(width):
                data = Stats()
                start = time.monotonic()
                while time.monotonic() - start < 4:
                    check(lib.uzcv_get_stats(handle, c.byref(data)) == 0, 'Lost raw stream')
                    if data.width == width and data.queued:
                        return data
                    time.sleep(.002)
                raise RuntimeError(f'No {width} picture, last width {data.width}, dropped {data.rejected}')

            try:
                # Join mid-GOP with SDP-style headers attached to a dependent picture.
                # The bare recovery frame must still work after skipping that picture.
                push(b''.join(standalone) + b''.join(nal for _, nal in new[5]))
                for au in new[:5]:
                    push(b''.join(nal for _, nal in au))
                joined = wait_width(320)
                check(joined.rejected == 1 and joined.height == 256, 'Did not skip only the initial dependent picture')
                print(f'{fmt} join={cycle} width={joined.width} skipped={joined.rejected}', flush=True)
                for i, au in enumerate(old):
                    push(b''.join(nal for kind, nal in au))
                    if i == 3:
                        wait_width(1920)
                start = time.monotonic()
                for packet in standalone:
                    push(packet)
                for au in new:
                    push(b''.join(nal for kind, nal in au))
                st = wait_width(320)
                elapsed = (time.monotonic() - start) * 1000
                print(f'{fmt} cycle={cycle} width={st.width} skipped={st.rejected} recovery_ms={elapsed:.1f}', flush=True)
                check(st.rejected > joined.rejected and st.height == 256, 'No backlog or wrong dimensions')
            finally:
                lib.uzcv_destroy_stream(handle)
    print('PASS')


def run_player(args, url, send):
    plugins = args.player.parent / 'Probe_Data/Plugins/x86_64'
    check((plugins / 'UnityZeroCopyVideo.dll').read_bytes() == Path(args.dll).read_bytes(), 'Wrong Player plugin')
    with tempfile.TemporaryDirectory(dir=args.player.resolve().parent.parent) as work:
        log = Path(work) / 'url.log'
        hidden = subprocess.STARTUPINFO()
        hidden.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        hidden.wShowWindow = subprocess.SW_HIDE
        player = subprocess.Popen([str(args.player.resolve()), '-force-d3d12', '-screen-fullscreen', '0',
            '-screen-width', '640', '-screen-height', '360', '-logFile', str(log), '-uzcv-url', url,
            str(args.cycles)], cwd=args.player.resolve().parent, startupinfo=hidden, creationflags=subprocess.CREATE_NO_WINDOW)

        def wait_line(token, timeout, sender=None):
            start = time.monotonic()
            while time.monotonic() - start < timeout:
                lines = log.read_text(encoding='utf8', errors='replace').splitlines() if log.exists() else []
                for line in lines:
                    if line.startswith(token):
                        print(f'{line} wait_ms={(time.monotonic() - start) * 1000:.0f}', flush=True)
                        return
                if sender and sender.poll() is not None:
                    raise RuntimeError(f'Sender stopped before {token}, exit {sender.returncode}')
                if player.poll() is not None:
                    break
                time.sleep(.05)
            raise RuntimeError(f'Expected {token}. Last Player messages: {lines[-12:]}')

        try:
            wait_line('URL_READY', 60)
            for cycle in range(args.cycles + 1):
                sender = send(320 if cycle % 2 else 256)
                try:
                    wait_line(f'URL_PIXELS {cycle} ', 18, sender)
                finally:
                    sender.terminate()
                    sender.wait(timeout=5)
                if cycle < args.cycles:
                    stopped = time.monotonic()
                    wait_line(f'URL_RESET {cycle} ', 8)
                    time.sleep(max(0, args.gap - (time.monotonic() - stopped)))
            wait_line('URL_COMPLETE', 5)
            check(player.wait(timeout=15) == 0, 'Unity exited with an error')
        finally:
            if player.poll() is None:
                player.terminate()
                player.wait(timeout=5)
    print('PASS')


def run(args, port):
    lib = c.WinDLL(str(Path(args.dll).resolve()))
    lib.uzcv_open_url.argtypes = [c.c_int32, c.c_char_p]
    lib.uzcv_close_url.restype = lib.uzcv_destroy_stream.restype = None
    check(lib.uzcv_get_abi_version() == 1 and c.sizeof(Stats) == 72, 'Wrong C ABI')
    if args.protocol == 'raw':
        return raw_recovery(lib, args)
    if args.protocol in ('udp', 'rtp'):
        url = f'{args.protocol}://127.0.0.1:{port}?localaddr=127.0.0.1'
        output = ['-f', 'mpegts'] if args.protocol == 'udp' else ['-f', 'rtp_mpegts', '-payload_type', '33']
        output += ['-flush_packets', '1', url + '&pkt_size=1316']
    else:
        url = f'{args.protocol}://127.0.0.1:{port}/test'
        output = ['-f', 'rtsp', '-rtsp_transport', 'tcp', url] if args.protocol == 'rtsp' else ['-f', 'flv', url]

    def send(width):
        color = 'red' if width == 256 else 'blue'
        source = ['-re', '-f', 'lavfi', '-i', f'testsrc2=size={width}x256:rate=30']
        if args.slow_video and width == 256:
            source[:1] = ['-readrate', '0.5', '-readrate_initial_burst', '0', '-readrate_catchup', '0.5']
        if args.audio_tail:
            source = ['-t', '7', *source, '-re', '-f', 'lavfi', '-t', '20', '-i',
                      'sine=frequency=440:sample_rate=48000', '-c:a', 'aac', '-max_interleave_delta', '100000']
        return subprocess.Popen([args.ffmpeg, '-nostdin', '-loglevel', 'error', *source, '-vf',
            f'drawbox=iw/4:ih/4:iw/2:ih/2:{color}:t=fill', '-c:v', 'libx264', '-preset', 'ultrafast',
            '-tune', 'zerolatency', '-threads', '1', '-g', '15', '-bf', '0', *output],
            creationflags=subprocess.CREATE_NO_WINDOW)

    if args.player:
        return run_player(args, url, send)
    url = url.encode()
    config = (c.c_int32 * 6)(24, 0, 6, 1, 0, 3)  # Auto codec, software, no Unity renderer.
    handle = lib.uzcv_create_stream(c.byref(config))
    check(handle > 0, 'Stream creation failed')

    def stats():
        result = Stats()
        check(lib.uzcv_get_stats(handle, c.byref(result)) == 0, 'Handle lost')
        return result

    def wait_until(condition, timeout):
        start = time.monotonic()
        while not condition(stats()):
            if time.monotonic() - start >= timeout:
                return None
            time.sleep(.02)
        return round((time.monotonic() - start) * 1000)

    sender = None
    all_reset = True
    try:
        check(lib.uzcv_open_url(handle, url) == 0, 'Open rejected')
        for cycle in range(args.cycles + 1):
            width = 256 if cycle % 2 == 0 else 320
            sender = send(width)
            started = wait_until(lambda s: s.width == width and s.decoded >= 10, 14)
            s = stats()
            print(f'cycle={cycle} wanted={width} width={s.width} decoded={s.decoded} ten_frames_ms={started}', flush=True)
            check(sender.poll() is None and started is not None, 'No video after sender start')
            if args.audio_tail and cycle < args.cycles:
                reset = wait_until(lambda s: not (s.width or s.decoded or s.queued), 14)
                check(sender.poll() is None and reset is not None and started + reset >= 7000,
                      'Video silence was missed or the sender ended prematurely')
                print(f'cycle={cycle} audio_active=1 cleared_ms_from_start={started + reset}', flush=True)
            if args.slow_video and width == 256:
                reset = wait_until(lambda s: not (s.width or s.decoded or s.queued), 8)
                check(sender.poll() is None and reset is not None, 'Slow live timeline was never reset')
                print(f'cycle={cycle} half_speed=1 cleared_ms_from_start={started + reset}', flush=True)
            sender.terminate()
            sender.wait(timeout=5)
            sender = None
            if cycle == args.cycles:
                break
            stopped = time.monotonic()
            reset = wait_until(lambda s: not (s.width or s.decoded or s.queued or s.rendered), args.gap)
            all_reset &= reset is not None
            print(f'cycle={cycle} reset_ms={reset} stopped_width={stats().width}', flush=True)
            time.sleep(max(0, args.gap - (time.monotonic() - stopped)))
        start = time.monotonic()
        lib.uzcv_close_url(handle)
        elapsed = (time.monotonic() - start) * 1000
        s = stats()
        print(f'close_ms={elapsed:.1f} width={s.width} decoded={s.decoded}', flush=True)
        check(elapsed < 1000 and not (s.width or s.decoded or s.queued), 'Close did not reset promptly')
        # With no sender present a probe can block. Both replacement and destruction must cancel it.
        for i in range(10):
            start = time.monotonic()
            check(lib.uzcv_open_url(handle, url) == 0, 'Replacement failed')
            check(time.monotonic() - start < 1, 'Slow replacement')
            time.sleep(.05)
    finally:
        if sender:
            sender.terminate()
            sender.wait(timeout=5)
        start = time.monotonic()
        lib.uzcv_destroy_stream(handle)
        elapsed = (time.monotonic() - start) * 1000
        print(f'destroy_ms={elapsed:.1f}', flush=True)
        check(elapsed < 1000, 'Slow destruction')
    check(all_reset, 'Missing session reset')
    print('PASS')


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('dll')
    cli.add_argument('--ffmpeg', default='ffmpeg')
    cli.add_argument('--player', type=Path, help='Probe.exe from Test-WindowsPlayer.ps1 for a D3D12 pixel check')
    cli.add_argument('--audio-tail', action='store_true', help='Continue synthetic AAC after video stops (UDP only)')
    cli.add_argument('--slow-video', action='store_true', help='Alternate half-speed and real-time RTSP senders')
    cli.add_argument('--cycles', type=int, default=3)
    cli.add_argument('--gap', type=float, help='Seconds without a sender (default 12, or 5 with --player)')
    cli.add_argument('--protocol', choices=['raw', 'udp', 'rtp', 'rtsp', 'rtmp'], default='udp')
    cli.add_argument('--mediamtx', type=Path, help='MediaMTX v1.22.1 executable for RTSP/RTMP')
    options = cli.parse_args()
    if options.gap is None:
        options.gap = 5 if options.player else 12
    if options.cycles < 1 or options.gap <= 0:
        cli.error('Provide at least one cycle and a positive gap')
    if options.audio_tail and (options.protocol != 'udp' or options.player):
        cli.error('--audio-tail requires UDP without --player')
    if options.slow_video and (options.protocol != 'rtsp' or options.player or options.cycles % 2 != 1):
        cli.error('--slow-video requires RTSP, an odd cycle count and no --player')
    if options.player and (options.protocol == 'raw' or not 5 <= options.gap <= 10 or not options.player.is_file()):
        cli.error('Use a network protocol, --gap 5 to 10 and an existing Probe.exe with --player')
    if options.protocol == 'raw':
        run(options, None)
        raise SystemExit()
    udp = options.protocol in ('udp', 'rtp')
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM if udp else socket.SOCK_STREAM) as sock:
        sock.bind(('127.0.0.1', 0))
        port = sock.getsockname()[1]
        if options.protocol == 'rtp':
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as rtcp:
                rtcp.bind(('127.0.0.1', port + 1))
    if udp:
        run(options, port)
    else:
        if not options.mediamtx or not options.mediamtx.is_file():
            cli.error('Provide --mediamtx for the local relay')
        with tempfile.TemporaryDirectory() as work:
            config = Path(work) / 'local.yml'
            other = 'rtmp' if options.protocol == 'rtsp' else 'rtsp'
            config.write_text(f"""logLevel: error
rtspTransports: [tcp]
{options.protocol}Address: 127.0.0.1:{port}
{other}: false
hls: false
webrtc: false
srt: false
moq: false
api: false
metrics: false
pprof: false
playback: false
paths:
  test:
""", encoding='ascii')
            relay = subprocess.Popen([str(options.mediamtx.resolve()), str(config)], cwd=work,
                                     creationflags=subprocess.CREATE_NO_WINDOW)
            try:
                time.sleep(.5)
                check(relay.poll() is None, 'Relay failed to start')
                run(options, port)
            finally:
                relay.terminate()
                relay.wait(timeout=5)
