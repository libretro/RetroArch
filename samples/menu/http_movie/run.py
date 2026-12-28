"""Exercise the Load Content paste handler with a deliberately pending transfer."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

here = Path(__file__).resolve().parent
source = (here.parents[2] / "menu/menu_driver.c").read_text(encoding="utf-8")
start = source.rindex("#ifdef MENU_ASYNC_MOVIE", 0, source.index("struct menu_movie_job\n{"))
end = source.index("static void menu_http_movie_deinit(", start)
paste = source.index("static void menu_request_content_url(", end)
music = source.index("static bool menu_viewer_open_music(")
code = source[music:source.index("\n}", music) + 2] + "\n"
code += source[start:end] + source[paste:source.index("\n}", paste) + 2]
mixer = source.index("static void menu_mixer_downloaded(")
code += "\n" + source[mixer:source.index("\n}", mixer) + 2]
row = source.index("bool menu_driver_http_movie_row(")
code += "\n" + source[row:source.index("\n}", row) + 2]
selected = source.index("bool menu_driver_http_movie_selected(")
code += "\n" + source[selected:source.index("\n}", selected) + 2]
tiles = (here.parents[2] / "menu/menu_tiles.inc").read_text(encoding="utf-8")
context = tiles.index("static bool menu_tiles_context(")
code += "\n" + tiles[context:tiles.index("\n}", context) + 2]
common = here.parents[2] / "libretro-common"
image = (common / "formats/image_texture.c").read_text(encoding="utf-8")
first = image.index("enum image_type_enum image_texture_get_type(")
last = image.index("\n}", image.index("enum image_type_enum image_texture_get_type_ext("))
code = image[first:last + 2] + "\n" + code
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / "movie.inc").write_text(code, encoding="utf-8")
    exe = path / "test.exe"
    for flags in ([], ["-DMENU_ASYNC_MOVIE"]):
        subprocess.run(shlex.split(os.environ.get("CC", "cc")) + flags + [
            "-std=gnu99", "-DHAVE_RMP4", "-DHAVE_RWEBM", "-DHAVE_RAVI",
            "-I" + str(common / "include"), "-I" + tmp, str(here / "test.c"), "-o", str(exe)], check=True)
        subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
