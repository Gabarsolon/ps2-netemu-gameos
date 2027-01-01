"""Send every kernel call, hypervisor call and privileged instruction of the emulator to the port.

Usage: python kcalls.py <in.elf> <out.elf> <address of port_trap, hex>

The emulator brings its own kernel at 0..0x16000. A GameOS process has none of that, so the space 0x10000..0x15c00 is
reused: each patched instruction becomes a branch to its own stub there, and the stub enters port_trap (port/source/trap.S)
with the caller's registers saved below its red zone. The code from 0x15c00 on is still used and stays.

Stub, 10 words: open a frame, save r0 and LR, call the common part, restore them, close the frame, go back, and the
original instruction word, which tells port_trap what to do. Calls into the emulator's low memory (0x3960 to 0x3af0)
get a stub that returns instead, and so do the functions in REPLACED. Code that the port must never reach (the old start function, its page table code, the
performance counters) gets a trap instruction, so that a mistake shows its own address.
"""
import struct
import sys

import highaddr as h

START, CODE_END = 0x16000, 0x290000
STUBS, STUBS_END = 0x10000, 0x15C00
FRAME = 0x500
LOW_CALLS = (0x3960, 0x39B0, 0x3A00, 0x3A50, 0x3AA0, 0x3AF0)
# Functions of the old kernel that the rest still calls. The port answers them; the number says which one it is.
REPLACED = {0x115F00: 26, 0x16000: 1, 0x1609C: 2, 0x160FC: 3, 0x16178: 4, 0x1622C: 5, 0x16490: 6, 0x16550: 7, 0x16790: 8, 0x1637C: 9, 0x11415C: 10, 0x11810C: 12, 0x19A5C: 13, 0x12D970: 15, 0x137AF8: 16, 0x12B1C0: 17, 0x11A7D8: 22, 0x11A8C8: 22, 0x12B0B8: 18,
            0x1ECC5C: 0x20, 0x1ECB10: 0x21, 0x1ED5CC: 0x22, 0x1ED458: 0x23, 0x1EC760: 0x24, 0x1EC8D4: 0x25, 0x12BE04: 0x26,
            0x1E87D4: 0x27, 0x1E8750: 0x28, 0x1E8720: 0x29, 0x1E86F0: 0x2A, 0x1E86C0: 0x2B}   # files of the system flash
# Single instructions that only work with the old kernel: address: (old word, new word).
# Two clears of sound memory: lis r3 with the new address, then clrldi instead of the shift to 6 << 32 and 8 << 32.
FIXES = {0x1FF18: (0x38600006, 0x3C608800), 0x1FF28: (0x786307C6, 0x78630020),
         0x1FF48: (0x38600008, 0x3C608840), 0x1FF54: (0x786307C6, 0x78630020),
         0x2025C: (0x41DE0010, 0x48000010)}        # a check that a page is at its old address, 0xfffffffffffff000
# The ring of drawing data for VU1. The original also maps it at 0x90000000; here it is at 0x89000000 only.
FIXES.update({0x1F9DC: (0x64639000, 0x64638900), 0x1252B0: (0x65299000, 0x65298900), 0x125744: (0x67DE9000, 0x67DE8900),
              0x1234E0: (0x65298FFF, 0x652988FF), 0x123594: (0x67DE8FFF, 0x67DE88FF)})
# Starting the sound program is up to sound.c: here only its values are filled in.
FIXES.update({0x1FF78: (0x480F4159, 0x60000000)})
# Generated code asks for the time here, with its own value in r1, so the stub cannot put a frame there: mftb r15 instead.
FIXES.update({0x1232F4: (0x3960000C, 0x7DEC42E6), 0x1232F8: (0x44000002, 0x60000000)})
# The video decoder has no SPU yet. The emulator waits for its answer to each command (compare, bne to the load before it);
# without the branch every command counts as done at once. Videos show nothing, the rest goes on.
FIXES.update({a: (0x409EFFF8, 0x60000000) for a in (
    0x29550, 0x29600, 0x296B0, 0x29760, 0x29810, 0x298C0, 0x29920, 0x29980, 0x2DD98, 0x2DDF8, 0x2DE58, 0x2DEB8, 0x2DF18,
    0x2DF78, 0x2DFD8, 0x2E038, 0x2E070, 0x42778)})
