"""Move ps2_netemu's fixed addresses to where a GameOS process can have them.

Usage: python rebase.py <decrypted ps2_netemu.elf> <output.elf>

Applies what fixedaddr.py finds: gives each access a base register, relocates the pointers in the TOC, copies the
constants page, and changes the recompilers so that generated code does the same and leaves r12 alone. The result
does not run by itself. It still expects its own kernel, hypervisor and address space.
All addresses are for the build named in docs/FEASIBILITY.md. Each word is compared with the expected one first.
"""
import struct
import sys

import fixedaddr as f
import highaddr as h

ISLANDS, ISLANDS_END = 0x2FF940, 0x300000       # unused end of the text segment
DATA_END = 0x74E930
TOC_START = 0x749280
LOW, LOW_SIZE = 0x3000, 0x900
# Two handlers stand between the constants: old start, end, new start. Generated code calls them, so they must be in text.
# The new place is unused: zeros in the file, and nothing refers to it.
HANDLERS = ((0x3800, 0x3880, 0x15E00), (0x3880, 0x3940, 0x15E90))
HANDLER_JUMP = 0x187C40
STACK_TOPS = (0x3010, 0x37B8)
TEMPLATES = {0x37D0: (0xE9E09910, 0xE9EC1910), 0x37D4: (0xF9E09910, 0xF9EC1910)}     # ld, std r15,-0x66f0(0)

# D-form encoders of the recompilers: the instruction "rlwinm rX,r4,16,0,15" puts the base register in place.
ENCODERS = (0x1B2CC8, 0x1B2FE4, 0x1B55FC, 0x1B5FF8, 0x1B6684, 0x1B7080, 0x1B7A28,
            0x1D6888, 0x1D7000, 0x1D92F0, 0x1D9E70, 0x1DA9F0, 0x1DB570, 0x1DC058)
# FUN_001e0138(rT, value) emits li. These callers want a number, all others an address for a vector access.
EMIT_LI, EMIT_ADDI = 0x1E0138, 0x1C71A4
NUMBERS = (0x14A620, 0x15B574, 0x15F20C, 0x15F7D4, 0x15F8DC, 0x15FD30, 0x15FF3C, 0x160258, 0x16053C,
           0x1704FC, 0x170888, 0x170A7C, 0x170B24)
# C code hands over to generated code here without needing r12 itself, so set it as well.
HANDOVER = {0x186780, 0x187570, 0x187638}
# Exits of hand-written code where r12 may hold anything: they return to C or to hand-written code that sets it.
SAFE_EXITS = {0x186B0C, 0x186B5C, 0x186B6C, 0x186F40, 0x186F68, 0x187764}
# Take r12 out of the register pools.
POOLS = {
    0x1E0E4C: (0x386C0B00, 0x386C0A00), 0x1E0FC4: (0xF86C0A08, 0xF98C0A08),     # EE and IOP: fill the ring
    0x1E1E90: (0x386A0B00, 0x386A0A00), 0x1E1FBC: (0xF86A0A08, 0xF94A0A08),     # and reset it
    # VU0: integer register 0 of the PS2 has r12 and the temporaries have r2..r11. Now it gets r11, which leaves r2..r10.
    0x1AC2C4: (0x3BDB0880, 0x3BDB0860), 0x1AC2C8: (0x3960000A, 0x39600009),
    0x1AC2EC: (0x2F8A0009, 0x2F8A0008), 0x1AC308: (0x288A0009, 0x288A0008),
    0x1AC34C: (0x2F8A0009, 0x2F8A0008), 0x1AC368: (0x288A0009, 0x288A0008),
    0x1AC388: (0x38A60100, 0x38A600E0), 0x1AC4E0: (0x38E0000C, 0x38E0000B),
    0x1AC928: (0x386C0880, 0x386C0860), 0x1AC92C: (0x3800000A, 0x38000009),
    0x1AC950: (0x2F8A0009, 0x2F8A0008), 0x1AC96C: (0x288A0009, 0x288A0008),
    0x1AC9B0: (0x2F8A0009, 0x2F8A0008), 0x1AC9CC: (0x288A0009, 0x288A0008),
    0x1AC9EC: (0x3BDF0100, 0x3BDF00E0), 0x1ACA1C: (0x3800000C, 0x3800000B),
}


def branch(at, to, link=0):
    return 0x48000000 | (to - at) & 0x3FFFFFC | link


def based(w, reg, base):
    """The same access through a base register."""
    low = 3 if w >> 26 in (58, 62) else 0
    disp = f.moved(f.fixed(w)) - base
    assert -0x8000 <= disp < 0x8000 and not disp & low
    return w & 0xFFE00000 | reg << 16 | disp & 0xFFFF & ~low | w & low


