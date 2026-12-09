#!/usr/bin/env python3
"""Copies solarOSmatouch's games (its examples/asm) into examples/ for livescript.

livescript has the names those games use from asm (display, stride,
setPixelsize, keyHeld, readKey, the WAD next to the script, argc/arg(),
setResolution(W400x240), the Game Boy's rom functions, sin/atan2/hypot), so
the scripts are the same but for these:
- asm's frame buffer keeps RGB565 with its two bytes swapped, as the games
  draw it: main() starts with swapColorBytes(1);
- clearing a window uses clear(), limited to its drawable area;
- main()'s parameters, if it has some, are arg(0), arg(1)... (asm passes
  them both ways);
- the comments say `livescript run` where they said `asm run`.

  tools/make_games.py PATH/TO/solarOSmatouch/examples/asm

GT 32 is tools/make_gt32.py's (from the compiler's own CitySandbox).
"""
import os, re, shutil, sys

GAMES = {
    # script: the files that go with it
    "driftwing": ["driftwing.wad"],
    "gameboy": [],
    "ironforge": ["ironforge.wad", "ironforge-freedoom-COPYING.txt"],
    "lumenfall": ["lumenfall.wad"],
    "mazechase": [],
    "neonracer": [],
    "prismbreak": [],
    "valmora": ["valmora.wad"],
    "valmoralow": ["valmoralow.wad"],
    "vault13h": [],
    "wickwire": ["wickwire.wad"],
    "wickwirelow": ["wickwirelow.wad"],
}

NOTE = ("// livescript: solarOSmatouch's examples/asm/%s.sc, copied by\n"
        "// tools/make_games.py (main() starts with swapColorBytes(1): the game's\n"
        "// colours have their two bytes swapped, as asm's frame buffer keeps them).\n"
        "// Ctrl+C ends it.\n//\n")


def port(src_dir, out_dir, name):
    src = open(os.path.join(src_dir, name + ".sc")).read()
    out = re.sub(r"\basm run\b", "livescript run", src)
    out = out.replace(
        "   uint16_t black = col(0, 0, 0);\n"
        "   for (int k = 0; k < 2; k++)\n"
        "   {\n"
        "      for (int i = 0; i < 480 * stride; i++)\n"
        "         display[i] = black;\n",
        "   for (int k = 0; k < 2; k++)\n"
        "   {\n"
        "      clear();\n",
    )
    out = out.replace("// the whole 800x480 frame black, in both buffers",
                      "// the active picture black, in both buffers")
    # asm passes the command's parameters to main(int a, ...) too: here
    # they are arg(0), arg(1)...
    m = re.search(r"\n(int|void) main\(([^)]*)\)\s*\{\n", out)
    assert m, name + ": no main()"
    params = [p.strip() for p in m.group(2).split(",") if p.strip() and p.strip() != "void"]
    lines = "".join("   %s = arg(%d);\n" % (p, i) for i, p in enumerate(params))
    out = (out[:m.start()] + "\n%s main()\n{\n   swapColorBytes(1);\n%s" % (m.group(1), lines) +
           out[m.end():])
    open(os.path.join(out_dir, name + ".sc"), "w").write(NOTE % name + out)
    for extra in GAMES[name]:
        shutil.copyfile(os.path.join(src_dir, extra), os.path.join(out_dir, extra))


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_dir = os.path.join(root, "examples")
    for name in GAMES:
        port(sys.argv[1], out_dir, name)
        print("examples/%s.sc" % name, *("examples/" + e for e in GAMES[name]))


main()
