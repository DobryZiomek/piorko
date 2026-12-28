#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Tworzy src/unitab.h i src/keysym.h.

Tablice są w repozytorium, więc do budowania ten skrypt nie jest potrzebny.
Szerokości znaków pochodzą z wcwidth() biblioteki C, bo z niej korzystają
programy działające w terminalu. Uruchomienie: python3 narzedzia/gen-tablice.py
(wymaga pliku /usr/include/X11/keysymdef.h z pakietu x11proto-dev).
"""
import ctypes
import locale
import pathlib
import re
import unicodedata

src = pathlib.Path(__file__).resolve().parent.parent / "src"


def rows(items, per):
    for i in range(0, len(items), per):
        yield "    " + " ".join(items[i:i + per])


def widths():
    libc = ctypes.CDLL(None)
    libc.wcwidth.argtypes = [ctypes.c_wchar]
    for name in ("C.UTF-8", "C.utf8", "en_US.UTF-8"):
        try:
            locale.setlocale(locale.LC_ALL, name)
            break
        except locale.Error:
            continue
    else:
        raise SystemExit("potrzebny język z UTF-8, np. C.UTF-8")
    out, prev = [], None
    for cp in range(0x300, 0x110000):
        w = 1 if 0xD800 <= cp < 0xE000 else libc.wcwidth(chr(cp))
        if w not in (0, 2):
            w = 1
        if w != prev:
            out.append((cp, w))
            prev = w
    return out


def compositions():
    """Litery łacińskie, greckie i cyrylica złożone z podstawy i jednego znaku."""
    out = []
    ranges = [(0xC0, 0x250), (0x370, 0x530), (0x1E00, 0x2000)]
    for lo, hi in ranges:
        for cp in range(lo, hi):
            d = unicodedata.decomposition(chr(cp))
            if not d or d.startswith("<"):
                continue
            parts = [int(x, 16) for x in d.split()]
            if len(parts) != 2 or unicodedata.normalize("NFC", chr(cp)) != chr(cp):
                continue
            if 0x300 <= parts[1] < 0x370:
                out.append((parts[0], parts[1], cp))
    return sorted(out)


def keysyms():
    text = pathlib.Path("/usr/include/X11/keysymdef.h").read_text(encoding="utf-8")
    out = {}
    for m in re.finditer(r"^#define XK_\w+\s+0x([0-9a-f]+)\s*/\*[ (]*U\+([0-9A-F]{4,6})", text, re.M):
        sym, cp = int(m[1], 16), int(m[2], 16)
        if 0x100 <= sym <= 0xFFFF and cp <= 0xFFFF:
            out.setdefault(sym, cp)
    return sorted(out.items())


w, c, k = widths(), compositions(), keysyms()
note = ("/* SPDX-License-Identifier: GPL-3.0-only */\n"
        "/* Plik wygenerowany przez narzedzia/gen-tablice.py - nie edytować. */\n")

with open(src / "unitab.h", "w", encoding="utf-8", newline="\n") as f:
    f.write(note + "/* Początki przedziałów: znak << 2 | szerokość. */\n")
    f.write("static const uint32_t uni_width[] = {\n")
    f.write("\n".join(rows([f"0x{cp << 2 | width:x}," for cp, width in w], 10)))
    f.write("\n};\n/* Podstawa, znak łączący, gotowa litera. */\n")
    f.write("static const uint16_t uni_comp[][3] = {\n")
    f.write("\n".join(rows([f"{{0x{a:x},0x{b:x},0x{r:x}}}," for a, b, r in c], 5)))
    f.write("\n};\n")

with open(src / "keysym.h", "w", encoding="utf-8", newline="\n") as f:
    f.write(note + "/* Symbole klawiszy X11 spoza Latin-1 i ich znaki Unicode. */\n")
    f.write("static const uint16_t keysyms[][2] = {\n")
    f.write("\n".join(rows([f"{{0x{s:x},0x{cp:x}}}," for s, cp in k], 7)))
    f.write("\n};\n")

print(f"szerokości: {len(w)}, złożenia: {len(c)}, klawisze: {len(k)}")