class Patch:
    def __init__(self, segs):
        self.segs = segs
        self.old = f.Code(segs)
        self.old.run()
        self.word = {}                  # address -> new instruction
        self.origin = {}                # address -> address the instruction came from, if it moved
        self.island = []
        self.count = {}

    def add(self, what, n=1):
        self.count[what] = self.count.get(what, 0) + n

    def put(self, va, old, new):
        assert self.old.at(va) == old and va not in self.word, hex(va)
        self.word[va] = new

    def detour(self, va, body):
        """Run body instead of the instruction at va."""
        at = ISLANDS + len(self.island) * 4
        self.word[va] = branch(va, at)
        self.island += body
        self.island.append(branch(at + len(body) * 4, va + 4))
        assert ISLANDS + len(self.island) * 4 <= ISLANDS_END

    def targets(self):
        out = set()
        for i, w in enumerate(self.old.word):
            if w >> 26 in (16, 18) and not w & 2:
                out.add(f.target(f.START + i * 4, w))
        return out

    def restore_stubs(self, words, group):
        """Shift each run of loads by one instruction, over the load of r12, and set r12 first."""
        targets, runs = self.targets(), []
        for va, _ in group:
            if runs and va - runs[-1][-1] <= 24:
                runs[-1].append(va)
            else:
                runs.append([va])
        for run in runs:
            start = run[0]
            slot = next(va for va in run if words[(va - f.START) // 4] >> 21 & 31 == 12)
            for va in range(start, slot + 4, 4):
                w = words[(va - f.START) // 4]
                assert w >> 26 not in (16, 18, 19) and (va == start or va not in targets), hex(va)
                assert va == slot or 12 not in f.written(w)
            for va in range(slot, start, -4):
                words[(va - f.START) // 4] = words[(va - f.START) // 4 - 1]
                self.origin[va] = va - 4
            words[(start - f.START) // 4] = f.SET_BASE
            self.origin[start] = None
            self.add("restore stubs")

    def accesses(self):
        words = list(self.old.word)
        sites, _ = self.old.run()
        self.restore_stubs(words, f.classify(self.old, sites)["restore"])
        islands = set(HANDOVER)
        while True:                     # give the rest detours until each access has a base
            code = f.Code(self.segs, words, self.old.opd)
            code.islands = islands
            sites, _ = code.run()
            groups = f.classify(code, sites)
            left = groups["hand"] + groups["restore"]
            if not left:
                break
            last = 0                    # only the first of neighbours: it may serve the ones behind it
            for va, _ in sorted(left):
                if va - last > 0x40:
                    islands.add(va)
                last = va
        self.flow = code
        for i, w in enumerate(words):   # the shifted stubs
            if w != self.old.word[i]:
                self.word[f.START + i * 4] = w
        for kind, reg, base in (("toc", 2, f.TOC), ("r12", 12, f.BASE)):
            for va, _ in groups[kind]:
                if va in islands:
                    self.detour(va, [f.SET_BASE, based(code.at(va), 12, f.BASE)])
                    self.add("detours")
                else:
                    self.word[va] = based(code.at(va), reg, base)
                self.add("accesses through " + ("r2" if reg == 2 else "r12"))
        self.add("left alone (null checks)", len(groups["null"]))
        for va, value in f.built(code):
            reg, to = code.at(va) >> 21 & 31, f.moved(value)
            toc, base = code.state.get(va, (False, False))
            if toc or base:
                src, origin = (2, f.TOC) if toc else (12, f.BASE)
                self.word[va] = 14 << 26 | reg << 21 | src << 16 | to - origin & 0xFFFF
            else:
                self.detour(va, [15 << 26 | reg << 21 | to >> 16, 24 << 26 | reg << 21 | reg << 16 | to & 0xFFFF])
            self.add("addresses built with li")

    def recompilers(self):
        for va, (old, new) in POOLS.items():
            self.put(va, old, new)
            self.add("register pools")
        for start in ENCODERS:
            hits = [va for va in range(start, start + 0x100, 4)
                    if self.old.at(va) & 0xFFE0FFFF == 0x5480801E]     # rlwinm rX,r4,16,0,15
            assert len(hits) == 1, hex(start)
            reg = self.old.at(hits[0]) >> 16 & 31
            self.detour(hits[0], [      # base 0 becomes 12, any other stays, condition registers untouched
                0x7C800034 | reg << 16,                         # cntlzw rX,r4
                0x54000000 | reg << 21 | reg << 16 | 27 << 11 | 31 << 6 | 31 << 1,      # 1 if r4 was 0
                0x1C00000C | reg << 21 | reg << 16,             # mulli rX,rX,12
                0x7C002378 | reg << 21 | reg << 16,             # or rX,rX,r4
                0x5400801E | reg << 21 | reg << 16])            # rlwinm rX,rX,16,0,15
            self.add("encoders")
        helper = ISLANDS + len(self.island) * 4
        self.island += [0x7C852378, 0x3880000C, branch(helper + 8, EMIT_ADDI)]  # mr r5,r4; li r4,12; b addi encoder
        starts = self.old.opd
        for i, w in enumerate(self.old.word):
            va = f.START + i * 4
            if w >> 26 == 18 and w & 3 == 1 and f.target(va, w) == EMIT_LI:
                owner = max(s for s in starts if s <= va)
                if owner not in NUMBERS:
                    self.put(va, w, branch(va, helper, 1))
                    self.add("emitted li made relative to r12")

    def handlers(self):
        """Copy the handlers of the constants page into the text segment, with r12 as the base."""
        for start, end, to in HANDLERS:
            body = [f.SET_BASE]
            for va in range(start, end, 4):
                w, at = self.old_word(va), to + len(body) * 4
                if f.fixed(w) is not None and f.moved(f.fixed(w)) is not None:
                    w = based(w, 12, f.BASE)
                    self.add("accesses in handlers of the constants page")
                elif w >> 26 == 14 and not w >> 16 & 31 and LOW <= w & 0xFFFF < LOW + LOW_SIZE:     # li rX,address
                    w = w & 0xFFE00000 | 12 << 16 | f.moved(w & 0xFFFF) - f.BASE & 0xFFFF
                    self.add("addresses built in handlers")
                elif w >> 26 == 18:
                    w = branch(at, f.target(va, w), w & 1)
                body.append(w)
                if w >> 26 == 18 and w & 1 or w == 0x4E800421:      # C code returns with any value in r12
                    body.append(f.SET_BASE)
            assert all(other <= to or to + len(body) * 4 <= other for _, _, other in HANDLERS)
            for i, w in enumerate(body):
                assert self.old_word(to + i * 4) == 0 and to + i * 4 not in self.word, hex(to + i * 4)
                self.word[to + i * 4] = w
        old = branch(HANDLER_JUMP, HANDLERS[0][0])
        self.put(HANDLER_JUMP, old, branch(HANDLER_JUMP, HANDLERS[0][2]))

    def old_word(self, va):
        return struct.unpack(">I", self.old.read(va, 4))[0]

    def data(self):
        """New TOC values and the new constants page."""
        used = {f.TOC + h.s16(w & 0xFFFC) & ~7 for w in self.old.word
                if (32 <= w >> 26 <= 55 or w >> 26 in (58, 62)) and w >> 16 & 31 == 2}
        out = {}
        for at in sorted(used):
            if not TOC_START <= at < DATA_END:
                continue
            value = struct.unpack(">q", self.old.read(at, 8))[0]
            moved = {start: to for start, _, to in HANDLERS}
            if value in moved:
                out[at] = struct.pack(">Q", moved[value])
                self.add("pointers to handlers")
            elif f.moved(value) is not None:
                out[at] = struct.pack(">Q", f.moved(value))
                self.add("TOC pointers")
        page = bytearray(self.old.read(LOW, LOW_SIZE))
        for at, (old, new) in TEMPLATES.items():
            assert struct.unpack_from(">I", page, at - LOW)[0] == old
            struct.pack_into(">I", page, at - LOW, new)
        for at in STACK_TOPS:           # 0, for a stack that grows down from the end of the address space
            assert struct.unpack_from(">Q", page, at - LOW)[0] == 0
            struct.pack_into(">Q", page, at - LOW, f.BASE + 0x8000)
        out[f.moved(LOW)] = bytes(page)
        return out


def effective(w):
    """(base register, displacement) of a load, store or addi."""
    return w >> 16 & 31, h.s16(w & (0xFFFC if w >> 26 in (58, 62) else 0xFFFF))


def verify(patch, segs):
    """Compare the finished file with the original, using only the two images."""
    old, new = h.reader(patch.segs), h.reader(segs)
    get = lambda read, va: struct.unpack(">I", read(va, 4))[0]
    places = {2: f.TOC, 12: f.BASE}
    words = [get(new, va) for va in range(f.START, f.END, 4)]
    for i, w in enumerate(words):               # look through the detours: put their last instruction in place
        if w >> 26 == 18 and not w & 1 and ISLANDS <= f.target(f.START + i * 4, w) < ISLANDS_END:
            at = f.target(f.START + i * 4, w)
            while get(new, at + 4) >> 26 != 18:
                at += 4
            words[i] = get(new, at)
    code = f.Code(segs, words, patch.old.opd)
    code.islands = patch.flow.islands
    for entry, state in patch.flow.seeds:       # the same entry points, now on the patched code
        code.flow(entry, state)
    changed = checked = 0
    for va in range(f.START, f.END, 4):
        w, source = get(new, va), patch.origin.get(va, va)
        assert f.fixed(w) is None or f.moved(f.fixed(w)) is None, "still fixed: %#x" % va
        if source is None:
            assert w == f.SET_BASE
            continue
        was = get(old, source)
        if w == was:
            continue
        changed += 1
        disp, at = f.fixed(was), va
        if w >> 26 == 18 and was >> 26 != 18:           # detour: must come back to the next instruction
            at = f.target(va, w)
            assert ISLANDS <= at < ISLANDS_END
            end = at
            while get(new, end) >> 26 != 18:
                end += 4
            assert f.target(end, get(new, end)) == va + 4
            w = get(new, end - 4)
            if disp is not None:
                assert get(new, at) == f.SET_BASE and end - at == 8
        if disp is None:
            continue
        reg, off = effective(w)
        assert w >> 26 == was >> 26 and w >> 21 & 31 == was >> 21 & 31, hex(va)
        assert places[reg] + off == f.moved(disp), hex(va)
        toc, base = code.state[va]
        assert (toc if reg == 2 else base or va in code.islands), "base not set: %#x" % va
        checked += 1
    for start, end, to in HANDLERS:
        at = to
        for va in range(start, end, 4):
            while get(new, at) == f.SET_BASE:
                at += 4
            was, w = get(old, va), get(new, at)
            if w >> 26 == 18:
                assert f.target(at, w) == f.target(va, was)
            elif w != was:
                place = was & 0xFFFF if was >> 26 == 14 else f.fixed(was)
                assert w >> 21 == was >> 21 and w >> 16 & 31 == 12 and f.BASE + effective(w)[1] == f.moved(place)
            else:
                assert f.fixed(w) is None and (w >> 26 != 14 or w >> 16 & 31), hex(at)
            at += 4
    return changed, checked


def write(path, source, patch, data):
    blob = bytearray(open(source, "rb").read())
    phoff = struct.unpack_from(">Q", blob, 0x20)[0]
    heads = [struct.unpack_from(">IIQQQQQQ", blob, phoff + i * 0x38) for i in range(2)]
    (_, _, text_off, text_va, _, text_size, _, _), (_, _, data_off, data_va, _, data_size, _, _) = heads
    assert (text_va + text_size, data_va + data_size) == (ISLANDS, DATA_END)
    assert not any(blob[text_off + text_size:text_off + ISLANDS_END])
    assert not any(blob[data_off + data_size:data_off + f.BASE - data_va])
    for va, w in patch.word.items():
        struct.pack_into(">I", blob, text_off + va - text_va, w)
    struct.pack_into(">%dI" % len(patch.island), blob, text_off + ISLANDS - text_va, *patch.island)
    for va, raw in data.items():
        blob[data_off + va - data_va:data_off + va - data_va + len(raw)] = raw
    struct.pack_into(">QQ", blob, phoff + 0x20, ISLANDS_END - text_va, ISLANDS_END - text_va)
    struct.pack_into(">QQ", blob, phoff + 0x38 + 0x20, f.BASE - data_va, f.BASE + 0x8000 - data_va)
    open(path, "wb").write(blob)


def main():
    segs = h.load(sys.argv[1])
    patch = Patch(segs)
    patch.accesses()
    patch.recompilers()
    patch.handlers()
    data = patch.data()
    write(sys.argv[2], sys.argv[1], patch, data)
    for what, n in patch.count.items():
        print("%5d %s" % (n, what))
    print("%5d instructions in detours, of %d" % (len(patch.island), (ISLANDS_END - ISLANDS) // 4))
    changed, checked = verify(patch, h.load(sys.argv[2]))
    print("verified: %d instructions changed, %d accesses reach the moved address" % (changed, checked))
    for i, w in enumerate(patch.flow.word):         # leaving hand-written code: is r12 ready for generated code?
        va = f.START + i * 4
        if va in f.ASM and w in (0x4E800420, 0x4E800020) and va in patch.flow.state and va not in SAFE_EXITS:
            assert patch.flow.state[va][1], "r12 not set at the exit %#x" % va


if __name__ == "__main__":
    main()
