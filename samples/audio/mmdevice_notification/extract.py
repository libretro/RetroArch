from pathlib import Path
import re

here = Path(__file__).resolve().parent
source = (here.parents[2] / 'audio/common/mmdevice_common.c').read_text()
masked = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\])*"',
                lambda m: ' ' * len(m[0]), source, flags=re.S)
parts = []
for name in ('void mmdevice_capture_changed(',
             'HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(',
             'HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(',
             'bool mmdevice_watch_start(', 'void mmdevice_watch_stop('):
    start = source.index(name)
    end = masked.index('{', start) + 1
    depth = 1
    while depth:
        depth += (masked[end] == '{') - (masked[end] == '}')
        end += 1
    parts.append('static ' + source[start:end])
(here / 'driver_start.inc').write_text('\n\n'.join(parts) + '\n')
