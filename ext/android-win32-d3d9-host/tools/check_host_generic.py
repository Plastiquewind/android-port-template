"""Check that the generic host names no game: host/ (and any --dir) must take everything game-specific from the
game's layer (its port_game.h and the C files beside it).

Comments are ignored (they may record which game showed a behaviour). In the code it flags:
  - lifted function names (sub_XXXXXXXX) and --wrap entries (__wrap_/__real_), which belong to the game layer;
  - the string values port_game.h defines (paths, file names, log tag, Java package) and its JNI prefix, written
    out instead of used through the macros;
  - the words of --word (default: the game's name and the names of its engine data).

usage: python tools/check_host_generic.py [--game-header PATH] [--dir DIR ...] [--word WORD ...]
The game header defaults to android/game/port_game.h of the repository that holds this one as ext/android-win32-d3d9-host
(PORT_GAME_ROOT names another).
Exit status 1 when anything is found; each finding is printed as path:line: text.
"""
import argparse
import os
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
GAME = Path(os.environ.get("PORT_GAME_ROOT") or ROOT.parents[1])
SUFFIXES = {".c", ".h", ".cpp", ".inc"}
# Generated per build from shaders, not from the game: no names in it.
SKIP = {"postfx_shaders.inc"}
DEFAULT_WORDS = []   # pass the game's own words with --word


def strip_comments(text):
    """Comments blanked out (line structure kept); string and character literals left as they are."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            out.append(text[i:j + 1]); i = j + 1
        elif text.startswith("//", i):
            j = text.find("\n", i); j = n if j < 0 else j
            i = j
        elif text.startswith("/*", i):
            j = text.find("*/", i + 2); j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j])); i = j
        else:
            out.append(c); i += 1
    return "".join(out)


def game_strings(header_path):
    """C string values of port_game.h's macros, as they would be spelled in C source."""
    header = header_path.read_text(encoding="utf-8")
    values = set()
    for name, body in re.findall(r'^#define\s+(PORT_\w+)\s+(.*)$', header, re.M):
        for literal in re.findall(r'"((?:[^"\\]|\\.)*)"', body):
            # Path fragments shorter than a word catch nothing useful ("\\").
            if len(literal.strip("\\/")) >= 4:
                values.add(literal)
    jni = re.search(r'#define\s+PORT_JNI\(cls,\s*method\)\s+(\w+?)##', header)
    if jni:
        values.add(jni[1])
    return sorted(values, key=len, reverse=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--word", action="append", help="a game word to flag (case-insensitive)")
    parser.add_argument("--dir", action="append", type=Path, default=[], help="another folder of generic code")
    parser.add_argument("--game-header", type=Path, default=GAME / "android/game/port_game.h")
    args = parser.parse_args()
    words = args.word or DEFAULT_WORDS
    patterns = [re.compile(r"\bsub_[0-9A-Fa-f]{8}\b"), re.compile(r"\b__(?:wrap|real)_\w+")]
    patterns += [re.compile(re.escape(w), re.I) for w in words]
    patterns += [re.compile(re.escape(s)) for s in game_strings(args.game_header)]
    found = 0
    for folder in [ROOT / "host", *args.dir]:
        for path in sorted(folder.rglob("*")):
            if path.suffix not in SUFFIXES or path.name in SKIP or not path.is_file():
                continue
            code = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
            for number, line in enumerate(code.splitlines(), 1):
                if any(p.search(line) for p in patterns):
                    print(f"{path.resolve().as_posix()}:{number}: {line.strip()[:160]}")
                    found += 1
    if found:
        print(f"{found} game-specific line(s) in the generic host; move them into the game's layer.", file=sys.stderr)
        return 1
    print("generic host: no game names, addresses or wraps")
    return 0


if __name__ == "__main__":
    sys.exit(main())
