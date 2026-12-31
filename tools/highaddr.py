"""Find where ps2_netemu builds addresses at or above 4 GiB that belong to its guest memory map.

Usage: python highaddr.py <decrypted ps2_netemu.elf> [region name]

Follows constants through straight-line code (li, lis, addi, addis, ori, oris, rldicr, rldicl, rldimi, mr,
or, add) and also lists 8-byte values in the data segments. It does not follow constants through memory,
calls or joins, and it does not see addresses the recompiler puts into the code it generates.
Give a region name to list every site of that region.
"""
import collections
import struct
import sys

TABLE, RECORDS = 0x930FE8, 36
M64 = (1 << 64) - 1
KERNEL_END = 0x16000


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


def regions(read):
    out = []
    for i in range(RECORDS):
        rec = TABLE + i * 0x30
        name_at, ea, obj = struct.unpack(">QQQ", read(rec, 24))
        size = struct.unpack(">I", read(obj + 0x10, 4))[0]
        if ea != 0xFFFFFF00000000 and ea >= 1 << 32:
            out.append((ea, ea + size, read(name_at, 32).split(b"\0")[0].decode("latin1")))
    return sorted(out)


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


def main():
    segs = load(sys.argv[1])
    want = sys.argv[2] if len(sys.argv) > 2 else None
    table = regions(reader(segs))

    def find(v):
        for lo, hi, name in table:
            if lo <= v < hi:
                return name
        return None

    code, data = collections.defaultdict(list), collections.defaultdict(list)
    for base, blob, execute in segs:
        if execute:
            words = struct.unpack(">%dI" % (len(blob) // 4), blob[:len(blob) // 4 * 4])
            for at, val in scan(words, base):
                name = find(val)
                if name:
                    code[name].append((at, val))
        else:
            for k, (val,) in enumerate(struct.iter_unpack(">Q", blob[:len(blob) // 8 * 8])):
                at = base + k * 8
                name = find(val) if val >> 32 else None
                if name and not TABLE <= at < TABLE + RECORDS * 0x30:
                    data[name].append((at, val))
    print("%-16s %-14s %6s %6s %6s" % ("region", "start", "code", "kernel", "data"))
    for lo, _hi, name in table:
        c = code[name]
        print("%-16s %#-14x %6d %6d %6d" % (name, lo, sum(a >= KERNEL_END for a, _ in c),
                                            sum(a < KERNEL_END for a, _ in c), len(data[name])))
    if want:
        for title, found in (("code", code[want]), ("data", data[want])):
            for at, val in found:
                print("%s %#x -> %#x" % (title, at, val))


if __name__ == "__main__":
    main()
