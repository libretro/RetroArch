"""Compile the shipping content classifiers with and without FFmpeg."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'retroarch.c').read_text(encoding='utf-8')

def function(name):
    match = re.search(r'(?m)^(?:enum \w+|static INLINE char) ' + name + r'\(', source)
    assert match, name
    begin = source.index('{', match.start())
    depth = 1
    end = begin + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[match.start():end]

functions = '\n'.join(function(name) for name in (
    'media_extension_lower', 'path_is_media_type_ext', 'path_is_media_type', 'retroarch_builtin_core_type'))
groups = [('rarch_content_type', 'RARCH_CONTENT_'),
          ('rarch_core_type', 'CORE_TYPE_'), ('msg_file_type', 'FILE_TYPE_')]
enums = '\n'.join('enum %s { %s };' % (kind, ','.join(sorted(set(
    re.findall(r'\b' + prefix + r'\w+', functions))))) for kind, prefix in groups)
fixture = r'''
#include <assert.h>
#include <string.h>
#include <boolean.h>
#define INLINE
#define HAVE_WEBMPLAYER 1
#define HAVE_RDVDPLAYER 1
#define STRLEN_CONST(s) (sizeof(s)-1)
#define string_is_equal(a,b) (!strcmp(a,b))
#define string_is_equal_noncase(a,b) (!strcmp(a,b))
#define string_starts_with_size(a,b,n) (!strncmp(a,b,n))
typedef struct settings { struct { bool multimedia_builtin_mediaplayer_enable; } bools; } settings_t;
static settings_t settings;
static settings_t *config_get_ptr(void) { return &settings; }
static const char *path_get_extension(const char *p)
{ const char *dot = strrchr(p, '.'); return dot ? dot + 1 : ""; }
static bool libretro_ffmpeg_ffmpeg_core_supports_extension(const char *p)
{ (void)p; return false; }
ENUMS
static enum msg_file_type msg_hash_to_file_type(const char *p)
{
   if (!strcmp(p,"ifo") || !strcmp(p,"vob")) return FILE_TYPE_VOB;
   if (!strcmp(p,"webm")) return FILE_TYPE_WEBM;
   return (enum msg_file_type)-1;
}
FUNCTIONS
int main(void)
{
   settings.bools.multimedia_builtin_mediaplayer_enable = true;
   assert(path_is_media_type("VIDEO_TS.IFO") == RARCH_CONTENT_MOVIE);
   assert(path_is_media_type("title.vob") == RARCH_CONTENT_MOVIE);
   assert(path_is_media_type("game.iso") == RARCH_CONTENT_NONE);
   assert(path_is_media_type(NULL) == RARCH_CONTENT_NONE);
   assert(retroarch_builtin_core_type("VIDEO_TS.ifo") == CORE_TYPE_WEBM);
   assert(retroarch_builtin_core_type("title.vob") == CORE_TYPE_WEBM);
   assert(retroarch_builtin_core_type("game.iso") == CORE_TYPE_PLAIN);
#ifdef HAVE_FFMPEG_CORE
   assert(retroarch_builtin_core_type("clip.webm") == CORE_TYPE_FFMPEG);
#else
   assert(retroarch_builtin_core_type("clip.webm") == CORE_TYPE_WEBM);
#endif
   settings.bools.multimedia_builtin_mediaplayer_enable = false;
   assert(retroarch_builtin_core_type("title.vob") == CORE_TYPE_PLAIN);
   return 0;
}
'''.replace('ENUMS', enums).replace('FUNCTIONS', functions)
cc = shlex.split(os.environ.get('CC', 'cc'))
with tempfile.TemporaryDirectory(prefix='dvd-content-') as scratch:
    path = Path(scratch)
    (path / 'test.c').write_text(fixture, encoding='utf-8')
    for flags in ([], ['-DHAVE_FFMPEG=1'], ['-DHAVE_FFMPEG=1', '-DHAVE_FFMPEG_CORE=1']):
        exe = path / ('test.exe' if os.name == 'nt' else 'test')
        subprocess.run(cc + ['-std=c89', '-pedantic-errors', '-I' + str(root / 'libretro-common/include')]
                       + flags + [str(path / 'test.c'), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
print('DVD content classification: native-only and FFmpeg coexistence passed')
