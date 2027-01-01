"""Move the PS2 address spaces below 4 GiB, in code and in what the recompiler emits.

Usage: python ps2window.py <output of rebase.py> <output.elf>

  EE    0x2_00000000 + address   ->  0x40000000 + (address & 0x7fffffff)
  IOP   0x4_00000000 + address   ->  0x80000000 + (address & 0x1fffffff)    in the unused part of the EE window
  SPU2  0x6_00000000 + offset    ->  0x88000000 + offset
  sound 0x8_00000000 + offset    ->  0x88400000 + offset

The emulator makes a base with "li rX,2; sldi rX,rX,32". Shifting by 29 gives the new one, and 4 becomes the IOP's.
The clrldi in front of the access then clears more bits, and "or" becomes "add" because the bits can overlap.
"""
import struct
import sys

import fixedaddr as f
import highaddr as h
import rebase as r

EE, IOP, SPU2, SOUND = 0x40000000, 0x80000000, 0x88000000, 0x88400000
KEEP = {2: 33, 4: 35}                   # first bit kept by the new clrldi
SCRATCHPAD = 36                         # the same for an offset into the scratchpad
DEFINED = {0x47418: 0x473D0}            # definitions that are not the closest one in address order
FIRST = 0x1C400                         # below: boot code that maps memory for the LPAR
# Not addresses, although they look alike: command words {number, address} and flags.
COMMANDS = {0x23B38: "command 2", 0x23AF0: "command 4"}
SKIP = {0x1FF18: "maps memory through the emulator's kernel"}
CLRLDI, RLWINM_CALL = 0x1DE170, 0x1DD8B0
# The EE base also sits in a variable at 0x260a7a8, which 0x171c34 sets. These make the address that is added to it, when it
# can be 0x80000000 or more. The other places that load it only use smaller addresses.
BASE_IN_MEMORY = (0x14858C, 0x1486B4, 0x17F240, 0x180318, 0x18035C, 0x1803A0, 0x1803E4, 0x180428, 0x18046C, 0x1804B0,
                  0x180508, 0x180574, 0x1805B4, 0x1806FC, 0x18086C, 0x1808DC, 0x18091C, 0x1809B8)
ALIGNED = (0x15BE60, 0x15EDD4, 0x15EFE4, 0x15F20C, 0x15FD30, 0x15FF3C, 0x160258, 0x16053C)


def clrldi(ra, rs, bit):
    return 30 << 26 | rs << 21 | ra << 16 | (bit & 31) << 6 | (bit >> 5) << 5


def add(rd, ra, rb, dot=0):
    return 31 << 26 | rd << 21 | ra << 16 | rb << 11 | 266 << 1 | dot


def sldi(ra, rs, sh):
    me = 63 - sh
    return 30 << 26 | rs << 21 | ra << 16 | (sh & 31) << 11 | (me & 31) << 6 | (me >> 5) << 5 | 1 << 2 | (sh >> 5) << 1


def is_clrldi32(w):
    return w >> 26 == 30 and w & 0xFFFF == 0x0020


