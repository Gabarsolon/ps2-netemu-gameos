"""Make the SPU programs send the addresses that a GameOS process uses.

Usage: python spudma.py <spu.elf> <output.elf>

In the emulator every SPU has its own address map. GameOS gives raw SPUs the map of the process, so each program has to
translate. Every `wrch $ch18` (the address of a transfer) becomes a branch to its own stub. The stub adds an offset
that depends on the top 4 bits of the address, writes the channel, and branches back. It saves the two registers it
uses, so nothing has to be known about the code around it. None of the programs has asynchronous interrupts, so one
save area per program is enough.

- Transfer lists: the address written is in the local store, so those writes stay. `spu_spu2` gets its two list bases
  translated where they are stored. The graphics lists only point at graphics memory, which keeps its address.
- Writes of a high address half (`wrch $ch17`) become `lnop`, and the write that follows uses a second table.
- The graphics front end has only 1 KiB for this, because the graphics chip's command queue starts at 0x27000 (the main CPU
  passes that place as a parameter, see 0x28cacc). It never uses registers 117 to 127, so its stubs save nothing and
  share one routine.
- The stubs of five programs go behind the end of the program. Those programs move to a new segment at NEW_AREA.
- A range whose new place is not decided yet, or that a program should not use, gives an address at 0xf0000000. A process
  has nothing there, so a transfer to it stops with an error. `LATER` lists the ones the start function has to fill in.
"""
import os
import random
import struct
import sys

import highaddr as h

NEW_AREA = 0x1BE0000                                        # free since ram.py; the gap ends at 0x2410000
LIMIT = 0x749730                                            # pointer: no program may end behind it
FIRST = 0x825580
LNOP = 0x00200000

EE, IOP, IOP_ROM, SPU2, SOUND, SPR = 0x40000000, 0x80000000, 0x90000000, 0x88000000, 0x88400000, 0xB0000000
GS, VIDEO = 0xB0000000, 0xC0000000                          # GS: the memory itself starts at +0x4000000
SPUS = 0xE0000000
SHADOW = 0x70000000                                         # SPUs 5 to 7 are memory at 0x7f000000, see spuaddr.py
RSX_IO, VU1_RING, PAGE17, AREA16, TRACE, VU0_IO = 'rsx_io', 'vu1_ring', 'page_0x17', 'area_0x16', 'trace', 'vu0_io'
LATER = {RSX_IO: '0x80000000', VU1_RING: '0xc_00000000', PAGE17: '0x17_00000000', AREA16: '0x16_00000000',
         TRACE: '0x14_00000000', VU0_IO: '0x40_00000000'}   # old main CPU addresses


class Program:
    def __init__(self, start, size, code, writes, stubs, table, lists=(), high=(), high_table=None, room=0x40000, spare=()):
        self.start, self.size, self.code, self.writes, self.stubs = start, size, code, writes, stubs
        self.table, self.lists, self.high, self.high_table, self.room = table, lists, high, high_table, room
        self.spare = spare                                  # registers the program never uses


