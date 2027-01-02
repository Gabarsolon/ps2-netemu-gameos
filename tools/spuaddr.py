"""Move the SPU addresses from 0x40000000 (0x80000 apart) to 0xe0000000 (0x100000 apart), where GameOS has raw SPUs.

Usage: python spuaddr.py <ram.elf> <output.elf>

The inner layout is the same: local store at +0, problem state at +0x40000. `lis` cannot build 0xe0000000 (it extends
the sign), so constants are loaded from a small table next to the TOC, and computed addresses use `oris`.

A process cannot reach the privileged registers (+0x10060000). Their base becomes DUMMY, a block in the dead memory card
buffer. The start function has to write DUMMY_MFC into it and set the signal modes with a GameOS call.
"""
import struct
import sys

import fixedaddr as f
import highaddr as h

OLD, NEW = 0x40000000, 0xE0000000
# GameOS gives 5 raw SPUs. The graphics back end (SPU 5) gets number 1, because the graphics chip reads its local store. The
# sound program (1) and the video decoder (6) are ordinary memory 0x100000 apart at SHADOW. The second back end (7) gets number 5,
# a sixth raw SPU that the port only makes while the decoder is idle (port/source/backends.c).
SHADOW = 0x7F000000
PLACE = {0: NEW, 1: SHADOW, 2: NEW + 0x200000, 3: NEW + 0x300000, 4: NEW + 0x400000, 5: NEW + 0x100000,
         6: SHADOW + 0x100000, 7: NEW + 0x500000}
SECOND = 0x191FC                            # start of a loop over the SPUs, so this is number 1, not the sound program
BACK_END = [0x2047C, 0x20494, 0x204DC]      # li r3,5 for calls that turn the number into an address
TABLE, TABLE_END = 0x74F940, 0x750000
DUMMY = 0x1BD9800                   # +0x3000..+0x5018 is used; the dead buffer starts at 0x1bdc7a0
DUMMY_MFC = 0x4300                  # at DUMMY + 0x3000: "MFC stopped, queue empty", the code waits for these bits
NOP = 0x60000000

CONSTANTS = [0x191F4, 0x191FC, 0x19554, 0x1EC64, 0x1F53C, 0x1F828, 0x1FF0C, 0x1FD4C,
             0x20684, 0x20688, 0x20690, 0x2069C, 0x206A0, 0x206B0, 0x206BC]
HANDLERS = [0x123200, 0x123250, 0x123274, 0x1232B8, 0x1232C8,
            0x125BD4, 0x125C84, 0x125D90, 0x125E10, 0x125E84, 0x125F4C]     # no TOC there, but r12 is set
SHIFTS = [0x11312C, 0x113460, 0x11388C, 0x1145FC, 0x114718, 0x114934]
COMPUTED = [0x113134, 0x113468, 0x113474, 0x113898, 0x114608, 0x11471C, 0x114948, 0x114950]
PRIVILEGED = [0x1921C, 0x1ECEC, 0x1F934, 0x1FC9C, 0x1FF70, 0x20518, 0x1125B8, 0x1126F0, 0x112728, 0x11300C,
              0x1141F0, 0x114A7C, 0x11321C, 0x1134B8, 0x11346C, 0x113894, 0x114604, 0x114730, 0x114964]
STRIDES = [0x19294, 0x195F4]
NUMBERS = [(0x1136D8, 0x1136E8), (0x1140F0, 0x1140F4), (0x114168, 0x11416C)]
SECOND_BACK_END = [0x204AC, 0x204C4, 0x204F4]   # li r3,7 for the same calls. The original has roles 6 and 7 on SPU 6
DROPPED = [0x19234, 0x1923C, 0x19244,                       # segment table of the SPU: GameOS fills it
           0x113224]                                          # would overwrite DUMMY_MFC


def moved(v):
    """New address of an old SPU address, or None."""
    if OLD <= v < OLD + 8 * 0x80000:
        n = (v - OLD) >> 19
        return PLACE[n] + (v & 0x7FFFF)
    if OLD + 0x10000000 <= v < OLD + 0x10400000 and v & 0x70000 == 0x60000:
        return DUMMY + (v & 0xFFFF)
    return None


