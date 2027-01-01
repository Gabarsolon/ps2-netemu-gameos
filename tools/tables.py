"""Move the EE lookup tables next to the code caches, so that the range at 0x20000000 stays free.

Usage: python tables.py <output of ps2window.py> <output.elf>

  RAM part  0x20000000  ->  0x04000000     entry = base + (PS2 address & 0x0ffffffc)
  ROM part  0x2fc00000  ->  0x13c00000

Sony's liblv2 takes the two lowest free 256 MiB ranges when a process starts. With the tables at their old place the
second one is 0x40000000, which the PS2 window needs. The caches themselves stay where they are: 0x10000000 and
0x18000000 become executable program segments (see test3_codecache).

Most code adds the base, which it reads from one variable. The handlers written in assembly merge it with "rlwimi", which
only works while the base has no bits in common with the address:
  ld rX,base ; ... ; rlwimi rX,rPC,0,4,29       becomes       ... ; rlwinm rX,rPC,0,4,29 ; addis rX,rX,base
"""
import random
import struct
import sys

import fixedaddr as f
import highaddr as h

OLD, NEW, ROM = 0x20000000, 0x04000000, 0x0FC00000
CODE = (*range(0x15E00, 0x16000, 4), *range(0x184710, 0x187F00, 4))      # with the handlers that rebase.py moved
LIS, ADDIS = 15 << 26, 15 << 26
# where the tables are cleared, and where an entry is cleared through "addis r20,r22,base"
BUILT = {0x182ACC: (LIS | 9 << 21, OLD, NEW), 0x182B04: (LIS | 9 << 21, OLD + ROM, NEW + ROM),
         0x182430: (ADDIS | 20 << 21 | 22 << 16, OLD, NEW)}


def call(va, to):
    return 18 << 26 | to - va & 0x3FFFFFC | 1


# The recompiler emits the same lookup for a jump through a register:  ld rX,base ; rlwimi rX,rPC,0,4,29 ; lwzx rX,0,rX
# It now emits  rlwinm rX,rPC,0,4,29 ; addis rX,rX,base ; lwzx rX,0,rX.  Each emitter takes the operands in r3 to r7.
LD, RLWIMI, RLWINM, EMIT_ADDIS, NOP = 0x1B7080, 0x1DDA40, 0x1DD8B0, 0x1C6EAC, 0x60000000
PC_REGISTER = 0x80953A54                                                    # lwz r4,0x3a54(r21)
EMITTED = {
    0x17D63C: (0xA222B266, 0x38E0001D),                                     # lhz r17,low half of the address  ->  li r7,29
    0x17D644: (0x7E250734, PC_REGISTER),                                    # extsh r5,r17
    0x17D64C: (0x38800000, 0x38A00000),                                     # li r4,0  ->  li r5,0
    0x17D650: (0x38C000D3, 0x38C00004),                                     # li r6,0xd3  ->  li r6,4
    0x17D654: (call(0x17D654, LD), call(0x17D654, RLWINM)),
    0x17D65C: (0x38E0001D, NOP),
    0x17D660: (PC_REGISTER, 0x7FE4FB78),                                    # ->  mr r4,r31
    0x17D664: (0x38A00000, 0x38A00000 | NEW >> 16),
    0x17D668: (0x38C00004, NOP),
    0x17D670: (call(0x17D670, RLWIMI), call(0x17D670, EMIT_ADDIS)),
}

