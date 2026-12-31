"""Run the original and the patched code side by side and report where they differ in more than the moved addresses.

Usage: python lockstep.py <original.elf> <patched.elf> [paths per entry] [first-last]

The last argument leaves out a range of addresses. VIF0 (3026c-3fad4) is one function of 60 KiB and takes minutes.

Not an emulator: branches are taken at random (the same way on both sides) and memory returns random values that look
like PS2 addresses, counters or pointers. Both sides must then make the same loads, stores, compares and calls in the
same order. An address may differ only by the move described in rebase.py and ps2window.py.
"""
import collections
import multiprocessing
import random
import struct
import sys

import fixedaddr as f
import highaddr as h
import ps2window as p
import spuaddr
from tables import NEW, OLD, ROM
from vu0mem import BASE as VU0_NEW, OLD as VU0

M = (1 << 64) - 1
STACK = 0xD0010000
SIZE = {32: 4, 33: 4, 34: 1, 35: 1, 36: 4, 37: 4, 38: 1, 39: 1, 40: 2, 41: 2, 42: 2, 43: 2, 44: 2, 45: 2,
        46: 4, 47: 4, 48: 4, 49: 4, 50: 8, 51: 8, 52: 4, 53: 4, 54: 8, 55: 8}
XLOAD = {21: 8, 53: 8, 20: 4, 84: 8, 23: 4, 55: 4, 87: 1, 119: 1, 279: 2, 311: 2, 343: 2, 341: 4, 532: 8, 534: 4, 790: 2}
XSTORE = {149: 8, 181: 8, 151: 4, 183: 4, 215: 1, 247: 1, 407: 2, 439: 2, 150: 4, 214: 8, 660: 8, 662: 4, 918: 2}
XOTHER = {103, 359, 231, 487, 199, 71, 7, 39, 135, 167, 519, 551, 647, 679, 6, 38, 535, 567, 599, 631, 663, 695, 727,
          759, 983, 1014, 86, 54, 982, 470}
XUPDATE = {53, 181, 183, 55, 119, 247, 311, 439}


def moved(v):
    """New address for an old one, or None."""
    if 2 << 32 <= v < 3 << 32:
        return p.EE + (v & 0x7FFFFFFF)
    if 4 << 32 <= v < 5 << 32:
        return p.IOP + (v & 0x1FFFFFFF)
    if 6 << 32 <= v < (6 << 32) + 0x400000:
        return p.SPU2 + (v & 0x3FFFFF)
    if 8 << 32 <= v < (8 << 32) + 0x1000000:
        return p.SOUND + (v & 0xFFFFFF)
    if VU0 <= v < VU0 + 0x1000:
        return v - VU0 + VU0_NEW
    if (OLD <= v < OLD + 0x2000000 or OLD + ROM <= v < OLD + ROM + 0x400000):
        return v - OLD + NEW
    if spuaddr.moved(v) is not None:
        return spuaddr.moved(v)
    s = v - (1 << 64) if v >> 63 else v
    return f.moved(s)


def same(old, new):
    return old == new or moved(old) == new


def impossible(v):
    """An address the original could not use either: a random value took the place of a sensible one."""
    top, nibble = v >> 32, v >> 28 & 15
    return top in (1, 3, 5, 7) or 8 < top < 0x40000 or top == 0xFFFFFFFF and moved(v) is None or \
        top == 2 and nibble in (4, 5, 6, 12, 13, 14, 15) or top == 4 and v & 0xFFFFFFFF >= 0x200000


def moved_pointer(old, new):
    """An index was added to a pointer into one of the two moved areas."""
    return (new - old) & M in (f.BASE + 0x8000, f.BASE - 0x4000)