PROGRAMS = {
    'iop': Program(0x825580, 0x3CC80, (0x2E000, 0x3CC80), 118, 0x3CE00,
                   {0: IOP, 1: IOP_ROM, 8: VIDEO, 0xD: PAGE17, 7: SHADOW, 0xE: SPUS}, room=0x3F800,
                   high=(0x2EF24, 0x3163C, 0x316C4, 0x327AC, 0x33624), high_table={0: TRACE}),
    'spu2': Program(0x862200, 0x38400, (0, 0x1AB00), 143, 0x38400,
                    {0: SPU2, 2: GS, 3: AREA16, 0xA: RSX_IO, 0xD: PAGE17, 7: SHADOW, 0xE: SPUS, 0xF: SOUND}, room=0x3F000,
                    lists=(0x17A2C, 0x17B54, 0x17D24, 0x17EEC, 0x17FE8)),
    'eedma': Program(0x89A600, 0x1A000, (0x12000, 0x19000), 75, 0x19000,
                     {0: EE, 1: VU0_IO, 8: SPR, 9: SPR, 0xB: GS, 0xD: PAGE17, 7: SHADOW, 0xE: SPUS}, room=0x1A000),
    'vu1': Program(0x8B4600, 0xB000, (0x8000, 0x9100), 13, 0xAC00, {0xD: PAGE17, 7: SHADOW, 0xE: SPUS}, room=0xB000,
                   high=(0x8664, 0x8FBC), high_table={0: VU1_RING}),
    'fe': Program(0x8BF600, 0x26C00, (0xC00, 0x16400), 76, 0x26C00, {0xA: RSX_IO, 0xB: GS, 0xD: PAGE17, 7: SHADOW, 0xE: SPUS},
                  room=0x27000, spare=(117, 118, 119, 120), lists=(0x40A0, 0x41BC, 0x12A28, 0x12D88, 0x10DF4, 0x110F8, 0x11B4C, 0x12CCC)),
    'be': Program(0x8E6200, 0x10A00, (0x500, 0xF800), 32, 0x10A00, {0xA: RSX_IO, 0xB: GS, 7: SHADOW, 0xE: SPUS}, room=0x14000),
    'ipu': Program(0x8F6C00, 0x3A300, (0x31800, 0x39600), 47, 0x3A300,
                   {0: EE, 8: SPR, 0xA: RSX_IO, 0xB: GS, 0xD: PAGE17, 7: SHADOW, 0xE: SPUS}),
}
# The I/O program also reaches EE memory, as 0x2_00000000. These writes need a third table.
IOP_EE = (0x3A654, 0x3A6C4, 0x3A6EC)
IOP_EE_TABLE = {0: EE, 1: EE + 0x10000000}
# The device side of the I/O channels 3 (disc), 8 (hard disk), 11 and 12 (pads, memory cards). The main CPU hands these
# buffers over (0x11e6dc), and they are addresses of this process already.
IOP_BUFFERS = (0x34D4C, 0x3504C, 0x3510C, 0x38834, 0x388B4,
               0x34E0C, 0x34F8C, 0x386B4, 0x387B4)          # 4 and 7 (sound): port/source/sound.c gives the buffers
# spu_spu2 builds sound buffer addresses at 0xe0000000, where the SPUs are now. It gets 0xf0000000 instead.
SOUND_BASE = (0x92A0, 0x9598)
LIST_BASE = {0x178DC: 0x35520, 0x178E4: 0x35530}            # stqr of a list base -> where it is stored


def rr(op, t, a, b):
    return op << 21 | (b & 127) << 14 | a << 7 | t


def relative(op, t, pc, target):
    return op << 23 | (target - pc >> 2 & 0xFFFF) << 7 | t


def offset(n, target):
    """What to add to an address with the top 4 bits `n`."""
    return ((0xF0000000 if target is None or isinstance(target, str) else target) - (n << 28)) & 0xFFFFFFFF


def table(targets):
    return b''.join(struct.pack('>I', offset(n, targets.get(n))) for n in range(16))


