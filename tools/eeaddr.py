"""Show which PS2 address ranges EE code touches with addresses that are known from the code alone.

Usage: python eeaddr.py <file> [file ...]      PS2 executables (ELF) or BIOS images

In a BIOS image only KERNEL, EELOAD and OSDSYS are read, and only if they are stored uncompressed.
Follows lui, ori, addiu, daddiu, addu/daddu/or with $zero in a straight line. Addresses that come from memory,
from arguments or across jumps are not seen, so a range missing here is not proof that it is unused.
"""
import collections
import struct
import sys

LOADS = {32: 1, 33: 2, 34: 4, 35: 4, 36: 1, 37: 2, 38: 4, 39: 4, 55: 8, 30: 16, 26: 8, 27: 8, 49: 4, 54: 16}
STORES = {40: 1, 41: 2, 42: 4, 43: 4, 46: 4, 63: 8, 31: 16, 44: 8, 45: 8, 57: 4, 62: 16}


def parts(path):
    blob = open(path, "rb").read()
    if blob[:4] == b"\x7fELF":
        ph, = struct.unpack("<I", blob[28:32])
        for i in range(struct.unpack("<H", blob[44:46])[0]):
            kind, off, va, _pa, size, _mem, flags, _al = struct.unpack("<8I", blob[ph + i * 32:ph + i * 32 + 32])
            if kind == 1 and flags & 1:
                yield "program", va, blob[off:off + size]
        return
    at = blob.find(b"RESET\0\0\0\0\0")
    off = 0
    while at >= 0 and blob[at]:
        name = blob[at:at + 10].split(b"\0")[0].decode("latin1")
        size, = struct.unpack("<I", blob[at + 12:at + 16])
        if name in ("KERNEL", "EELOAD", "OSDSYS"):
            yield name, 0, blob[off:off + size]
        off += (size + 15) & ~15
        at += 16


def scan(code, base):
    """Yield (pc, address, 'r' or 'w') for accesses whose address is a known constant."""
    reg, clear = {0: 0}, False
    for i, (w,) in enumerate(struct.iter_unpack("<I", code[:len(code) // 4 * 4])):
        op, s, t, d = w >> 26, w >> 21 & 31, w >> 16 & 31, w >> 11 & 31
        imm = (w & 0xFFFF) - ((w & 0x8000) << 1)
        after, clear = clear, False
        if op == 15:
            reg[t] = (w & 0xFFFF) << 16
        elif op == 13:
            if s in reg:
                reg[t] = reg[s] | w & 0xFFFF
            else:
                reg.pop(t, None)
        elif op in (9, 25):
            if s in reg:
                reg[t] = (reg[s] + imm) & 0xFFFFFFFF
            else:
                reg.pop(t, None)
        elif op in LOADS or op in STORES:
            if s in reg and s:
                yield base + i * 4, (reg[s] + imm) & 0xFFFFFFFF, "r" if op in LOADS else "w"
            if op in LOADS and op not in (49, 54):
                reg.pop(t, None)
        elif op == 0:
            fn = w & 63
            if fn in (33, 45, 37) and s in reg and t in reg:
                reg[d] = (reg[s] | reg[t]) if fn == 37 else (reg[s] + reg[t]) & 0xFFFFFFFF
            elif fn in (8, 9):
                clear = True
            else:
                reg.pop(d, None)
        elif op in (2, 3):
            clear = True
        elif op in (8, 10, 11, 12, 14, 24, 28):
            reg.pop(t, None)
            reg.pop(d, None)
        elif op in (16, 17, 18):
            reg.pop(t, None)
        if after:
            reg = {}
        reg[0] = 0


def main():
    slot3 = collections.Counter()
    for path in sys.argv[1:]:
        for name, base, code in parts(path):
            count = collections.Counter(a >> 28 for _pc, a, _k in scan(code, base))
            print("%-28s %-8s %s" % (path.replace("\\", "/").split("/")[-1][:28], name,
                                     " ".join("%x:%d" % (n, c) for n, c in sorted(count.items()))))
            for _pc, a, _k in scan(code, base):
                if a >> 28 in (3, 7, 0xB):
                    slot3[(a >> 28, a & 0x0FFFF000, "BIOS" if name != "program" else "game")] += 1
    print("\naccesses in slot 3 (0x3, 0x7, 0xb), by 4 KiB page")
    for (n, page, who), c in sorted(slot3.items()):
        print("  %x%07x  %s  %d" % (n, page, who, c))


if __name__ == "__main__":
    main()