class Patch:
    def __init__(self, read):
        self.read, self.new, self.table = read, {}, []

    def word(self, va):
        return struct.unpack(">I", self.read(va, 4))[0]

    def put(self, va, new):
        assert va not in self.new, hex(va)
        self.new[va] = new

    def load(self, va, value, base):
        """Replace the instruction at va with a load of value into the same register."""
        if value not in self.table:
            self.table.append(value)
        disp = TABLE + self.table.index(value) * 4 - (f.TOC if base == 2 else f.BASE)
        self.put(va, 32 << 26 | (self.word(va) >> 21 & 31) << 21 | base << 16 | disp & 0xFFFF)

    def run(self):
        for group, base in (CONSTANTS, 2), (HANDLERS, 12):
            for va in group:
                w = self.word(va)
                assert w >> 26 == 15 and not w >> 16 & 31, hex(va)
                self.load(va, NEW + 0x100000 if va == SECOND else moved((w & 0xFFFF) << 16), base)
        for va in SHIFTS:                                       # rldicr ra,rs,19,44 -> 20,43
            w = self.word(va)
            assert w >> 26 == 30 and w & 0xFFFF == 0x9B24, (hex(va), hex(w))
            self.put(va, w & 0xFFFF0000 | 20 << 11 | (43 & 31) << 6 | 1 << 5 | 1 << 2)
        for va in COMPUTED:
            w = self.word(va)
            assert w >> 26 == 15 and w & 0xFFFF in (0x4000, 0x4004), hex(va)
            self.put(va, 25 << 26 | (w >> 16 & 31) << 21 | (w >> 21 & 31) << 16 | w & 0xFFFF | 0xE000)
        for va in PRIVILEGED:
            w = self.word(va)
            assert w >> 26 == 15 and w & 0xFFFF in (0x1006, 0x5006), hex(va)
            self.load(va, DUMMY, 2)
        for va in STRIDES:
            w = self.word(va)
            assert w >> 26 == 15 and w & 0xFFFF == 8, hex(va)
            self.put(va, w + 8)
        for sub, shift in NUMBERS:                              # (address - base) >> 19 -> (address ^ base) >> 20
            w, s = self.word(sub), self.word(shift)
            assert w >> 26 == 15 and w & 0xFFFF == 0xC000 and s & 0xFFFF == 0x6CC2, (hex(sub), hex(s))
            self.put(sub, 27 << 26 | (w >> 16 & 31) << 21 | (w >> 21 & 31) << 16 | 0xE000)
            self.put(shift, s & 0xFFFF0000 | (44 & 31) << 11 | 20 << 6 | 1 << 1)
        for va in BACK_END:
            assert self.word(va) == 0x38600005, hex(va)
            self.put(va, 0x38600001)
        for va in SECOND_BACK_END:
            assert self.word(va) == 0x38600007, hex(va)
            self.put(va, 0x38600005)
        for va in DROPPED:
            assert self.word(va) >> 26 == 62, hex(va)
            self.put(va, NOP)


def main():
    patch = Patch(h.reader(h.load(sys.argv[1])))
    patch.run()
    table = struct.pack(">%dI" % len(patch.table), *patch.table)
    assert TABLE + len(table) <= TABLE_END
    blob = bytearray(open(sys.argv[1], "rb").read())
    phoff = struct.unpack_from(">Q", blob, 0x20)[0]
    text, data = [struct.unpack_from(">IIQQ", blob, phoff + i * 0x38)[2:] for i in range(2)]
    for va, w in patch.new.items():
        struct.pack_into(">I", blob, text[0] + va - text[1], w)
    at = data[0] + TABLE - data[1]
    assert blob[at:at + len(table)] == bytes(len(table))
    blob[at:at + len(table)] = table
    open(sys.argv[2], "wb").write(blob)
    print("%d instructions changed, %d constants in the table" % (len(patch.new), len(patch.table)))


if __name__ == "__main__":
    main()
