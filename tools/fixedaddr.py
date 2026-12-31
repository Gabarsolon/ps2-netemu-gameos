"""Find a base register for each load and store that ps2_netemu does at a fixed address.

Usage: python fixedaddr.py <decrypted ps2_netemu.elf> [class]

The emulator keeps its state in the last 32 KiB below zero and in the first 32 KiB of memory, and reaches it
without a base register. A GameOS process can map neither. If both move to NEW_ZERO, in the unused space behind
the emulator's data, an access keeps its size and only needs a base register:
  toc     r2 holds the TOC there, and the new displacement fits
  r12     generated code or a stub it enters, before anything else uses r12. r12 has to leave the recompilers'
          register pools and hold NEW_ZERO for good
  restore a stub restores registers after C code. One "addi r12,r2,x" before it is enough, and there is room for it
          because the stub no longer has to load r12
  null    address 0 itself: a deliberate crash in a failed check. Leave it alone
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
NEW_ZERO = 0x758000             # new home of address 0; 0x74e930..0x800000 is unused
START, END = h.KERNEL_END, h.CODE_END
NORETURN = {0x111A7C}
TOC_SLOTS = (0x3008, 0x37B0)    # fixed addresses that hold the TOC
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


def target(at, w):
    if w >> 26 == 18:
        off = (w & 0x3FFFFFC) - (0x4000000 if w & 0x2000000 else 0)
    else:
        off = h.s16(w & 0xFFFC)
    return off if w & 2 else at + off


class Code:
    def __init__(self, segs):
        self.read = h.reader(segs)
        self.word = struct.unpack(">%dI" % ((END - START) // 4), self.read(START, END - START))
        opd = set()
        for base, data, _x in segs:
            for i in range(0, len(data) - 15, 8):
                code, toc = struct.unpack(">QQ", data[i:i + 16])
                if toc == TOC and START <= code < END and code % 4 == 0:
                    opd.add(code)
        self.opd = sorted(opd)
        self.state = {}         # address -> (r2 is the TOC, r12 is NEW_ZERO)

    def at(self, va):
        return self.word[(va - START) // 4]

    def generated(self, va):
        """True if code at va starts with the registers of generated code: it saves r2 or r1 at a fixed address, or
        loads its own stack or TOC."""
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
        work = [(entry, state)]
        while work:
            va, (toc, base) = work.pop()
            while START <= va < END:
                old = self.state.get(va)
                if old is not None:
                    toc, base = toc and old[0], base and old[1]
                    if (toc, base) == old:
                        break
                self.state[va] = (toc, base)
                w = self.at(va)
                op, disp = w >> 26, fixed(w)
                if op == 18:
                    to = target(va, w)
                    if w & 1:
                        if to in NORETURN:
                            break
                        if to not in self.opd_set:
                            work.append((to, (toc, base)))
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
                        base = op == 58 and disp in SAVED_R12
                va += 4

    def run(self):
        self.opd_set = set(self.opd)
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
            before = set(self.state)
            owner = self.opd[max(bisect.bisect_right(self.opd, start) - 1, 0)]
            gen = self.generated(start) or self.generated(owner)
            self.flow(start, (not gen, gen))
            guessed |= set(self.state) - before
        return sites, guessed


def restores(code, hand):
    """Runs of loads after C code that include r12, with the TOC still in r2 shortly before."""
    out, runs = set(), []
    for va in hand:
        if runs and va - runs[-1][-1] <= 24:
            runs[-1].append(va)
        else:
            runs.append([va])
    for run in runs:
        loads = [code.at(va) for va in run]
        if all(w >> 26 == 58 for w in loads) and any(w >> 21 & 31 == 12 and fixed(w) in SAVED_R12 for w in loads) \
                and any(code.state.get(run[0] - i * 4, (False,))[0] for i in range(1, 4)):
            out.update(run)
    return out


def built(code):
    """(address of li, value) where the result is the whole address of a later access in the same block."""
    for i, w in enumerate(code.word):
        if w >> 26 != 14 or w >> 16 & 31:
            continue
        reg, value = w >> 21 & 31, h.s16(w & 0xFFFF)
        for v in code.word[i + 1:i + 40]:
            op, a, b, xo = v >> 26, v >> 16 & 31, v >> 11 & 31, v >> 1 & 0x3FF
            memory = xo in X_STORE or xo in X_VECTOR or xo in (20, 84, 21, 23, 53, 55, 87, 119, 279, 343, 341, 534, 790)
            if op == 31 and memory and a == 0 and b == reg or \
                    reg and (32 <= op <= 55 or op in (58, 62)) and a == reg and value < 0:
                yield START + i * 4, value
                break
            if reg in written(v) or op in (16, 18, 19):
                break


def main():
    code = Code(h.load(sys.argv[1]))
    sites, guessed = code.run()
    groups = collections.defaultdict(list)
    for va in sites:
        disp = fixed(code.at(va))
        toc, base = code.state.get(va, (False, False))
        kind = "null" if disp == 0 else "toc" if toc and -0x8000 <= disp + NEW_ZERO - TOC < 0x8000 else \
            "r12" if base else "hand"
        groups[kind].append((va, disp))
    back = restores(code, [va for va, _ in groups["hand"]])
    groups["restore"] = [x for x in groups["hand"] if x[0] in back]
    groups["hand"] = [x for x in groups["hand"] if x[0] not in back]
    groups["li"] = [x for x in built(code) if x[1] < -0x1000 or 0x3000 <= x[1] < 0x3900]
    print("%d fixed accesses from %#x to %#x" % (len(sites), START, END))
    for kind in ("toc", "r12", "restore", "null", "hand"):
        print("%-8s %5d, guessed %d" % (kind, len(groups[kind]), sum(v in guessed for v, _ in groups[kind])))
    print("addresses built with li: %d" % len(groups["li"]))
    if len(sys.argv) > 2:
        for va, disp in groups[sys.argv[2]]:
            print("%#x %#x" % (va, disp))


if __name__ == "__main__":
    main()
