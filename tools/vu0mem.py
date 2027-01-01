"""Give VU0's data memory one 64 KiB page instead of 4 KiB pages that repeat.

Usage: python vu0mem.py <output of tables.py> <output.elf>

The original maps the 4 KiB four times in a row at 0x30000000, and VU1's registers (in the local store of an SPU) four
times behind it. The same memory is at 0x11004000 for the EE. A process has no pages below 64 KiB, so:

  0x9100c000   the memory, once, in a page in the unused part of the IOP window
  0x91010000   VU1's registers for VU0 code. Stays unmapped: the fault handler has to do these accesses.
  0x11004000   stays unmapped too. Handlers like those for VU1's data memory do the accesses of the EE.

Generated code makes the offset with "rlwinm rX,rY,4,17,27", which keeps 0x7ff0. Another rlwinm in front of it now clears the
two bits that select a repeat, 0x3000. 0x4000 stays and carries into the next page.
VIF0 merges its offset, always below 0x1000, with "oris rX,rY,0x3000 ; clrldi rZ,rX,32". The clrldi does nothing there
and becomes "ori rZ,rX,0xc000".
"""
import struct
import sys

import fixedaddr as f
import highaddr as h
import rebase as r

OLD, BASE = 0x30000000, 0x9100C000
VIF0 = (0x3026C, 0x3FAD4)
RLWINM, REGISTER = 0x1DD8B0, 0x122588
FOLD = (0x14B184, 0x153AB8, 0x153D38, 0x153F6C, 0x15413C, 0x1748B8, 0x188FD4, 0x1892DC, 0x1895B0, 0x18974C, 0x18A72C,
        0x18A9D8, 0x18ABD4, 0x18AE3C, 0x18B00C, 0x18B2F0)
READ, WRITE = (0x2B9A4, 0x2B9CC), (0x240C4, 0x24164)            # handlers of VU1's data memory
REGISTERED = 0x1FBAC                                            # nop after the call that registers VU0's code memory
CODE, CODE_END = 0x15C00, 0x15E00                               # unused, like the place of the handlers in rebase.py
DESCRIPTORS = 0x74F900                                          # behind the moved constants page


def addi(rd, ra, value):
    return 14 << 26 | rd << 21 | ra << 16 | value & 0xFFFF


