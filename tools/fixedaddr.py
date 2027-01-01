"""Find a base register for each load and store that ps2_netemu does at a fixed address.

Usage: python fixedaddr.py <decrypted ps2_netemu.elf> [class]

The emulator keeps its state in the last 32 KiB below zero and constants at 0x3000..0x38ff, and reaches both without a
base register. A GameOS process can map neither. moved() gives their new place, in the unused space behind the
emulator's data. An access keeps its size there and only needs a base register:
  toc     r2 holds the TOC, which is close enough
  r12     generated code or a stub it enters, before anything else uses r12. r12 has to leave the recompilers'
          register pools and hold BASE for good. BASE ends in 0000 because the recompilers take the low 16 bits of a
          pointer as the displacement
  restore a stub restores registers after C code. One "lis r12" before it is enough, and there is room for it because
          the stub no longer has to load r12
  null    below 0x1000: the crash after a failed check of a null pointer. Leave it alone
  hand    neither register is known to be usable: look at the code
Also counts addresses built with li and then used by a load or store. There li becomes addi with the same base.
Give a class to list its sites. This follows branches, not jump tables: "guessed" counts the sites it reached only
by assuming the state from the surrounding function. Check a site in the disassembly before patching.
"""
import bisect
import collections
import struct
import sys

import highaddr as h

TOC = 0x751280
BASE = 0x750000                 # 0x74e930..0x800000 is unused
START, END = h.KERNEL_END, h.CODE_END
NORETURN = {0x111A7C}
TOC_SLOTS = (0x3008, 0x37B0)    # fixed addresses that hold the TOC
SET_BASE = 0x3D800000 | BASE >> 16                      # lis r12
ASM = range(0x186780, 0x187C48)  # hand-written: keeps r12 in the stack frame, at 0x68(r1)
STACKED_R12 = 0xE9810068
SAVED_R12 = (-0x6680, -0x6B90, -0x67D8)
STORES = {36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55, 62}
X_RA = {28, 60, 124, 284, 316, 412, 444, 476, 24, 27, 536, 539, 792, 794, 824, 826, 827, 26, 58, 922, 954, 986}
X_NONE = {0, 32, 4, 68, 598, 854, 982, 86, 54, 278, 246, 1014, 144, 467, 178, 146, 306, 434, 498}
X_STORE = {151, 183, 215, 247, 407, 439, 149, 181, 662, 918, 150, 214, 663, 695, 727, 759, 983,
           135, 167, 199, 231, 487}
X_VECTOR = {7, 39, 71, 103, 359, 6, 38, 535, 567, 599, 631}


def written(w):
    """The general registers an instruction changes."""
    op, d, a = w >> 26, w >> 21 & 31, w >> 16 & 31
    if op in (7, 8, 12, 13, 14, 15, 32, 34, 40, 42):
        return (d,)
    if op in (33, 35, 41, 43):
        return d, a
    if op == 46:
        return tuple(range(d, 32))
    if op == 58:
        return (d, a) if w & 3 == 1 else (d,)
    if op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 30, 37, 39, 45, 49, 51, 53, 55):
        return (a,)
    if op == 62:
        return (a,) if w & 3 == 1 else ()
    if op == 31:
        xo = w >> 1 & 0x3FF
        if xo in X_RA or xo >> 1 == 413:
            return (a,)
        if xo in X_NONE or xo in X_STORE or xo in X_VECTOR:
            return (a,) if xo in (183, 247, 439, 181, 695, 759, 567, 631) else ()
        return (d,)
    return ()


def fixed(w):
    op = w >> 26
    if (32 <= op <= 55 or op in (58, 62)) and w >> 16 & 31 == 0:
        return h.s16(w & (0xFFFC if op in (58, 62) else 0xFFFF))
    return None


def moved(disp):
    """The new address of a fixed address, or None if it stays."""
    if -0x8000 <= disp < 0:
        return BASE + 0x8000 + disp
    if 0x3000 <= disp < 0x3900:
        return BASE - 0x1000 + disp - 0x3000
    return None


