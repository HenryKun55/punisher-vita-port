#!/usr/bin/env python3
"""Reads a profile of the game (profiles/NAME.pun): its name, difficulty and cheats.

    tools/pun_profile.py profiles/*.pun

Read only. The file: two dwords (1, then the record's size 0x74F0), then the
record the game keeps at [0x00667618] (loaded whole by f_004DEBC0):
  +0x004  the name (the cheat name "V PIRATE" opens every mission and lets
          every cheat be switched, unlocked or not: the cheat menu at 0x00480911)
  +0x260  the difficulty: 0 Easy, 1 Normal, 2 Hard (f_00462B20; the player's
          most health by it, f_00462120: 5, 3, 2)
  +0x644  flags: 2 = a cheat was on during play (f_0047F960, f_0048E100)
  +0x74C4 7 bytes, a cheat unlocked (by medals), in the order below
  +0x74CB 7 bytes, a cheat on (Extras > Cheats switches it; a new profile
          has all off: 0x004DA164)
The cheats' names: their texts at 0x005F9840... (f_005EBEA0).
"""
import struct
import sys

CHEATS = ["Invulnerability", "Unlimited Ammo", "Unlimited Slaughter Mode", "No Reload",
          "One Shot, One Kill", "Gun Splitters", "Crazy Deaths"]
DIFFICULTY = {0: "Easy", 1: "Normal", 2: "Hard"}
SIZE = 0x74F0


def read(path):
    d = open(path, "rb").read()
    count, size = struct.unpack_from("<II", d, 0)
    if size != SIZE or len(d) < 8 + SIZE:
        raise ValueError("%s: not a profile (record size 0x%X, %d bytes)" % (path, size, len(d)))
    r = d[8:8 + SIZE]
    name = r[4:4 + 32].split(b"\0")[0].decode("latin-1")
    diff = struct.unpack_from("<I", r, 0x260)[0]
    flags = struct.unpack_from("<I", r, 0x644)[0]
    unlocked = [r[0x74C4 + i] != 0 for i in range(7)]
    on = [r[0x74CB + i] != 0 for i in range(7)]
    return name, diff, flags, unlocked, on


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    for path in sys.argv[1:]:
        name, diff, flags, unlocked, on = read(path)
        print("%s: profile \"%s\", difficulty %s%s" % (path, name, DIFFICULTY.get(diff, "?%d" % diff),
              " (the cheat name: every cheat can be switched)" if name == "V PIRATE" else ""))
        print("  cheats used in play: %s" % ("yes" if flags & 2 else "no"))
        for i, n in enumerate(CHEATS):
            print("  %-26s %-9s %s" % (n, "unlocked" if unlocked[i] else "locked", "ON" if on[i] else "off"))


main()