class Image:
    def __init__(self, name, data):
        self.name, self.p, self.d = name, PROGRAMS[name], bytearray(data)
        self.old = bytes(data)
        self.at = self.p.stubs
        self.sites = {}                                     # address -> (kind, source register, table address)
        self.later = []

    def word(self, a):
        return struct.unpack_from('>I', self.d, a)[0]

    def put(self, a, w):
        struct.pack_into('>I', self.d, a, w)

    def channel(self, number):
        lo, hi = self.p.code
        return [a for a in range(lo, hi, 4) if self.word(a) & 0xFFFFFF80 == 0x10D << 21 | number << 7]

    def new_table(self, targets):
        a = self.at
        self.d[a:a + 64] = table(targets)
        self.later += [(a + 4 * n, t) for n, t in sorted(targets.items()) if isinstance(t, str)]
        self.at += 64
        return a

    def stub(self, site, tab, store=None):
        """Replace the word at `site`: translate its register, then write the channel or store the result."""
        x, pc = self.word(site) & 127, self.at
        a, b = [r for r in (2, 3, 4) if r != x][:2]
        code = [(0x047, a, self.save), (0x047, b, self.save + 16),
                rr(0x079, a, x, -28), 0x21 << 25 | tab << 7 | b, rr(0x07B, a, a, 2),
                rr(0x1C4, b, b, a), rr(0x1DC, b, b, a), rr(0x0C0, b, x, b),
                0x10D << 21 | 18 << 7 | b if store is None else (0x047, b, store),
                (0x067, a, self.save), (0x067, b, self.save + 16), (0x064, 0, site + 4)]
        for i, w in enumerate(code):
            self.put(pc + 4 * i, w if isinstance(w, int) else relative(w[0], w[1], pc + 4 * i, w[2]))
        self.put(site, relative(0x064, 0, site, pc))
        self.at += 4 * len(code)
        self.sites[site] = ('channel' if store is None else store, x, tab)

    def routine(self, tab):
        """The shared part: translate register x, write the channel, go back through the link register."""
        a, b, link, x = self.p.spare
        for w in (rr(0x079, a, x, -28), 0x21 << 25 | tab << 7 | b, rr(0x07B, a, a, 2), rr(0x1C4, b, b, a),
                  rr(0x1DC, b, b, a), rr(0x0C0, b, x, b), 0x10D << 21 | 18 << 7 | b, 0x1A8 << 21 | link << 7):
            self.put(self.at, w)
            self.at += 4
        return self.at - 32

    def short_stub(self, site, tab, routine):
        _, _, link, copy = self.p.spare
        x, pc = self.word(site) & 127, self.at
        self.put(pc, 0x04 << 24 | x << 7 | copy)            # ori copy,x,0
        self.put(pc + 4, relative(0x066, link, pc + 4, routine))
        self.put(pc + 8, relative(0x064, 0, pc + 8, site + 4))
        self.put(site, relative(0x064, 0, site, pc))
        self.at += 12
        self.sites[site] = ('channel', x, tab)

    def patch(self):
        p = self.p
        writes = self.channel(18)
        if len(writes) != p.writes or not set(p.lists) <= set(writes):
            raise SystemExit('%s: %d address writes' % (self.name, len(writes)))
        if any(self.d[p.stubs:]):
            raise SystemExit('%s: the place for the stubs is not empty' % self.name)
        self.d += bytes(max(0, p.room - len(self.d)))
        main = self.new_table(p.table)
        special = {}
        for high, targets in ((p.high, p.high_table), (IOP_EE if self.name == 'iop' else (), IOP_EE_TABLE)):
            if high:
                t = self.new_table(targets)
                for a in high:
                    if a not in self.channel(17):
                        raise SystemExit('%s: no high address write at %x' % (self.name, a))
                    follow = min(w for w in writes if w > a)
                    if follow - a > 0x80:
                        raise SystemExit('%s: no address write behind %x' % (self.name, a))
                    special[follow] = t
                    self.put(a, LNOP)
        if p.spare:
            routine = self.routine(main)
        else:
            self.save = self.at
            self.at += 32
        for a in writes:
            if self.name == 'iop' and a in IOP_BUFFERS:
                self.at += 48                               # the port knows where the tables of the later programs are
                continue
            if a not in p.lists and p.spare:
                self.short_stub(a, main, routine)
            elif a not in p.lists:
                self.stub(a, special.get(a, main))
        if self.name == 'spu2':
            for a in SOUND_BASE:
                if self.word(a) & ~0x7F != 0x82 << 23 | 0xE000 << 7:
                    raise SystemExit('no sound buffer constant at %x' % a)
                self.put(a, self.word(a) + (0x1000 << 7))
            for a, store in LIST_BASE.items():
                if self.word(a) & ~0x7F != relative(0x047, 0, a, store):
                    raise SystemExit('no list base store at %x' % a)
                self.stub(a, main, store)
        end = self.at + 127 & ~127
        if end > p.room:
            raise SystemExit('%s: stubs end at %x' % (self.name, end))
        del self.d[max(end, p.size):]
        return self


