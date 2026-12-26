#!/usr/bin/env python3
"""Exercise real Matroska DTS playback, timing, seek and state restoration."""
import array
import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'gfx/gfx_thumbnail_preview'))
from webm_audio_padding import elements, element


def codec_delay(data):
    """Shift audio by exactly 96 ms without rounding encoder packet times."""
    result = bytearray()
    for ident, body in elements(data):
        if ident == 0x18538067:
            segment = bytearray()
            for child, payload in elements(body):
                if child in (0x114D9B74, 0x1C53BB6B, 0xBF):
                    continue  # Position-bearing indexes, CRC.
                if child == 0x1654AE6B:
                    tracks = bytearray()
                    for kind, entry in elements(payload):
                        if kind == 0xBF:
                            continue
                        if kind == 0xAE and dict(elements(entry)).get(0x86) == b'A_DTS':
                            entry = b''.join(element(k, v) for k, v in elements(entry)
                                             if k not in (0x56AA, 0xBF))
                            entry += element(0x56AA, (96000000).to_bytes(4, 'big'))
                        tracks += element(kind, entry)
                    payload = tracks
                segment += element(child, payload)
            body = segment
        result += element(ident, body)
    return result

def borrow_fixture(source, destination):
    """Two real DTS packets separated by enough inert bytes to retire pages."""
    top = list(elements(source.read_bytes()))
    segment = dict(elements(dict(top)[0x18538067]))
    packets = []
    for ident, body in elements(dict(top)[0x18538067]):
        if ident == 0x1F43B675:
            for kind, packet in elements(body):
                if kind == 0xA3 and packet[0] == 0x82:
                    packets.append(packet[4:])
    if len(packets) < 2:
        raise ValueError('missing DTS fixture packets')
    cluster = element(0xE7, b'\0')
    cluster += element(0xA3, b'\x82\0\0\x80' + packets[0])
    cluster += element(0xEC, bytes(9 * 1024 * 1024))
    cluster += element(0xA3, b'\x82\0\x0b\x80' + packets[1])
    cluster += element(0xA3, b'\x81\0\x20\x80\0')
    body = element(0x1654AE6B, segment[0x1654AE6B]) + element(0x1F43B675, cluster)
    destination.write_bytes(element(0x1A45DFA3, dict(top)[0x1A45DFA3])
                            + element(0x18538067, body))


binary = Path(sys.argv[1]).resolve()
runner = shlex.split(os.environ.get('RUNNER', ''))
ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')
with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    for channels in (1, 2, 6):
        for case in ((0, 1, 'codec-delay', 'gap', 'overlap') if channels == 2 else (0, 1)):
            delay = case if isinstance(case, (int, float)) else 0
            movie = root / 'dts.mkv'
            gain = 0.6 if channels == 6 else 0.1
            tone = '|'.join(f'{gain}*sin(2*PI*{300+100*c}*t)' for c in range(channels))
            layout = {1: 'mono', 2: 'stereo', 6: '5.1(side)'}[channels]
            extra = []
            if case == 'gap':
                # Later timestamps, not dropped sound: FFmpeg 8 closes the gap
                # aselect leaves.
                extra = ['-af', r'asetnsamples=n=512,asetpts=PTS+if(gte(T\,0.5)\,0.5/TB\,0)']
            elif case == 'overlap':
                extra = ['-af', r'asetnsamples=n=512,asetpts=PTS-if(gte(T\,1)\,0.5/TB\,0)']
            subprocess.run([ffmpeg, '-v', 'error', '-y', '-f', 'lavfi', '-i',
                            'color=size=64x48:rate=30:duration=4', '-itsoffset', str(delay),
                            '-f', 'lavfi', '-i', f'aevalsrc={tone}:s=48000:d=2:c={layout}',
                            '-c:v', 'libvpx', '-deadline', 'realtime', '-c:a', 'dca',
                            '-strict', '-2', '-b:a', '768k', '-avoid_negative_ts', 'disabled',
                            *extra, str(movie)], check=True)
            if channels == 2 and case == 0 and len(sys.argv) > 2:
                spaced = root / 'dts-borrow.mkv'
                borrow_fixture(movie, spaced)
                spaced_arg = str(spaced)
                if runner == ['wine']:
                    spaced_arg = subprocess.check_output(['winepath', '-w', spaced_arg], text=True).strip()
                subprocess.run([*runner, str(Path(sys.argv[2]).resolve()), spaced_arg], check=True)
            pan = {1: 'pan=stereo|c0=c0|c1=c0', 2: 'anull',
                   6: 'pan=stereo|c0=FL+0.70710678*FC+0.70710678*SL|c1=FR+0.70710678*FC+0.70710678*SR'}[channels]
            pcm = array.array('h')
            pcm.frombytes(subprocess.check_output([ffmpeg, '-v', 'error', '-copyts',
                '-i', str(movie), '-map', '0:a:0', '-af', 'aresample=async=1:first_pts=0,' + pan,
                '-ac', '2', '-f', 's16le', 'pipe:1']))
            if case == 'codec-delay':
                movie.write_bytes(codec_delay(movie.read_bytes()))
                pcm = pcm[4608 * 2:]
            onset = next(i // 2 for i, v in enumerate(pcm) if abs(v) > 64)
            Path(str(movie) + '.onset').write_text(str(onset))
            Path(str(movie) + '.head').write_bytes(pcm[:8192].tobytes())
            movie_arg = str(movie)
            if runner == ['wine']:
                movie_arg = subprocess.check_output(['winepath', '-w', movie_arg], text=True).strip()
            args = [*runner, str(binary), movie_arg, str(max(0, int(delay * 48000)))]
            env = dict(os.environ, EXPECT_DTS_CHANNELS=str(channels))
            if case == 'overlap':
                env['EXPECT_OVERLAP_FRAMES'] = '24000'
            if case == 'gap':
                longest = (0, 0)
                start = None
                for i in range(len(pcm) // 2):
                    silent = abs(pcm[2*i]) <= 64 and abs(pcm[2*i+1]) <= 64
                    if silent and start is None:
                        start = i
                    elif not silent and start is not None:
                        if i - start > longest[1] - longest[0]:
                            longest = (start, i)
                        start = None
                if longest[1] - longest[0] < 16000:
                    raise ValueError('fixture lost its timestamp gap')
                args += [str(longest[0] + 2048), str(longest[1] - 2048)]
            subprocess.run(args, check=True, env=env)
            print(f'PASS: Matroska DTS {channels} channels, case {case}', flush=True)
