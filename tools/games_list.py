#!/usr/bin/env python3
"""The app's list of games as text, and back: where each game's music lies, so that it needs no search.

    python tools/games_list.py unpack games.txt     writes what is in music/src/main/cpp/readers/solutions_data.cpp as text
    python tools/games_list.py pack games.txt       puts a changed text back

One line a game, tabs between the columns, empty ones left out at the end:

    print     the game's fingerprint: made from the names and sizes of its files (a cartridge: its head and checksum)
    console   ps2, n64, gb ...
    serial    the number the disc or cartridge gives itself
    title     the game's name
    music     how many songs a full search found
    sounds    how many other sounds
    where     how they are found, "|" between several ways (see Solution in music/src/main/cpp/readers/solutions.h)
    note      r9: found by the ninth version of the reader
    region, languages, version, disc
    family    the same for the same game's other regions and versions

Lines that begin with @ say more about a game already listed:

    @name <print> <seconds> <the reader's name of a song> <its real name>
    @hack <print>       a changed or copied release ("Hide ROM hacks" leaves it out)
    @loose <family>     a family that many homebrew games share, so it tells nothing
    @move <print> ...   a song that is music though it looks like an effect, or the other way round
"""
import os
import lzma
import re
import sys

DATA = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "music", "src", "main", "cpp", "readers", "solutions_data.cpp")
# The list is raw LZMA2, as readBook in music/src/main/cpp/readers/solutions.cpp decodes it.
FILTERS = [{"id": lzma.FILTER_LZMA2, "preset": 9 | lzma.PRESET_EXTREME}]
SIZES = "const size_t kSolutionData_ = "


def unpack():
    text = open(DATA, encoding="utf8").read()
    packed = bytearray()
    body = text[text.index("const char kSolutionData[] =\n"):text.index(SIZES)]
    for piece in re.findall(r'^  "(.*)"$', body, re.M):
        for octal, plain in re.findall(r"\\([0-7]{3})|(.)", piece):
            packed.append(int(octal, 8) if octal else ord(plain))
    return lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[{"id": lzma.FILTER_LZMA2, "dict_size": 1 << 27}]).decompress(bytes(packed))


def pack(body):
    small, pieces = lzma.compress(body, format=lzma.FORMAT_RAW, filters=FILTERS), []
    for at in range(0, len(small), 64):
        line = "".join(chr(b) if 32 <= b < 127 and chr(b) not in '"\\?' and not 48 <= b < 56 else "\\%03o" % b for b in small[at:at + 64])
        pieces.append('  "' + line + '"\n')
    old = open(DATA, encoding="utf8").read()
    head = old[:old.index("const char kSolutionData[] =\n")]
    tail = old[old.index("\n", old.index(SIZES)) + 1:]  # kDatabase and the end of the namespace, as they were
    with open(DATA, "w", encoding="utf8", newline="\n") as out:
        out.write(head + "const char kSolutionData[] =\n" + ("".join(pieces) or '  ""\n') + ";\n")
        out.write(SIZES + "%d, kSolutionText_ = %d;\n" % (len(small), len(body)) + tail)


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("unpack", "pack"):
        sys.exit(__doc__)
    if sys.argv[1] == "unpack":
        with open(sys.argv[2], "wb") as f:
            f.write(unpack())
    else:
        pack(open(sys.argv[2], "rb").read().replace(b"\r\n", b"\n"))
