"""List the GameOS (LV2) system calls and library imports of a decrypted GameOS program, such as ps1_netemu.

Usage: python lv2scan.py <elf>

Names come from public PS3 homebrew headers; numbers without a name are printed as they are.
"""
import collections
import re
import struct
import sys

import highaddr as h

GROUPS = [
    (1, 40, "process"), (41, 57, "PPU threads"), (58, 59, "PPU threads, faults"), (60, 69, "trace, interrupt threads"),
    (70, 79, "timers"), (80, 89, "interrupt tags"), (82, 89, "event flags"), (90, 99, "semaphores"),
    (100, 119, "mutexes, conditions"), (120, 127, "read/write locks, event ports"), (128, 140, "event queues, ports"),
    (141, 149, "time"), (150, 199, "SPUs"), (300, 329, "memory mapper, vm"), (330, 337, "memory mapper"),
    (340, 379, "memory"), (380, 399, "power, LEDs"), (400, 499, "tty, modules"), (500, 599, "HID, USB, Bluetooth"),
    (600, 630, "storage"), (650, 665, "audio"), (666, 677, "RSX"), (699, 730, "network"), (800, 869, "files, SS"),
    (870, 899, "SS"), (900, 1000, "other"),
]


def main():
    segs = h.load(sys.argv[1])
    calls = collections.defaultdict(list)
    for va, data, code in segs:
        if not code:
            continue
        words = struct.unpack(">%dI" % (len(data) // 4), data[:len(data) & ~3])
        for i, w in enumerate(words):
            if w != 0x44000002:
                continue
            number = None
            for x in reversed(words[max(0, i - 24):i]):
                if x >> 16 == 0x3960:                                   # li r11,N
                    number = x & 0xFFFF
                    break
                if x == 0x44000002 or x == 0x4E800020:
                    break
            calls[number].append(va + i * 4)
    for n in sorted(calls, key=lambda v: (v is None, v)):
        name = "not resolved" if n is None else next((g for a, b, g in GROUPS if a <= n <= b), "?")
        print("%-5s %-34s %3d  %s" % (n, name, len(calls[n]), " ".join("%#x" % a for a in calls[n][:5])))
    blob = b"\0".join(d for _v, d, _c in segs)
    names = sorted(set(re.findall(rb"\b(?:cell|sys|sce)[A-Z_][A-Za-z0-9_]{3,30}(?=\0)", blob)))
    print("\nnames:", " ".join(n.decode() for n in names))


if __name__ == "__main__":
    main()