def emitter(at, to, i, old, new):
    """Arguments of the recompiler's encoders that are meant to differ."""
    if to in (p.CLRLDI, p.RLWINM_CALL) and i == 3 and (old, new) in ((0x20, 0x21), (0, 1)):
        return True
    full = moved(old if old >> 63 else old | (M << 32 & M if old >> 31 & 1 else 0))
    if 0x149000 <= at < 0x1E6500 and i in (1, 2, 3):
        if i == 2 and f.moved(old << 2) == new << 2 or i == 2 and old >> 15 == 1 and (old ^ new) == 0x8000:
            return True
        return i < 3 and full is not None and (new == full or new & 0xFFFF in (full & 0xFFFF, full >> 16))
    return False


def expected(kind, at, i, old, new):
    """Differences that were looked at one by one and are meant to be there."""
    if at in range(0x2EC58, 0x2ECE0) or at in range(0x4BD40, 0x4C378):
        if old >> 29 in (1, 3) and new == old | 0x80000000:                  # RAM and scratchpad never get here
            return True
    if kind == "store" and i == 1 and old >> 32 in (2, 4) and \
            old - new in ((2 << 32) - p.EE, (4 << 32) - p.IOP, 0x270000000 - 0xB0000000):
        return True                                                     # a pointer after an addition of a random length
    if old >> 32 == 2 and new == 0xB0000000 | old & 0x0FFFFFFF:         # scratchpad with a random offset
        return True
    return (at, i) in ((0x4BE34, 1), (0xCAFEC, 1))


def mask(mb, me):
    a, b = M >> mb, M << (63 - me) & M
    return a & b if mb <= me else a | b


class Stop(Exception):
    pass


class Side:
    def __init__(self, read, words, regs, master=None):
        self.read, self.words, self.g = read, words, list(regs)
        self.events, self.master, self.spr, self.mem, self.seen = [], master, {}, {}, set()

    def event(self, kind, at, *values):
        """Log an event. The second side gets the outcome of the first side's matching event."""
        self.events.append((kind, at, values))
        if self.master is None:
            return None
        n = len(self.events) - 1
        if n >= len(self.master.events):
            raise Stop("end")
        k, a, v = self.master.events[n]
        if k != kind:
            raise Stop("order: %s at %#x, original %s at %#x" % (kind, at, k, a))
        return self.master.result[n]