class Patch:
    def __init__(self, segs, functions):
        self.old = f.Code(segs, None, functions)
        self.functions = functions
        self.word, self.island, self.count, self.log = {}, [], {}, []
        self.used = set()
        self.read = read = h.reader(segs)
        self.free = r.ISLANDS
        while struct.unpack(">I", read(self.free, 4))[0]:
            self.free += 4

    def at(self, va):
        return self.word.get(va, self.old.at(va))

    def add(self, what):
        self.count[what] = self.count.get(what, 0) + 1

    def put(self, va, new, old=None):
        assert old is None or self.old.at(va) == old, "%#x is %08x" % (va, self.old.at(va))
        assert self.word.get(va, new) == new, "two different patches at %#x" % va
        self.word[va] = new

    def detour(self, va, body):
        if va in self.word:
            return
        at = self.free + len(self.island) * 4
        self.word[va] = r.branch(va, at)
        self.island += body + [r.branch(at + len(body) * 4, va + 4)]
        assert self.free + len(self.island) * 4 <= r.ISLANDS_END

    def owner(self, va):
        import bisect
        return self.functions[bisect.bisect_right(self.functions, va) - 1]

    def definition(self, reg, va):
        """Closest instruction before va, in address order, that writes reg."""
        for at in range(va - 4, va - 0x400, -4):
            w = self.old.at(at)
            if reg in f.written(w) and w >> 26 != 18:
                return at
        return None

    def clear(self, reg, va, bit, base=None):
        """Make sure reg holds only the address bits of its window at va. With base, va is "or" or "add" of the two and
        may be replaced as a whole. Returns True if that was done."""
        at = DEFINED.get(va) or self.definition(reg, va)
        if at is None:
            self.log.append("?? no definition of r%d for %#x" % (reg, va))
            return
        w = self.old.at(at)
        op, xo = w >> 26, w >> 1 & 0x3FF
        if op == 30 and w >> 2 & 7 == 0:                                # rldicl: keep the shift
            if (w >> 6 & 31 | w & 32) < bit:
                self.put(at, w & ~0x7E0 | (bit & 31) << 6 | (bit >> 5) << 5)
                self.add("clrldi changed")
        elif base is not None and (op in (32, 58) or op == 31 and xo in (23, 534, 986)) and self.at_site(va, reg, bit, base):
            return True                                                 # reg keeps its value for other uses
        elif op == 31 and xo == 986:                                    # extsw
            self.put(at, clrldi(w >> 16 & 31, w >> 21 & 31, bit))
            self.add("extsw to clrldi")
        elif op in (32, 58) or op == 30 and w >> 2 & 7 == 1 or op == 31 and xo in (23, 534) or op == 31 and xo == 444 and w >> 21 & 31 != w >> 11 & 31:
            if op != 31 or xo != 444:
                self.detour(at, [w, clrldi(reg, reg, bit)])
                self.add("load followed by clrldi")
        elif op == 21 and (w >> 6 & 31) <= (w >> 1 & 31) and (w >> 6 & 31) >= bit - 32:
            pass                                                        # rlwinm: already small enough
        elif op == 31 and xo == 28:
            self.log.append("and: assumed small at %#x for %#x" % (at, va))
        else:
            self.log.append("?? %#x %08x defines r%d for %#x" % (at, w, reg, va))

    def at_site(self, va, reg, bit, base):
        rd = self.old.at(va) >> (16 if self.old.at(va) >> 1 & 0x3FF == 444 else 21) & 31
        if rd == base:
            return False
        if va not in self.word:
            self.detour(va, [clrldi(rd, reg, bit), add(rd, rd, base, self.old.at(va) & 1)])
            self.add("cleared at the access")
        return True

    def strip(self):
        """The IOP code takes the base off again by adding -4 << 32, made with li rX,-1; clrrdi rX,rX,34."""
        for i, w in enumerate(self.old.word):
            va = f.START + i * 4
            if w >> 26 != 30 or w & 0xFFFF != 0x0744 or not 0xB2000 <= va < 0xB9000:
                continue
            reg, li = w >> 21 & 31, self.definition(w >> 21 & 31, va)
            assert w >> 16 & 31 == reg
            self.put(li, 0x3C008000 | reg << 21, 0x3800FFFF | reg << 21)
            self.put(va, 0x60000000)
            self.add("IOP base taken off")

    def bases(self):
        """Follow each base through its block."""
        W = self.old.word
        for i, w in enumerate(W):
            va = f.START + i * 4
            if va < FIRST or w >> 26 != 30 or va in self.word:
                continue
            kind, sh, mb = w >> 2 & 7, w >> 11 & 31 | (w & 2) << 4, w >> 6 & 31 | w & 32
            if sh != 32 or not (kind == 1 and mb == 31 or kind == 2 and mb == 0):
                continue
            src, reg = w >> 21 & 31, w >> 16 & 31
            li = self.definition(src, va)
            if li is None:
                continue
            number = W[(li - f.START) // 4]
            if number >> 16 != 0x3800 | src << 5 or number & 0xFFFF not in (2, 4, 6, 8):
                continue
            number &= 0xFFFF
            fn = self.owner(va)
            if fn in COMMANDS and self.is_command(va, reg) or fn in SKIP:
                self.add("left alone: " + (COMMANDS.get(fn) or SKIP[fn]))
                continue
            if number in KEEP:
                self.put(va, sldi(reg, src, 29))
                self.add("base EE" if number == 2 else "base IOP")
                self.follow(va, reg, number)
            else:
                assert src == reg, hex(va)
                self.put(li, 0x38000000 | src << 21 | (SPU2 if number == 6 else SOUND) >> 22)
                self.put(va, sldi(reg, src, 22))
                self.add("base SPU2" if number == 6 else "base sound")

    def is_command(self, va, reg):
        """The value, with or without an address or-ed in, goes to the command field at 0x6f0."""
        regs = {reg}
        for at in range(va + 4, va + 0x20, 4):
            w = self.old.at(at)
            if w >> 26 == 31 and w >> 1 & 0x3FF == 444 and {w >> 21 & 31, w >> 11 & 31} & regs:
                regs.add(w >> 16 & 31)
            if w >> 26 == 62 and w & 0xFFFC == 0x6F0 and w >> 21 & 31 in regs:
                return True
        return False

    def follow(self, va, reg, number):
        """Visit every instruction that can see the base, along all branches."""
        bit, todo, done = KEEP[number], [(va + 4, frozenset({reg}))], set()
        self.pad = set()                                                # registers with the scratchpad's base
        while todo:
            at, regs = todo.pop()
            while regs and (at, regs) not in done and f.START <= at < f.END:
                done.add((at, regs))
                w = self.old.at(at)
                op, xo = w >> 26, w >> 1 & 0x3FF
                if w >> 26 == 18 and not w & 1:
                    at = f.target(at, w)
                    if not (r.ISLANDS <= at < r.ISLANDS_END):
                        continue
                    at += 4                         # a detour of rebase.py: goes back behind the branch
                    while self.read_word(at) >> 26 != 18:
                        at += 4
                    at = f.target(at, self.read_word(at))
                    continue
                if w in (0x4E800020, 0x4E800420) or op == 0:
                    break
                if op == 16 and not w & 1:
                    todo.append((f.target(at, w), regs))
                regs = self.use(at, w, regs, bit)
                if (op == 18 or op == 19 and xo in (16, 528)) and w & 1:
                    regs = frozenset(x for x in regs if x > 12)
                at += 4

    def use(self, at, w, regs, bit):
        """Patch one instruction that may use a base. Returns the registers that hold a base after it."""
        op, d, a, b, xo = w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 1 & 0x3FF
        once = at not in self.used
        count = sum(self.count.values())
        if once and op == 25 and d in regs and w & 0x4000:              # scratchpad: 0x4000 + 0x7000 = 0xb000
            assert w & 0xFFFF == 0x7000
            self.put(at, w & 0x03FF0000 | 27 << 26 | 0xF000)
            self.pad.add(a)
            self.add("scratchpad base")
        elif once and op == 31 and xo == 444 and d != b and (d in regs) != (b in regs):
            base, other = (d, b) if d in regs else (b, d)
            if not self.clear(other, at, SCRATCHPAD if base in self.pad else bit, base):
                self.put(at, add(a, d, b, w & 1))
            self.add("or to add")
        elif once and op == 31 and xo == 266 and (a in regs) != (b in regs):
            base, other = (a, b) if a in regs else (b, a)
            self.clear(other, at, SCRATCHPAD if base in self.pad else bit, base)
            self.add("add")
        elif once and op == 31 and a and (a in regs) != (b in regs) and \
                (xo in f.X_STORE or xo in f.X_VECTOR or xo in (20, 84, 21, 23, 53, 55, 87, 119, 246, 278, 279, 343,
                                                              341, 532, 534, 790)):
            base, other = (a, b) if a in regs else (b, a)
            self.clear(other, at, SCRATCHPAD if base in self.pad else bit)
            self.add("indexed access")
        if sum(self.count.values()) != count:
            self.used.add(at)
        left = set(regs) - set(f.written(w))
        if op in (24, 25) and d in regs or op == 31 and xo == 444 and d == b and d in regs or op == 14 and a in regs:
            left.add(d if op == 14 else a)                              # still a base: constant added, or a copy
        return frozenset(left)

    def read_word(self, va):
        return struct.unpack(">I", self.read(va, 4))[0]

    def emitted(self):
        """The clrldi and rlwinm that the recompiler emits in front of an access."""
        for i, w in enumerate(self.old.word):
            va = f.START + i * 4
            if w >> 26 != 18 or w & 3 != 1:
                continue
            to, fn = f.target(va, w), self.owner(va)
            if to == CLRLDI and fn != 0x15B574:
                li = self.definition(6, va)
                if self.old.at(li) == 0x38C00020:
                    self.put(li, 0x38C00021)
                    self.add("emitted clrldi")
            if to == RLWINM_CALL and fn in ALIGNED:
                li, last = self.definition(6, va), self.definition(7, va)
                if self.old.at(li) == 0x38C00000 and self.old.at(last) in (0x38E0001D, 0x38E0001C):
                    self.put(li, 0x38C00001)
                    self.add("emitted rlwinm")

    def written_back(self):
        """DMA addresses that go back from pointers to the variables of the DMA registers without a mask."""
        self.detour(0x40864, [0x6C00C000, self.old.at(0x40864)])            # xoris r0,r0,0xc000: 0xb... to 0x7...
        self.detour(0x40870, [0x3C84C000, self.old.at(0x40870)])            # addis r4,r4,-0x4000
        self.detour(0x40874, [0x3CC6C000, self.old.at(0x40874)])            # addis r6,r6,-0x4000

    def registers(self):
        """Hardware accesses. r15 has 31 address bits here, and the handlers want 0xb... for the kernel's view."""
        view = lambda rd: 21 << 26 | 15 << 21 | rd << 16 | 2 << 11          # rlwinm rd,r15,2,0,0: bit 29 to bit 31
        orr = lambda ra, rs, rb: 31 << 26 | rs << 21 | ra << 16 | rb << 11 | 444 << 1
        COPY, NOP = 0x61E30000, 0x60000000                                  # ori r3,r15,0
        for va in range(0x4C000, 0x4C378, 4):
            if self.old.at(va) != COPY or va in self.word:
                continue
            second = next(at for at in range(va + 4, va + 12, 4) if self.old.at(at) in (COPY, NOP))
            self.put(va, view(3))
            self.put(second, orr(3, 15, 3))
            self.add("register stub")
        self.put(0x2ECD0, view(3), COPY)
        self.put(0x2ECD4, orr(3, 15, 3), 0x78630020)
        self.detour(0x4BDAC, [view(0), orr(0, 15, 0)])
        self.put(0x4BE1C, orr(3, 6, 6), 0x79E30020)
        # r15 + EE base has to be the transfer buffer, formerly at -0x2000
        self.put(0x4BE20, 0x3C800000 | (EE - f.BASE) >> 16, 0x38800002)
        assert (EE - f.BASE - 0x8000) & 0xFFFF == 0x8000
        self.put(0x4BE28, 0x38848000)                                       # addi r4,r4,-0x8000

    def buffers(self):
        """Accesses to the moved areas with a small index, which fixedaddr.py does not see."""
        place = f.moved(-0x1FF0)
        for va in (0x4C1E4, 0x4C268, 0x4C2EC, 0x4C370, 0x29514):
            w = self.old.at(va)
            assert w >> 16 & 31 == 9 and h.s16(w & 0xFFFC) == -0x1FF0
            self.detour(va, [0x3D290000 | place >> 16, w & 0xFFFF0003 | place & 0xFFFC])    # addis r9,r9,hi
            self.add("indexed buffer access")
        # Checksum of a 64-byte block of PS2 code. r15 keeps all 32 bits: it names the block if the code has changed.
        assert self.old.at(0x1867E8) == add(11, 15, 0)
        self.detour(0x1867E8, [clrldi(11, 15, 33), add(11, 11, 0)])
        place = f.moved(-0x7E78)
        self.detour(0x1867D4, [0x3C210000 | place >> 16, 0xE8410000 | place & 0xFFFC])
        self.put(0x1867E0, 0xF8410000 | place & 0xFFFC, 0xF8418188)
        self.add("indexed buffer access")


def main():
    segs = h.load(sys.argv[1])
    patch = Patch(segs, f.Code.descriptors(segs))
    patch.registers()
    patch.buffers()
    patch.strip()
    patch.written_back()
    patch.bases()
    patch.emitted()
    for va in BASE_IN_MEMORY:
        w = patch.old.at(va)
        assert w & 0xFC00FFFF == 0x78000020, hex(va)                    # clrldi rX,rY,32
        patch.put(va, w & ~0x7E0 | 1 << 6 | 1 << 5)
        patch.add("base from a variable")
    for what, n in sorted(patch.count.items()):
        print("%5d %s" % (n, what))
    for line in patch.log:
        print(line)
    blob = bytearray(open(sys.argv[1], "rb").read())
    phoff = struct.unpack_from(">Q", blob, 0x20)[0]
    text, data = [struct.unpack_from(">IIQQ", blob, phoff + i * 0x38)[2:] for i in range(2)]
    for va, w in patch.word.items():
        struct.pack_into(">I", blob, text[0] + va - text[1], w)
    struct.pack_into(">%dI" % len(patch.island), blob, text[0] + patch.free - text[1], *patch.island)
    for at, old, new in ((0x3780, 2 << 32, EE), (0x3788, 0x220000000, EE + 0x20000000)):
        where = data[0] + f.moved(at) - data[1]
        assert struct.unpack_from(">Q", blob, where)[0] == old
        struct.pack_into(">Q", blob, where, new)
    open(sys.argv[2], "wb").write(blob)
    print("%d words changed, %d in detours, %d free" % (len(patch.word), len(patch.island), (
        r.ISLANDS_END - patch.free) // 4 - len(patch.island)))


if __name__ == "__main__":
    main()
