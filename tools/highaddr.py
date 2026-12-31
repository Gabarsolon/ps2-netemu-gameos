"""List ps2_netemu's segment map and where its code builds addresses at or above 4 GiB.

Usage: python highaddr.py <decrypted ps2_netemu.elf> [segment name]

Follows constants through straight-line code (li, lis, addi, addis, ori, oris, rldicr, rldicl, rldimi, mr,
or, add). It does not follow them through memory, calls or joins, and it does not see addresses in the code
the recompiler generates. Also counts loads and stores that use a fixed address without a base register.
Give a segment name to list its sites. Table addresses are for the build named in docs/FEASIBILITY.md.
"""
import collections
import struct
import sys

SEGMAP, SEGMENTS = 0x934238, 35
M64 = (1 << 64) - 1
KERNEL_END, CODE_END = 0x16000, 0x2903B4


def load(path):
    blob = open(path, "rb").read()
    phoff = struct.unpack(">Q", blob[0x20:0x28])[0]
    count = struct.unpack(">H", blob[0x38:0x3A])[0]
    out = []
    for i in range(count):
        kind, flags, off, va, _pa, fsize, _ms, _al = struct.unpack(
            ">IIQQQQQQ", blob[phoff + i * 0x38:phoff + (i + 1) * 0x38])
        if kind == 1:
            out.append((va, blob[off:off + fsize], flags & 1))
    return out


def reader(segs):
    def read(va, size):
        for base, data, _x in segs:
            if base <= va < base + len(data):
                return data[va - base:va - base + size]
        return b"\0" * size
    return read


def segments(read):
    """The emulator's segment map: effective address, virtual address, name. A segment is 256 MiB."""
    out = []
    for i in range(SEGMENTS):
        name_at, ea, va = struct.unpack(">QQQ", read(SEGMAP + i * 0x20, 24))
        out.append((ea, va, read(name_at, 24).split(b"\0")[0].decode("latin1")))
    return out


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def rotl(v, n):
    return ((v << n) | (v >> (64 - n))) & M64 if n else v


def scan(words, base):
    """Yield (address, value) for each known constant >= 4 GiB when it is produced."""
    reg = {}
    for i, w in enumerate(words):
        op, d, a, b = w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31
        dst, val = None, None
        if op in (14, 15):
            imm = s16(w & 0xFFFF) << (16 if op == 15 else 0)
            dst = d
            val = imm & M64 if a == 0 else (reg[a] + imm) & M64 if a in reg else None
        elif op in (24, 25):
            dst = a
            val = reg[d] | (w & 0xFFFF) << (16 if op == 25 else 0) if d in reg else None
        elif op == 30:
            dst, kind = a, w >> 2 & 7
            sh, mb = b | (w >> 1 & 1) << 5, (w >> 6 & 31) | (w >> 5 & 1) << 5
            if d in reg and kind in (0, 1, 2, 3):
                r = rotl(reg[d], sh)
                if kind == 0:
                    val = r & (M64 >> mb)
                elif kind == 1:
                    val = r & (M64 << (63 - mb)) & M64
                elif kind == 2:
                    val = r & (M64 >> mb) & (M64 << sh) & M64
                elif a in reg and mb <= 63 - sh:
                    mask = (M64 >> mb) & (M64 << sh) & M64
                    val = r & mask | reg[a] & ~mask & M64
        elif op == 31:
            xo = w >> 1 & 0x3FF
            if xo == 444:
                dst, val = a, reg[d] | reg[b] if d in reg and b in reg else None
            elif xo & 0x1FF == 266:
                dst, val = d, (reg[a] + reg[b]) & M64 if a in reg and b in reg else None
            else:                       # unknown result: forget both possible targets
                reg.pop(d, None)
                reg.pop(a, None)
        elif op in (18, 16, 19):        # branch: calls clobber volatiles, others end the block
            if op == 18 and w & 1:
                for r in (0, *range(3, 13)):
                    reg.pop(r, None)
            elif op != 16:
                reg.clear()
        elif op in (20, 21, 23, 28, 29):
            reg.pop(a, None)
        elif op in (32, 33, 34, 35, 40, 41, 42, 43, 58, 7, 8, 12, 13):
            reg.pop(d, None)
        if dst is not None:
            if val is None:
                reg.pop(dst, None)
            else:
                reg[dst] = val
                if val >> 32 and val >> 32 != 0xFFFFFFFF:
                    yield base + i * 4, val


def fixed(words, base):
    """Yield (address, displacement) for D-form loads and stores with no base register."""
    for i, w in enumerate(words):
        op = w >> 26
        if (32 <= op <= 55 or op in (58, 62)) and w >> 16 & 31 == 0:
            disp = s16(w & (0xFFFC if op in (58, 62) else 0xFFFF))
            yield base + i * 4, disp


def main():
    segs = load(sys.argv[1])
    want = sys.argv[2] if len(sys.argv) > 2 else None
    table = segments(reader(segs))
    found, below, low = collections.defaultdict(list), 0, 0
    for base, blob, execute in segs:
        if not execute:
            continue
        words = struct.unpack(">%dI" % (len(blob) // 4), blob[:len(blob) // 4 * 4])
        for at, val in scan(words, base):
            for ea, _va, name in table:
                if ea >> 28 == val >> 28 and ea >= 1 << 32:
                    found[name].append((at, val))
                    break
        for at, disp in fixed(words, base):
            if KERNEL_END <= at < CODE_END:
                below += disp < 0
                low += disp >= 0
    print("%-12s %-16s %-14s %s" % ("segment", "effective", "virtual", "code sites"))
    for ea, va, name in table:
        print("%-12s %#-16x %#-14x %s" % (name, ea, va, len(found[name]) if ea >= 1 << 32 else "-"))
    print("fixed addresses in the main code: %d below zero, %d at 0..0x7fff" % (below, low))
    if want:
        for at, val in found[want]:
            print("%#x -> %#x" % (at, val))


if __name__ == "__main__":
    main()