class Pair:
    def __init__(self, old, new, rng):
        self.old, self.new, self.rng = old, new, rng     # (read, words)
        self.problems = collections.OrderedDict()
        self.goal, self.jumps, self.facts, self.known, self.where = {}, {}, set(), set(), {}
        for i, w in enumerate(old[1]):
            if w >> 26 in (16, 18) and not w & 1:
                at = f.START + i * 4
                self.jumps.setdefault(f.target(at, w), []).append(at)

    def value(self, size):
        r = self.rng
        if self.iop:                                # USB lists in IOP memory: little-endian addresses and pointers
            return (int.from_bytes(r.randrange(0, 0x200000, 4).to_bytes(4, "little"), "big") if size == 4 else
                    r.randrange(0x10, 0x200000, 4)) & (1 << 8 * size) - 1
        if self.dma:                                # plain transfers: RAM and small counts, as games use them
            return r.choice((r.randrange(0x100000, 0x1000000, 16), 0x20100000 + r.randrange(0, 0x100000, 16),
                             r.randrange(0, 64))) & (1 << 8 * size) - 1
        kind = r.randrange(6)
        v = (r.randrange(0x10000, 0x2000000) & ~0xF | r.randrange(16) if kind == 0 else
             0x80000000 + r.randrange(0x2000000) if kind == 1 else
             r.choice((0x10003000, 0xB0003000, 0x70000000, 0x20100000, 0x30200000, 0xBA000006, 0xBFC00100, 0xA0000040))
             + r.randrange(0, 0x100, 4) if kind == 2 else
             0x900000 + r.randrange(0, 0x10000, 8) if kind == 3 else r.randrange(0, 64))
        return v & (1 << 8 * size) - 1

    def run(self, entry, generated, limit=1500):
        generated = generated or entry == 0x1867D0
        r = self.rng
        self.generated = generated
        self.dma = 0x20000 <= entry < 0x42000 and r.random() < 0.5
        self.iop = 0xB2000 <= entry < 0xB9000
        regs = [self.value(8) for _ in range(32)]
        for i in range(3, 11):
            regs[i] = self.pointer(("argument", entry, i), regs[i])
        regs[1], regs[2] = STACK, f.TOC
        new = [self.related(v) for v in regs]
        if generated:
            new[12] = f.BASE
            if not (0x4C000 <= entry < 0x4C378 or 0x125B00 <= entry < 0x126200):       # there r0 is data to store
                regs[0], new[0] = 2 << 32, p.EE
            regs[1] = new[1] = 0x30000000
            regs[15] = new[15] = r.choice((0x10003000, 0x12001000, 0x10002010)) + r.randrange(0, 16)
            if entry == 0x1867D0:                               # address >> 6
                regs[15] = new[15] = r.randrange(1 << 26)
        a, b = Side(*self.old, regs), Side(*self.new, new)
        a.result = []
        self.entry = entry
        self.execute(a, entry, limit)
        self.learn(a)
        b.master = a
        why = None
        try:
            self.execute(b, entry, limit * 2)
        except Stop as e:
            why = str(e)
        if why and why != "end":
            self.report("order", 0, entry, why)
            return b.seen
        for (kind, at, x), (_, at2, y) in zip(a.events, b.events):
            for i, (o, n) in enumerate(zip(x, y)):
                if kind == "exit" or kind == "call" and i > 4:
                    continue                        # left-over register contents
                if kind == "call":
                    if i == 0:
                        to = o
                        continue
                    if emitter(at, to, i - 1, o, n):
                        continue
                if kind == "compare" and len(x) == 3 and i < 2:
                    if i == 0 and x[1] == 0 and (o == 0) == (n == 0) and x[2](o) == x[2](n):
                        break
                if i == 2 and kind == "compare" or expected(kind, at, i, o, n):
                    continue
                if same(o, n) or kind != "store" and moved_pointer(o, n) or kind == "store" and i == 0 and \
                        moved_pointer(o, n) or n == f.BASE and i == 1:
                    continue
                if impossible(o):
                    return b.seen
                if (o, n) == (0, f.BASE + 0x8000):              # top of a stack that grows down from zero
                    continue
                if True:
                    self.report(kind, at, entry, "value %d: %#x became %#x (%#x), expected %#x" %
                                (i, o, n, at2, moved(o) or o))
                    return b.seen
        return b.seen

    def pointer(self, fact, v):
        """v, or a pointer if an earlier round saw one in this place."""
        for number in (2, 4):
            if (*fact, number) in self.known and self.rng.random() < 0.7:
                return (number << 32) + self.rng.randrange(0x1000, 0x200000, 16)
        return v

    def learn(self, a):
        """Remember where the original passes, returns or keeps pointers."""
        for kind, at, v in a.events:
            facts = ([("argument", v[0], i + 2, x) for i, x in enumerate(v) if i] if kind == "call" else
                     [("variable", v[0], x) for x in v[1:] if v[0] < STACK - 0x10000] if kind == "store" else
                     [("result", self.entry, x) for x in v] if kind == "exit" else [])
            for fact in facts:
                if fact[-1] >> 32 in (2, 4) and fact[-1] & 0xFFFFFFFF < 0x80000000:
                    fact = (*fact[:-1], fact[-1] >> 32)
                    self.facts.add(fact)
                    self.where.setdefault(fact, at)

    @staticmethod
    def related(v):
        """What the patched code would find where the original finds v: pointers were made with the new base."""
        return moved(v) if v >> 32 in (2, 4) else v

    def report(self, kind, at, entry, text):
        self.problems.setdefault((kind, at, self.dma or self.iop), (entry, text))

    def execute(self, s, pc, limit):
        g, first = s.g, s.master is None
        r = self.rng
        lo, words = f.START, s.words

        def outcome(kind, at, make, *values):
            got = s.event(kind, at, *values)
            if first:
                got = make()
                s.result.append(got)
            return got

        for _ in range(limit):
            if not lo <= pc < lo + len(words) * 4:
                return
            w = words[(pc - lo) // 4]
            s.seen.add(pc)
            op, d, a, b, xo = w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 1 & 0x3FF
            nxt = pc + 4
            imm = h.s16(w & 0xFFFF)
            if op == 14 or op == 15:
                g[d] = ((g[a] if a else 0) + (imm << 16 if op == 15 else imm)) & M
            elif op == 24 or op == 25:
                g[a] = g[d] | (w & 0xFFFF) << (16 if op == 25 else 0)
            elif op == 26 or op == 27:
                g[a] = g[d] ^ (w & 0xFFFF) << (16 if op == 27 else 0)
            elif op == 28 or op == 29:
                g[a] = g[d] & (w & 0xFFFF) << (16 if op == 29 else 0)
            elif op == 21 or op == 20:
                x = g[d] & 0xFFFFFFFF
                x |= x << 32
                x = h.rotl(x, b)
                m = mask((w >> 6 & 31) + 32, (w >> 1 & 31) + 32)
                g[a] = x & m if op == 21 else x & m | g[a] & ~m & M
            elif op == 30:
                kind, sh, mb = w >> 2 & 7, b | (w & 2) << 4, w >> 6 & 31 | w & 32
                x = h.rotl(g[d], sh)
                if kind == 0:
                    g[a] = x & mask(mb, 63)
                elif kind == 1:
                    g[a] = x & mask(0, mb)
                elif kind == 2:
                    g[a] = x & mask(mb, 63 - sh)
                elif kind == 3:
                    m = mask(mb, 63 - sh)
                    g[a] = x & m | g[a] & ~m & M
                else:
                    g[a] = outcome("op", pc, lambda: self.value(8), g[d], g[b])
            elif op in (10, 11):
                bits = 64 if d & 1 else 32
                sign = (lambda v: v >> 63) if bits == 64 else (lambda v: v >> 31 & 1)
                s.event("compare", pc, g[a] & (1 << bits) - 1, w & 0xFFFF, sign if op == 11 else bool)
                if first:
                    s.result.append(None)
            elif op in (7, 8, 12, 13):
                g[d] = outcome("op", pc, lambda: self.value(4), g[a])
            elif op in SIZE or op in (58, 62):
                low = w & 3 if op in (58, 62) else 0
                disp = h.s16(w & 0xFFFC) if op in (58, 62) else imm
                ea = ((g[a] if a else 0) + disp) & M
                size = 8 if op in (58, 62) else SIZE[op]
                if op == 58 and d == 12 and f.slot(w) in f.SAVED_R12:
                    g[12] = 0 if first else f.BASE          # often dropped by rebase.py
                elif op in (48, 49, 50, 51, 52, 53, 54, 55):
                    outcome("touch", pc, lambda: None, ea)
                elif 36 <= op <= 39 or op in (44, 45, 47, 62):
                    v = g[d] & (1 << 8 * size) - 1
                    outcome("store", pc, lambda: None, ea, v)
                    s.mem[ea, size] = v
                else:
                    g[d] = self.load(s, outcome, pc, ea, size, a == 0 or not first)
                    if op in (42, 43) and g[d] & 0x8000 or op == 58 and low == 2 and g[d] & 0x80000000:
                        g[d] |= M << (16 if op != 58 else 32) & M
                if op in (33, 35, 37, 39, 41, 43, 45, 49, 51, 53, 55) or low == 1:
                    g[a] = ea
            elif op == 31:
                if xo in XLOAD or xo in XSTORE or xo in XOTHER:
                    ea = ((g[a] if a else 0) + g[b]) & M
                    if xo in XLOAD:
                        g[d] = self.load(s, outcome, pc, ea, XLOAD[xo])
                    elif xo in XSTORE:
                        v = g[d] & (1 << 8 * XSTORE[xo]) - 1
                        outcome("store", pc, lambda: None, ea, v)
                    else:
                        outcome("touch", pc, lambda: None, ea)
                    if xo in XUPDATE:
                        g[a] = ea
                elif xo == 444:
                    g[a] = g[d] | g[b]
                elif xo == 28:
                    g[a] = g[d] & g[b]
                elif xo == 60:
                    g[a] = g[d] & ~g[b] & M
                elif xo == 124:
                    g[a] = ~(g[d] | g[b]) & M
                elif xo == 316:
                    g[a] = g[d] ^ g[b]
                elif xo & 0x1FF == 266:
                    g[d] = (g[a] + g[b]) & M
                elif xo & 0x1FF == 40:
                    g[d] = (g[b] - g[a]) & M
                elif xo in (922, 954, 986):
                    n = {922: 16, 954: 8, 986: 32}[xo]
                    x = g[d] & (1 << n) - 1
                    g[a] = x | (M << n & M if x >> n - 1 else 0)
                elif xo in (0, 32):
                    s.event("compare", pc, g[a], g[b])
                    if first:
                        s.result.append(None)
                elif xo == 467:
                    s.spr[w >> 11 & 0x3FF] = g[d]
                elif xo == 339:
                    g[d] = s.spr.get(w >> 11 & 0x3FF, 0x12340)
                elif xo in (144, 598, 854, 4, 68, 566, 246, 278):
                    pass
                elif xo in (19, 371):
                    g[d] = outcome("op", pc, lambda: self.value(4))
                elif xo in (24, 536, 792, 27, 539, 794, 476, 412, 284):     # result in rA, inputs rS and rB
                    g[a] = outcome("op", pc, lambda: self.value(4), g[d], g[b])
                elif xo in (824, 826, 827, 26, 58, 413):
                    g[a] = outcome("op", pc, lambda: self.value(4), g[d])
                else:
                    g[d] = outcome("op", pc, lambda: self.value(4), *([g[a], g[b]] if a and b else []))
            elif op == 18 or op == 16:
                to = f.target(pc, w)
                if op == 16:
                    if outcome("branch", pc, lambda: self.choose(pc, to)):
                        nxt = to
                elif w & 1:
                    self.call(s, outcome, pc, to)
                    if to in f.NORETURN:
                        return
                else:
                    nxt = to
            elif op == 19 and xo in (16, 528):
                if w & 1:
                    self.call(s, outcome, pc, 0)
                elif d & 0x14 == 0x14:
                    outcome("exit", pc, lambda: None, *([] if self.generated else [g[3]]))
                    return
                elif outcome("branch", pc, lambda: r.random() < 0.3):
                    return
            elif op == 17:
                g[3] = outcome("system call", pc, lambda: 0, g[3], g[4])
            elif op == 0:
                return
            pc = nxt

    def choose(self, pc, to):
        far = 1 << 30
        a, b = self.goal.get(to, far), self.goal.get(pc + 4, far)
        return self.rng.random() < (0.5 if a == b else 0.9 if a < b else 0.1)

    def aim(self, words, target):
        """Distance to target for every instruction that can reach it."""
        self.goal, todo = {target: 0}, collections.deque([target])
        while todo:
            at = todo.popleft()
            before = list(self.jumps.get(at, ()))
            w = words[(at - 4 - f.START) // 4]
            if not (w >> 26 == 18 and not w & 1 or w in (0x4E800020, 0x4E800420)):
                before.append(at - 4)
            for x in before:
                if x not in self.goal and abs(x - target) < 0x6000:
                    self.goal[x] = self.goal[at] + 1
                    todo.append(x)

    def call(self, s, outcome, pc, to):
        def make():
            v = [self.value(8) for _ in range(12)]
            v[1] = self.pointer(("result", to), v[1])
            return v
        fresh = outcome("call", pc, make, to, *s.g[3:11])
        if s.master is not None:
            fresh = [self.related(v) for v in fresh]
        s.g[0] = fresh[0]
        s.g[3:13] = fresh[1:11]

    def load(self, s, outcome, pc, ea, size, fixed_form=False):
        def make():
            return self.pointer(("variable", ea), self.value(size)) if size == 8 else self.value(size)
        shared = outcome("load", pc, make, ea)
        if (ea, size) in s.mem:
            return s.mem[ea, size]
        first = s.master is None
        if 0x749280 <= ea < 0x74E930 or fixed_form and \
                (0x3000 <= ea < 0x3900 if first else f.BASE - 0x1000 <= ea < f.BASE - 0x700):
            return int.from_bytes(s.read(ea, size), "big")
        return shared if first or size != 8 else self.related(shared)


def job(args):
    old, new, entries, paths, seed, known = args
    out, seen = {}, set()
    sides = []
    for path in (old, new):
        read = h.reader(h.load(path))
        end = 0x300000 if path == new else 0x2FF940
        sides.append((read, struct.unpack(">%dI" % ((end - f.START) // 4), read(f.START, end - f.START))))
    pair = Pair(*sides, random.Random(seed))
    pair.known = known
    for entry, generated, wanted in entries:
        for _ in range(paths):
            seen |= pair.run(entry, generated)
        for va in wanted:
            pair.aim(sides[0][1], va)
            for _ in range(paths):
                if va in seen:
                    break
                seen |= pair.run(entry, generated, 4000)
            if va not in seen:                                  # behind a jump table: start after the last jump
                at = va
                while sides[0][1][(at - 4 - f.START) // 4] >> 26 != 0 and at > entry and \
                        sides[0][1][(at - 4 - f.START) // 4] not in (0x4E800420, 0x4E800020):
                    at -= 4
                for _ in range(paths):
                    seen |= pair.run(at, False)
        pair.goal = {}
    return list(pair.problems.items()), seen, pair.where


def main():
    old, new = sys.argv[1:3]
    paths = int(sys.argv[3]) if len(sys.argv) > 3 else 60
    first, last = [int(v, 16) for v in sys.argv[4].split("-")] if len(sys.argv) > 4 else (0, 0)
    code = f.Code(h.load(old))
    code.run()
    read = h.reader(h.load(new))
    changed = [va for va in range(f.START, 0x2903B4, 4)
               if struct.unpack(">I", read(va, 4))[0] != code.at(va) and not first <= va < last]
    # every known entry point whose code, up to the next one, was changed
    import bisect
    starts = sorted({e: s[1] for e, s in code.seeds}.items())
    keys = [e for e, _ in starts]
    want = collections.defaultdict(list)
    for va in changed:
        want[starts[bisect.bisect_right(keys, va) - 1]].append(va)
    want = [(*start, wanted) for start, wanted in sorted(want.items())]
    seen, problems, known, entries = set(), {}, {}, {e for e, _, _ in want}
    with multiprocessing.Pool(16) as pool:
        for turn in range(4):
            parts = [want[i::48] for i in range(48)]
            facts = frozenset(known)
            results = pool.map(job, [(old, new, part, paths, i + 100 * turn, facts) for i, part in enumerate(parts)], 1)
            for found, s, where in results:
                seen |= s
                known.update(where)
                problems.update(dict(found))
            # functions that receive pointers, although nothing in them was changed
            more = {k[1] for k in known if k[0] == "argument" and f.START <= k[1] < 0x2903B4
                    and not first <= k[1] < last} - entries
            entries |= more
            want += [(e, False, []) for e in sorted(more)]
            if len(known) == len(facts):
                break
    missed = [va for va in changed if va not in seen]
    print("%d entry points, %d of %d changed instructions executed" % (len(want), len(changed) - len(missed), len(changed)))
    print("%d differences" % len(problems))
    for (kind, at, plain), (entry, text) in sorted(problems.items(), key=lambda x: (not x[0][2], x[0][1])):
        print("%s%s at %#x (from %#x): %s" % ("PLAIN " if plain else "", kind, at, entry, text))
    for k, at in sorted(known.items(), key=str):
        if k[0] == "variable" and 0x749280 <= k[1] < 0x830000:
            print("variable %#x holds a pointer into window %d, stored at %#x" % (k[1], k[2], at))
    print("not executed:", " ".join("%x" % va for va in missed))


if __name__ == "__main__":
    main()
