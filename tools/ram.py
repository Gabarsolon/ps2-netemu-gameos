"""Give back memory the emulator does not need as a GameOS process.

Usage: python ram.py <output of vu0mem.py> <output.elf>

Code cache, 16 MiB. The cache for translated PS2 code consists of 0x10000000..0x11f80000 and 0x12000000..0x13000000, two
blocks on one free list, with the heap for hardware access stubs between them. The setup no longer adds the second
block. Before it translates code, the emulator goes round the cache and drops the oldest translations until the new one
fits (0x181b44), so a smaller cache only means that more code is translated again.

Memory card buffer, 8.2 MiB. 0x1bdc7a0..0x241c7a0 in the uninitialised data is used by one function, 0x1289f0, which
nothing calls. The data segment becomes two, with a gap of whole 64 KiB pages between them.
"""
import struct
import sys

import highaddr as h

# address: (old word, new word)
CODE = {
    0x18302C: (0xE93F0118, 0x480000B4),                         # ld r9,0x118(r31) -> b 0x1830e0, past the second block
    0x183178: (0x3CA00300, 0x3CA00200),                         # size of the area cleared at the start: 48 -> 32 MiB
}
DEAD, DEAD_DESCRIPTOR = 0x1289F0, 0x723EC0
GAP = (0x1BE0000, 0x2410000)
MIB = 1 << 20


def main():
    blob = bytearray(open(sys.argv[1], "rb").read())
    segs = h.load(sys.argv[1])
    read = h.reader(segs)
    phoff, count = struct.unpack_from(">Q", blob, 0x20)[0], struct.unpack_from(">H", blob, 0x38)[0]
    heads = [list(struct.unpack_from(">IIQQQQQQ", blob, phoff + i * 0x38)) for i in range(count)]
    assert count == 3 and phoff + 4 * 0x38 <= heads[0][2]
    text = heads[0]
    for va, (old, new) in CODE.items():
        assert struct.unpack(">I", read(va, 4))[0] == old, hex(va)
        struct.pack_into(">I", blob, text[2] + va - text[3], new)
    for i in range(0, text[5], 4):
        w = struct.unpack_from(">I", blob, text[2] + i)[0]
        if w >> 26 == 18:
            to = (w & 0x3FFFFFC ^ 0x2000000) - 0x2000000 + (0 if w & 2 else text[3] + i)
            assert to != DEAD, "%#x calls the unused function" % (text[3] + i)
    data = bytes(blob[heads[1][2]:heads[1][2] + heads[1][5]]) + bytes(blob[heads[2][2]:heads[2][2] + heads[2][5]])
    assert struct.pack(">I", DEAD_DESCRIPTOR) not in data

    last = heads[2]
    end = last[3] + last[6]
    assert last[3] + last[5] <= GAP[0] < GAP[1] < end and not any(v & 0xFFFF for v in GAP)
    first = last[:]
    first[6] = GAP[0] - last[3]
    second = [1, last[1], last[2] & ~0xFFFF, GAP[1], GAP[1], 0, end - GAP[1], last[7]]
    for i, head in enumerate((first, second)):
        struct.pack_into(">IIQQQQQQ", blob, phoff + (2 + i) * 0x38, *head)
    struct.pack_into(">H", blob, 0x38, 4)
    open(sys.argv[2], "wb").write(blob)
    print("saved: code cache 16 MiB, card buffer %.1f MiB" % ((GAP[1] - GAP[0]) / MIB))


if __name__ == "__main__":
    main()