def slot(w):
    """The original fixed address of an ld, whether it has been moved or not."""
    if w >> 26 != 58:
        return None
    base = {0: 0, 2: TOC, 12: BASE}.get(w >> 16 & 31)
    if not base:
        return fixed(w)
    at = base + h.s16(w & 0xFFFC)
    if BASE <= at < BASE + 0x8000:
        return at - BASE - 0x8000
    return at - BASE + 0x4000 if BASE - 0x1000 <= at < BASE - 0x700 else None


def target(at, w):
    if w >> 26 == 18:
        off = (w & 0x3FFFFFC) - (0x4000000 if w & 0x2000000 else 0)
    else:
        off = h.s16(w & 0xFFFC)
    return off if w & 2 else at + off


# Generated code jumps to these as well, but they do not show it: they save r1 too late to be seen, or never.
ENTERED = {0x187500, 0x1875A0, 0x1232F0}
# The recompilers of VU0 and VIF hand out the addresses of these. Neither r2 nor r12 is certain there, so they set r12
# themselves. That is right for every caller: C code may lose r12, and in generated code it has this value anyway.
UNCERTAIN = {0x186AC0, 0x186B10, 0x186B60, 0x186B70, 0x186E64, 0x186FAC}


class Code:
    def __init__(self, segs, words=None, opd=None):
        self.read = h.reader(segs)
        self.word = words or struct.unpack(">%dI" % ((END - START) // 4), self.read(START, END - START))
        self.opd = opd or self.descriptors(segs)
        self.opd_set = set(self.opd)
        self.islands = set()    # addresses that get BASE into r12 first, through a detour
        self.fresh = []         # addresses reached for the first time
        self.seeds = []         # where flow() started, to repeat it on a patched image
        self.state = {}         # address -> (r2 is the TOC, r12 is BASE)

    @staticmethod
    def descriptors(segs):
        """Code addresses from the function descriptors."""
        opd = set()
        for base, data, _x in segs:
            for i in range(0, len(data) - 15, 8):
                code, toc = struct.unpack(">QQ", data[i:i + 16])
                if toc == TOC and START <= code < END and code % 4 == 0:
                    opd.add(code)
        return sorted(opd)

    def at(self, va):
        return self.word[(va - START) // 4]

    def generated(self, va):
        """True if code at va starts with the registers of generated code: it saves r2 or r1 at a fixed address, or
        loads its own stack or TOC."""
        if va in ENTERED:
            return True
        for i in range(24):
            if not START <= va + i * 4 < END:
                return False
            w = self.at(va + i * 4)
            disp, d = fixed(w), w >> 21 & 31
            if disp is not None and d in (1, 2) and w >> 26 in (58, 62):
                return True
            if 2 in written(w) or w >> 26 == 19 and w >> 1 & 0x3FF == 16:
                return False
        return False

    def flow(self, entry, state):
        self.seeds.append((entry, state))
        work = [(entry, state)]
        while work:
            va, (toc, base) = work.pop()
            while START <= va < END:
                old = self.state.get(va)
                if old is not None:
                    toc, base = toc and old[0], base and old[1]
                    if (toc, base) == old:
                        break
                else:
                    self.fresh.append(va)
                self.state[va] = (toc, base)
                base = base or va in self.islands
                w = self.at(va)
                op, disp = w >> 26, slot(w)
                if op == 18:
                    to = target(va, w)
                    if w & 1:
                        if to in NORETURN:
                            break
                        if to not in self.opd_set:      # hand-written helper: may change r2 as well
                            work.append((to, (toc, base)))
                            toc = False
                        base = False
                    else:
                        work.append((to, (toc, base)))
                        break
                elif op == 16:
                    work.append((target(va, w), (toc, base)))
                elif op == 19 and w >> 1 & 0x3FF in (16, 528):
                    if w & 1:
                        base = False
                    elif w >> 21 & 0x14 == 0x14:
                        break
                elif op == 0:
                    break
                for r in written(w):
                    if r == 2:
                        toc = op == 58 and (disp in TOC_SLOTS or w & 0x1FFFFC == 0x10028)
                    if r == 12:
                        base = op == 58 and disp in SAVED_R12 or w == SET_BASE or w == STACKED_R12 and va in ASM
                va += 4

    def run(self):
        for va in self.opd:
            gen = self.generated(va)
            self.flow(va, (not gen, gen))
        sites = [START + i * 4 for i, w in enumerate(self.word) if fixed(w) is not None]
        guessed = set()
        for va in sites:
            if va in self.state:
                continue
            start = va
            while start - 4 >= START and start - 4 not in self.state:
                w = self.at(start - 4)
                if w >> 26 == 18 and not w & 1 or w in (0x4E800020, 0x4E800420, 0):
                    break
                start -= 4
            while self.at(start) == 0x60000000:
                start += 4
            self.fresh = []
            owner = self.opd[max(bisect.bisect_right(self.opd, start) - 1, 0)]
            gen = self.generated(start) or self.generated(owner)
            self.flow(start, (not gen and start not in UNCERTAIN, gen))
            guessed.update(self.fresh)
        return sites, guessed


def restores(code, hand):
    """Runs of loads after C code that include r12."""
    out, runs = set(), []
    for va in hand:
        if runs and va - runs[-1][-1] <= 24:
            runs[-1].append(va)
        else:
            runs.append([va])
    for run in runs:
        loads = [code.at(va) for va in run]
        if all(w >> 26 == 58 for w in loads) and any(w >> 21 & 31 == 12 and fixed(w) in SAVED_R12 for w in loads):
            out.update(run)
    return out


IO_BUFFER = {-0x2000, -0x1FF0, -0x1FE8}     # the value of a hardware register access: too odd to mean anything else


def built(code):
    """(address of li, value) where the result is the whole address of a later access in the same block."""
    out = []
    for i, w in enumerate(code.word):
        if w >> 26 != 14 or w >> 16 & 31:
            continue
        reg, value = w >> 21 & 31, h.s16(w & 0xFFFF)
        if value >= -0x1000 and (value < 0 or moved(value) is None):
            continue
        if value in IO_BUFFER:
            out.append((START + i * 4, value))
            continue
        for v in code.word[i + 1:i + 40]:
            op, a, b, xo = v >> 26, v >> 16 & 31, v >> 11 & 31, v >> 1 & 0x3FF
            memory = xo in X_STORE or xo in X_VECTOR or xo in (20, 84, 21, 23, 53, 55, 87, 119, 279, 343, 341, 534, 790)
            if op == 31 and memory and a == 0 and b == reg or \
                    reg and (32 <= op <= 55 or op in (58, 62)) and a == reg and value < 0:
                out.append((START + i * 4, value))
                break
            if reg in written(v) or op in (16, 18, 19):
                break
    return out


def classify(code, sites):
    groups = collections.defaultdict(list)
    for va in sites:
        disp = fixed(code.at(va))
        toc, base = code.state.get(va, (False, False))
        kind = "null" if moved(disp) is None else "toc" if toc else "r12" if base or va in code.islands else "hand"
        groups[kind].append((va, disp))
    back = restores(code, [va for va, _ in groups["hand"]])
    groups["restore"] = [x for x in groups["hand"] if x[0] in back]
    groups["hand"] = [x for x in groups["hand"] if x[0] not in back]
    return groups


def main():
    code = Code(h.load(sys.argv[1]))
    sites, guessed = code.run()
    groups = classify(code, sites)
    groups["li"] = built(code)
    print("%d fixed accesses from %#x to %#x" % (len(sites), START, END))
    for kind in ("toc", "r12", "restore", "null", "hand"):
        print("%-8s %5d, guessed %d" % (kind, len(groups[kind]), sum(v in guessed for v, _ in groups[kind])))
    print("addresses built with li: %d" % len(groups["li"]))
    if len(sys.argv) > 2:
        for va, disp in groups[sys.argv[2]]:
            print("%#x %#x" % (va, disp))


if __name__ == "__main__":
    main()