def run(d, pc, regs, stop):
    """Run a stub. Knows only the instructions that stubs use. Returns the channel writes."""
    out = []
    mask = (1 << 128) - 1

    def words(v):
        return [v >> 96 - 32 * i & 0xFFFFFFFF for i in range(4)]

    def join(w):
        return sum((x & 0xFFFFFFFF) << 96 - 32 * i for i, x in enumerate(w))

    for _ in range(40):
        if pc == stop:
            return out
        w = struct.unpack_from('>I', d, pc)[0]
        t, a, b, op9, op11 = w & 127, w >> 7 & 127, w >> 14 & 127, w >> 23, w >> 21
        near = pc + (((w >> 7 & 0xFFFF) ^ 0x8000) - 0x8000) * 4 & 0x3FFFC
        pc += 4
        if op9 == 0x064:
            pc = near
        elif op9 == 0x066:
            regs[t], pc = pc << 96, near
        elif op11 == 0x1A8:
            pc = regs[a] >> 96 & 0x3FFFC
        elif w >> 24 == 0x04:
            assert not w >> 14 & 0x3FF
            regs[t] = regs[a]
        elif op9 == 0x047:
            d[near & ~15:(near & ~15) + 16] = regs[t].to_bytes(16, 'big')
        elif op9 == 0x067:
            regs[t] = int.from_bytes(d[near & ~15:(near & ~15) + 16], 'big')
        elif w >> 25 == 0x21:
            regs[t] = join([w >> 7 & 0x3FFFF] * 4)
        elif op11 == 0x079:
            n = -b & 63
            regs[t] = join([x >> n if n < 32 else 0 for x in words(regs[a])])
        elif op11 == 0x07B:
            regs[t] = join([x << (b & 63) for x in words(regs[a])])
        elif op11 == 0x0C0:
            regs[t] = join([x + y for x, y in zip(words(regs[a]), words(regs[b]))])
        elif op11 == 0x1C4:
            q = (regs[a] >> 96) + (regs[b] >> 96) & 0x3FFF0
            regs[t] = int.from_bytes(d[q:q + 16], 'big')
        elif op11 == 0x1DC:
            n = (regs[b] >> 96 & 15) * 8
            regs[t] = (regs[a] << n | regs[a] >> 128 - n) & mask
        elif op11 == 0x10D:
            out.append((a, regs[t] >> 96))
        else:
            raise SystemExit('unknown instruction %08x' % w)
    raise SystemExit('stub does not end')


def expected(targets, x):
    v = targets.get(x >> 28)
    return (0xF0000000 if v is None or isinstance(v, str) else v) + (x & 0xFFFFFFF) & 0xFFFFFFFF


def check(image, rng):
    """Run every stub with random registers and compare with the maps; compare all other words with the original."""
    p = image.p
    size = p.size
    changed = {a for a in range(0, size, 4) if image.d[a:a + 4] != image.old[a:a + 4]}
    allowed = set(image.sites) | set(p.high) | (set(IOP_EE) if image.name == 'iop' else set())
    allowed |= set(SOUND_BASE) if image.name == 'spu2' else set()
    outside = {a for a in changed if a not in allowed and not p.stubs <= a < image.at}
    if outside or not allowed <= changed:
        raise SystemExit('%s: unexpected changes' % image.name)
    tables = {}
    for site, (kind, x, tab) in image.sites.items():
        tables.setdefault(tab, []).append(site)
    order = [p.table] + ([p.high_table] if p.high else []) + ([IOP_EE_TABLE] if image.name == 'iop' else [])
    maps = dict(zip(sorted(tables), order))
    if len(maps) != len(order):
        raise SystemExit('%s: a table is not used' % image.name)
    runs = 0
    for site, (kind, x, tab) in image.sites.items():
        for n in range(16):
            d = bytearray(image.d) + bytes(0x40000 - len(image.d))
            regs = [rng.getrandbits(128) for _ in range(128)]
            regs[x] = regs[x] & (1 << 124) - 1 | n << 124
            before = list(regs)
            out = run(d, site, regs, site + 4)
            want = expected(maps[tab], before[x] >> 96)
            got = out if kind == 'channel' else [(18, int.from_bytes(d[kind:kind + 4], 'big'))]
            for spare in p.spare:
                regs[spare] = before[spare]
            if regs != before or got != [(18, want)] or (kind != 'channel' and out):
                raise SystemExit('%s: stub of %x is wrong' % (image.name, site))
            runs += 1
    return runs


TRACE_RING, TRACE_INDEX = 0x3F400, 0x3F800                  # 32 addresses, then 32 places behind the branch; index


