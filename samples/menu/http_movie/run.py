"""Exercise the Load Content paste handler with a deliberately pending transfer."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

here = Path(__file__).resolve().parent
source = (here.parents[2] / "menu/menu_driver.c").read_text(encoding="utf-8")
start = source.index("struct menu_http_movie\n{")
end = source.index("static void menu_http_movie_deinit(", start)
paste = source.index("static void menu_request_content_url(", end)
code = source[start:end] + source[paste:source.index("\n}", paste) + 2]
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / "movie.inc").write_text(code, encoding="utf-8")
    exe = path / "test.exe"
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) + [
        "-std=gnu99", "-I" + tmp, str(here / "test.c"), "-o", str(exe)], check=True)
    subprocess.run(shlex.split(os.environ.get("RUNNER", "")) + [str(exe)], check=True)