class Patch:
    def __init__(self, read):
        self.read, self.new, self.at = read, {}, CODE

    def word(self, va):
        return struct.unpack(">I", self.read(va, 4))[0]

    def put(self, va, old, new):
        assert self.word(va) == old and va not in self.new, "%#x is %#x" % (va, self.word(va))
        self.new[va] = new

    def code(self, body):
        """Append a routine. An entry may be a function of its own address."""
        start = self.at
        for w in body:
            self.put(self.at, 0, w(self.at) if callable(w) else w)
            self.at += 4
        assert self.at <= CODE_END
        return start

    def fold(self):
        call = lambda at: r.branch(at, RLWINM, 1)
        # The mask with the hole goes first. It wraps around, and in 64-bit mode that copies the word into the upper half of
        # the register. The plain mask behind it clears the upper half.
        helper = self.code([
            0x7C0802A6, 0xF8010010, 0xF821FF81, 0xF8610070,     # mflr r0; std r0,16(r1); stdu r1,-128(r1); std r3,112(r1)
            addi(6, 0, 20), addi(7, 0, 17),                     # rlwinm rX,rY,4,20,17
            call, 0x60000000,
            0xE8610070, 0x7C641B78,                             # ld r3,112(r1); mr r4,r3
            addi(5, 0, 0), addi(6, 0, 17), addi(7, 0, 27),      # rlwinm rX,rX,0,17,27
            call, 0x60000000,
            0x38210080, 0xE8010010, 0x7C0803A6, 0x4E800020])    # addi r1,r1,128; ld r0,16(r1); mtlr r0; blr
        sites = []
        for va in range(f.START, 0x1E6500, 4):
            if self.word(va) != r.branch(va, RLWINM, 1):
                continue
            args = {}
            for at in range(va - 4, va - 56, -4):
                w = self.word(at)
                if w >> 26 == 18:
                    break
                if w >> 26 == 14 and not w >> 16 & 31:
                    args.setdefault(w >> 21 & 31, w & 0xFFFF)
            if (args.get(5), args.get(6), args.get(7)) == (4, 17, 27):
                sites.append(va)
                self.put(va, self.word(va), r.branch(va, helper, 1))
        assert tuple(sites) == FOLD, [hex(v) for v in sites]
        return len(sites)

    def vif0(self):
        n = 0
        for va in range(*VIF0, 4):
            w = self.word(va)
            if w >> 26 != 25 or w & 0xFFFF != OLD >> 16:
                continue
            reg = w >> 16 & 31
            at = va + 4
            while self.word(at) & 0xFFE0FFFF != 30 << 26 | reg << 21 | 0x20:            # clrldi rZ,rX,32
                x = self.word(at)
                assert reg not in f.written(x) and x >> 26 not in (16, 18, 19) and at - va < 16, hex(va)
                assert x >> 16 & 31 != reg and x >> 11 & 31 != reg or x >> 26 in (32, 58) and x >> 16 & 31 != reg, hex(va)
                at += 4
            self.put(va, w, w & 0xFFFF0000 | BASE >> 16)
            self.put(at, self.word(at), 24 << 26 | reg << 21 | self.word(at) & 0x1F0000 | BASE & 0xFFFF)
            n += 1
        assert n == 113
        return n

    def handlers(self):
        """Copies of VU1's handlers, with the memory of VU0. Returns the descriptors for the data segment."""
        variable = f.moved(0x3790) - f.TOC                      # holds BASE
        out = []
        for start, end in (READ, WRITE):
            body, bases, masks = [], 0, 0
            for va in range(start, end, 4):
                w = self.word(va)
                assert w >> 26 != 18 or not w & 3 and start <= f.target(va, w) < end, "leaves the handler: %#x" % va
                if w & 0xFC1FFFFF == 0xE8028D10:                # ld rX,-0x72f0(r2): address of the variable
                    w, bases = addi(w >> 21 & 31, 2, variable), bases + 1
                elif w & 0xFC00FFFF == 21 << 26 | 18 << 6 | 27 << 1:
                    w, masks = w & 0xFFFF0000 | 20 << 6 | 27 << 1, masks + 1
                body.append(w)
            assert (bases, masks) == (1, 1) and body[-1] in (0x4E800020, r.branch(end - 4, start + 0x40))
            out.append(self.code(body))
        load = lambda reg, i: addi(reg, 2, DESCRIPTORS + 16 * i - f.TOC)
        body = [addi(3, 0, 0x4000), 0x3C801100, 0x60844000,     # li r3,0x4000; lis r4,0x1100; ori r4,r4,0x4000
                load(5, 0), load(6, 1), lambda at: r.branch(at, REGISTER, 1), 0x60000000,
                self.word(REGISTERED + 4), lambda at: r.branch(at, REGISTERED + 8)]
        assert self.word(REGISTERED - 4) == r.branch(REGISTERED - 4, REGISTER, 1)
        self.put(REGISTERED + 4, self.word(REGISTERED + 4), r.branch(REGISTERED + 4, self.code(body)))
        return struct.pack(">4Q", out[0], f.TOC, out[1], f.TOC)


def main():
    patch = Patch(h.reader(h.load(sys.argv[1])))
    print("%d emitters, %d merges in VIF0" % (patch.fold(), patch.vif0()))
    descriptors = patch.handlers()
    blob = bytearray(open(sys.argv[1], "rb").read())
    phoff = struct.unpack_from(">Q", blob, 0x20)[0]
    text, data = [struct.unpack_from(">IIQQ", blob, phoff + i * 0x38)[2:] for i in range(2)]
    for va, w in patch.new.items():
        struct.pack_into(">I", blob, text[0] + va - text[1], w)
    for va, old, new in ((f.moved(0x3790), struct.pack(">Q", OLD), struct.pack(">Q", BASE)),
                         (DESCRIPTORS, bytes(len(descriptors)), descriptors)):
        at = data[0] + va - data[1]
        assert blob[at:at + len(old)] == old, hex(va)
        blob[at:at + len(old)] = new
    open(sys.argv[2], "wb").write(blob)
    print("%d words changed, %d of them new code" % (len(patch.new), (patch.at - CODE) // 4))


if __name__ == "__main__":
    main()