# Generated blocks leave through "blta cr2,handler" when a PS2 event is due. That instruction has 16 bits for the address,
# which was enough for the handlers' old place at 0x3800 but is not for 0x15e00 (rebase.py). When the finished block is
# about to be placed, this turns every such jump into a relative one, to a "ba handler" that it adds at the block's end.
LENGTH_STORE, FAR_JUMPS = 0x1B0448, 0x15F60                                 # r30 - 12304: length, then the words
FAR_JUMPS_CODE = (
    0x2C080000,                                                             # cmpwi  r8,0
    0x41820000,                                                             # beq    done (distance below)
    0x393E0000 | -12300 & 0xFFFF,                                           # addi   r9,r30,-12300
    0x550A103A, 0x7D4A4A14,                                                 # slwi   r10,r8,2 ; add r10,r10,r9
    0x81690000,                                                             # next: lwz r11,0(r9)
    0x6D6C4000,                                                             # xoris  r12,r11,0x4000
    0x558C078A,                                                             # rlwinm r12,r12,0,30,5
    0x2C0C0002,                                                             # cmpwi  r12,2        a bc with AA=1, LK=0?
    0x40820000 | 13 * 4,                                                    # bne    skip
    0x550C103A, 0x7D8CF214,                                                 # slwi   r12,r8,2 ; add r12,r12,r30
    0x5560043A, 0x64004801, 0x60000002,                                     # rlwinm r0,r11,0,16,29 ; ba 0x10000 | address
    0x900C0000 | -12300 & 0xFFFF,                                           # stw    r0,-12300(r12)
    0x39080001,                                                             # addi   r8,r8,1
)


def far_jumps():
    """The code above, with the parts that depend on its length."""
    code = list(FAR_JUMPS_CODE)
    code += [0x398C0000 | -12300 & 0xFFFF, 0x7C096050,                      # addi r12,r12,-12300 ; subf r0,r9,r12
             0x0D007FFC,                                                    # twgti  r0,0x7ffc    the block is too long
             0x500B043E, 0x91690000,                                        # rlwimi r11,r0,0,16,31 ; stw r11,0(r9)
             0x39290004, 0x7C295040]                                        # skip: addi r9,r9,4 ; cmpld r9,r10
    code += [0x41800000 | 5 * 4 - len(code) * 4 & 0xFFFC]                   # blt    next
    code[1] = 0x41820000 | (len(code) - 1) * 4                              # beq    done
    code += [0x911E0000 | -12304 & 0xFFFF, 0x79050020]                      # done: stw r8,-12304(r30) ; clrldi r5,r8,32
    return code + [18 << 26 | LENGTH_STORE + 4 - (FAR_JUMPS + len(code) * 4) & 0x3FFFFFC]


def is_base(va, w, reg):
    """Loads the variable that holds the base, through r2 or r12?"""
    base = {2: 0x751280, 12: f.BASE}.get(w >> 16 & 31)
    return w >> 26 == 58 and w >> 21 & 31 == reg and base and base + h.s16(w & 0xFFFC) == f.moved(0x3798)


def run(words, seed, base):
    """Registers after a straight piece of code. Unknown instructions give a value that depends on their inputs only."""
    rng = random.Random(seed)
    reg = {n: rng.getrandbits(32) for n in range(32)} | {2: 0x751280, 12: f.BASE}
    entry = lambda a: hash(("memory", seed, a))
    for w in words:
        op, d, a, b = w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31
        ea = (reg[a] if a else 0) + h.s16(w & 0xFFFC)
        if op == 58 or op == 32:
            reg[d] = base if ea == f.moved(0x3798) else entry(ea)
            if (op, d) == (32, 14):
                reg[d] &= 0xFFFFFFFF
        elif w & 0xFC0007FE == 0x7C00002E:                                          # lwzx, of a table entry
            reg[d] = entry((reg[a] if a else 0) + reg[b] - base)
        elif op == 20:
            reg[a] = reg[a] & 0xF0000003 | reg[d] & 0x0FFFFFFC
        elif op == 21 and w & 0xFFFF == 4 << 6 | 29 << 1:
            reg[a] = reg[d] & 0x0FFFFFFC
        elif op == 14 or op == 15:
            reg[d] = (reg[a] if a else 0) + (h.s16(w & 0xFFFF) << (16 if op == 15 else 0))
        elif op == 31 and w >> 1 & 0x3FF == 467:
            reg["spr", w >> 11 & 0x3FF] = reg[d]
        elif op == 19:
            reg["branch"] = reg["spr", 0x120]
        else:
            assert op in (2, 3, 21, 24, 31), hex(w)
            compare = op in (2, 3) or op == 31 and w >> 1 & 0x3FF in (0, 32)        # rD is not a register there
            value = hash((w, 0 if compare else reg[d], reg[a], reg[b]))
            for r in f.written(w) or (("flags", w),):
                reg[r] = value
    return reg