def trace(image):
    """Test help (TRACE_IOP=1): the I/O program remembers its last 32 transfer addresses. Each stub's channel write becomes
    a call of one routine, which uses the stub's two saved registers."""
    start, end = image.at, len(image.d)
    def d_form(op, t, a, imm):
        return op << 24 | (imm & 0x3FF) << 14 | a << 7 | t
    calls = [a for a in range(image.p.stubs, start, 4) if image.word(a) & 0xFFFFFF80 == 0x10D << 21 | 18 << 7]
    groups = {}
    for c in calls:
        b = image.word(c) & 127
        a = image.word(c + 4) & 127                         # the first reload is register a
        groups.setdefault((a, b), []).append(c)
    at = image.p.size                                       # between the program and the stubs
    for (a, b), places in groups.items():
        code = [(0x041, a, TRACE_INDEX + 16), 0x10D << 21 | 18 << 7 | b, (0x061, a, TRACE_INDEX), d_form(0x1C, a, a, 16),
                d_form(0x14, a, a, 0x1F0), (0x041, a, TRACE_INDEX), d_form(0x24, b, a, (TRACE_RING - 0x40000) >> 4),
                (0x061, b, TRACE_INDEX + 16), d_form(0x24, b, a, (TRACE_RING + 0x200 - 0x40000) >> 4), 0x1A8 << 21 | b << 7]
        if at + 4 * len(code) > image.p.stubs or any(image.d[at:at + 4 * len(code)]):
            raise SystemExit('no room for the trace routines: %x %x' % (at, end))
        for i, w in enumerate(code):
            image.put(at + 4 * i, w if isinstance(w, int) else w[0] << 23 | (w[2] >> 2 & 0xFFFF) << 7 | w[1])
        for c in places:
            image.put(c, relative(0x066, a, c, at))
        at += 4 * len(code)
    print('       trace: %d transfers' % len(calls))


def add_segment(elf, address, data):
    """Append a read-only data segment. The program headers move to the end of the file to make room for one more."""
    elf = bytearray(elf)
    offset_, = struct.unpack_from('>Q', elf, 32)
    count, = struct.unpack_from('>H', elf, 56)
    heads = bytes(elf[offset_:offset_ + 56 * count])
    elf += bytes(-len(elf) % 0x10000)
    at = len(elf)
    elf += data
    elf += bytes(-len(elf) % 16)
    struct.pack_into('>Q', elf, 32, len(elf))
    struct.pack_into('>H', elf, 56, count + 1)
    parts = [heads[i:i + 56] for i in range(0, len(heads), 56)]
    parts.append(struct.pack('>IIQQQQQQ', 1, 4, at, address, address, len(data), len(data), 0x10000))
    elf += b''.join(sorted(parts, key=lambda s: struct.unpack_from('>Q', s, 16)[0]))
    return elf


def main():
    elf = bytearray(open(sys.argv[1], 'rb').read())
    segments = h.load(sys.argv[1])
    read = h.reader(segments)
    heads, = struct.unpack_from('>Q', elf, 32)

    def place(va):
        for i in range(struct.unpack_from('>H', elf, 56)[0]):
            _, _, off, v, _, size, _, _ = struct.unpack_from('>IIQQQQQQ', elf, heads + 56 * i)
            if v <= va < v + size:
                return off + va - v
        raise SystemExit('%x is not in the file' % va)

    rng, area, moved = random.Random(1), bytearray(), {}
    for name, p in PROGRAMS.items():
        image = Image(name, read(p.start, p.size)).patch()
        runs = check(image, rng)
        if name == 'iop' and os.environ.get('TRACE_IOP'):
            trace(image)
        if len(image.d) == p.size:
            elf[place(p.start):place(p.start) + p.size] = image.d
            new = p.start
        else:
            area += bytes(-len(area) % 128)
            new = NEW_AREA + len(area)
            area += image.d
            moved[p.start, p.start + p.size] = new, new + len(image.d)
        print('%-6s at %#x, %#x bytes, %d stubs at %#x..%#x, %d runs right' % (
            name, new, len(image.d), len(image.sites), p.stubs, image.at, runs))
        for a, what in image.later:
            print('       later: %#x = %s (was %s)' % (new + a, what, LATER[what]))

    # The emulator finds a program through (start, end) pairs.
    pairs = 0
    for lo, data in ((0x930F00, read(0x930F00, 0x20000)),):
        for i in range(0, len(data) - 15, 8):
            new = moved.get(struct.unpack_from('>QQ', data, i))
            if new:
                struct.pack_into('>QQ', elf, place(lo + i), *new)
                pairs += 1
    if struct.unpack('>QQ', read(LIMIT - 8, 16)) != (FIRST, 0x930F00):
        raise SystemExit('the limits of the program area are not at %#x' % LIMIT)
    struct.pack_into('>Q', elf, place(LIMIT), NEW_AREA + len(area))
    print('%d programs moved, %d pointer pairs changed, new segment %#x..%#x' % (
        len(moved), pairs, NEW_AREA, NEW_AREA + len(area)))
    open(sys.argv[2], 'wb').write(add_segment(elf, NEW_AREA, area))


if __name__ == '__main__':
    main()