FIXES.update({a: (0x4082FFF8, 0x60000000) for a in (0x125C0C, 0x125CBC, 0x125DC0, 0x125E40, 0x125EA4, 0x125F6C)})
# Instructions that the port carries out itself: the stub returns behind them.
SITES = {0x113134: 19, 0x113468: 20, 0x113474: 21,     # address of SPU 6 or 7 from its number
         0x195F4: 11,                       # next SPU's address while the SPU programs are copied
         0x114970: 23,                      # an SPU program's message, from the privileged interrupt mailbox
         0x49958: 24, 0x499E0: 25,          # signals for the sound program, which is no raw SPU
         0x1356B8: 14}                      # path of the disc image, just before it is opened
NEVER = ((0x16000, 0x16E74), (0x16E74, 0x18F88), (0x1183A8, 0x118850))
TRAP = 0x7FE00008
TRACE = 0x7C1CFBA6                                  # mtspr 1020: marks for a trace, privileged, nothing reads them


def kind(w):
    """True for an instruction that a GameOS process may not run, or that means something else there."""
    if w in (0x44000002, 0x44000022):
        return True
    if w >> 26 != 31 or w & 1:
        return False
    xo = w >> 1 & 0x3FF
    spr = (w >> 16 & 31) | (w >> 11 & 31) << 5
    return xo in (83, 146, 178, 402, 434, 498) or (xo == 339 and spr in (136, 22)) or (xo == 467 and spr == 22)


def branch(at, to, link=0):
    d = to - at
    assert -0x2000000 <= d < 0x2000000 and d % 4 == 0
    return 0x48000000 | (d & 0x3FFFFFC) | link


def main():
    src, dst, trap = sys.argv[1], sys.argv[2], int(sys.argv[3], 16)
    segs = h.load(src)
    read = h.reader(segs)
    blob = bytearray(open(src, "rb").read())
    phoff, = struct.unpack_from(">Q", blob, 0x20)
    first = next(p for p in (struct.unpack_from(">IIQQQQQQ", blob, phoff + i * 56) for i in range(8)) if p[0] == 1 and p[3] == 0)
    put = lambda a, words: struct.pack_into(">%dI" % len(words), blob, first[2] + a, *words)
    code = struct.unpack(">%dI" % ((CODE_END - START) // 4), read(START, CODE_END - START))

    put(STUBS, [0] * ((STUBS_END - STUBS) // 4))
    common = STUBS
    put(common, [0x7C0902A6, 0xF8010110,                                   # mfctr r0; std r0,0x110(r1)
                 0x3C000000 | trap >> 16, 0x60000000 | trap & 0xFFFF,      # r0 = port_trap
                 0x7C0903A6, 0x4E800420])                                  # mtctr r0; bctr
    at = common + 0x20

    def stub(back, word):
        nonlocal at
        here = at
        assert here + 40 <= STUBS_END, "no room for the stubs"
        put(here, [0xF8210001 | (-FRAME & 0xFFFC), 0xF8010100, 0x7C0802A6, 0xF8010108,
                   branch(here + 16, common, 1),
                   0x7C0803A6, 0xE8010100, 0x38210000 | FRAME,             # mtlr r0; ld r0,0x100(r1); addi r1,r1,FRAME
                   branch(here + 32, back) if back else 0x4E800020, word])
        at += 40
        return here

    sites = never = 0
    for i, w in enumerate(code):
        a = START + 4 * i
        if w & 0xFC1FFFFF == TRACE:
            put(a, [0x60000000])
            continue
        if not kind(w):
            continue
        if any(x <= a < y for x, y in NEVER):
            put(a, [TRAP])
            never += 1
        else:
            put(a, [branch(a, stub(a + 4, w))])
            sites += 1
    for a, n in REPLACED.items():
        put(a, [branch(a, stub(0, n))])
    for a, n in SITES.items():
        put(a, [branch(a, stub(a + 4, n))])
    for a, (old, new) in FIXES.items():
        assert code[(a - START) // 4] == old, hex(a)
        put(a, [new])
    low = {t: stub(0, t) for t in LOW_CALLS}
    calls = 0
    for i, w in enumerate(code):
        a = START + 4 * i
        if w >> 26 == 18:
            d = (w & 0x3FFFFFC) - ((w & 0x2000000) << 1)
            t = d if w & 2 else a + d
            if t in low:
                put(a, [branch(a, low[t], w & 1)])
                calls += 1
    open(dst, "wb").write(blob)
    print("%d instructions and %d low calls redirected, %d never reached, stubs %#x..%#x of %#x" % (sites, calls, never, common, at, STUBS_END))


if __name__ == "__main__":
    main()