def main():
    segs = h.load(sys.argv[1])
    read = h.reader(segs)
    word = lambda va: struct.unpack(">I", read(va, 4))[0]
    base = f.moved(0x3798)
    new = {}
    for va, (w, old, to) in BUILT.items():
        assert word(va) == w | old >> 16, hex(va)
        new[va] = w | to >> 16
    merges = [va for va in CODE if word(va) & 0xFC00FFFF == 20 << 26 | 4 << 6 | 29 << 1]
    assert len(merges) == 11
    for va, (old, to) in EMITTED.items():
        assert word(va) == old, hex(va)
        new[va] = to
    assert word(LENGTH_STORE) == 0x911ECFF0
    new[LENGTH_STORE] = 18 << 26 | FAR_JUMPS - LENGTH_STORE & 0x3FFFFFC
    for i, w in enumerate(far_jumps()):
        assert word(FAR_JUMPS + i * 4) == 0 and FAR_JUMPS + i * 4 < 0x16000
        new[FAR_JUMPS + i * 4] = w
    spans = []
    for at in merges:
        reg, pc = word(at) >> 16 & 31, word(at) >> 21 & 31
        body = [21 << 26 | pc << 21 | reg << 16 | 4 << 6 | 29 << 1, ADDIS | reg << 21 | reg << 16 | NEW >> 16]
        if at == 0x186790:
            # The base is loaded in a detour of rebase.py. The rest of the handler moves into the padding behind it.
            rest = [word(va) for va in range(at + 4, 0x1867A4, 4)]
            assert rest == [0x7C20082E, 0x7C2903A6, 0x7C2803A6, 0x4E800420] and word(0x1867A4) == 0x60000000
            new.update(zip(range(at, 0x1867A8, 4), body + rest))
            spans.append((0x186780, 0x1867A8))
            continue
        load = at - 4
        while not is_base(load, word(load), reg):
            w = word(load)
            assert w >> 26 not in (16, 18, 19) and reg not in (w >> 16 & 31, w >> 11 & 31), hex(load)
            assert reg not in f.written(w) and at - load < 0x40, hex(load)
            load -= 4
        between = [word(va) for va in range(load + 4, at, 4)]
        new.update(zip(range(load, at + 4, 4), between + body))
        end = at + 4
        while word(end) != 31 << 26 | reg << 21 | reg << 11 | 23 << 1:              # lwzx rX,0,rX
            assert reg not in f.written(word(end)) and end - at < 0x18, hex(end)
            end += 4
        spans.append((load, end + 4))
    for start, end in spans:
        # the detour at 0x186780 loads r2 and the base, which is what run() starts with
        old = [word(va) for va in range(start, end, 4)]
        changed = [new.get(va, w) for va, w in zip(range(start, end, 4), old)]
        if start == 0x186780:
            old, changed = [0xE8220000 | f.moved(0x3798) - 0x751280 & 0xFFFF] + old[1:9], changed[1:]
        for seed in range(200):
            one, two = run(old, seed, OLD), run(changed, seed, NEW)
            assert one == two, "different result at %#x: %s" % (start, [k for k in one if one[k] != two.get(k)])
    blob = bytearray(open(sys.argv[1], "rb").read())
    phoff = struct.unpack_from(">Q", blob, 0x20)[0]
    text, data = [struct.unpack_from(">IIQQ", blob, phoff + i * 0x38)[2:] for i in range(2)]
    for va, w in new.items():
        struct.pack_into(">I", blob, text[0] + va - text[1], w)
    where = data[0] + base - data[1]
    assert struct.unpack_from(">Q", blob, where)[0] == OLD
    struct.pack_into(">Q", blob, where, NEW)
    open(sys.argv[2], "wb").write(blob)
    print("%d merges, %d built addresses, 1 variable, %d words changed" % (len(merges), len(BUILT), len(new)))


if __name__ == "__main__":
    main()
