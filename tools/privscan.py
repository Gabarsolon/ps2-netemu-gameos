"""Count the instructions in a PPC64 big-endian ELF that a GameOS user process may not execute.

Usage: python privscan.py <elf> [kernel_end_hex]

Addresses below kernel_end (default 0x16000 for ps2_netemu) are reported apart from the rest.
Works on every aligned word of the executable segments, so data that looks like an
instruction is counted too: treat a small count as "look at it", not as proof.
"""
import collections
import struct
import sys

SPR = {18: "DSISR", 19: "DAR", 22: "DEC", 25: "SDR1", 26: "SRR0", 27: "SRR1",
       272: "SPRG0", 273: "SPRG1", 274: "SPRG2", 275: "SPRG3", 1013: "DABR",
       1023: "PIR", 304: "HSPRG0", 305: "HSPRG1", 318: "LPCR", 152: "CTRL", 136: "CTRL(r)"}
X31 = {83: "mfmsr", 146: "mtmsr", 178: "mtmsrd", 274: "tlbiel", 306: "tlbie", 370: "tlbia",
       402: "slbmte", 434: "slbie", 498: "slbia", 566: "tlbsync", 851: "slbmfev",
       915: "slbmfee", 210: "mtsr", 242: "mtsrin", 595: "mfsr", 659: "mfsrin"}


def segments(blob):
    phoff = struct.unpack(">Q", blob[0x20:0x28])[0]
    count = struct.unpack(">H", blob[0x38:0x3A])[0]
    for i in range(count):
        kind, flags, off, va, _pa, fsize, _msize, _al = struct.unpack(
            ">IIQQQQQQ", blob[phoff + i * 0x38:phoff + (i + 1) * 0x38])
        if kind == 1 and flags & 1:
            yield off, va, fsize


def classify(word):
    op = word >> 26
    if op == 19 and word & 0x7FE == 18 << 1:
        return "rfid"
    if op != 31:
        return None
    xo = word >> 1 & 0x3FF
    if xo in X31 and not word & 1:
        return X31[xo]
    if xo in (339, 467):
        spr = (word >> 16 & 0x1F) | (word >> 6 & 0x3E0)
        if spr in SPR:
            return ("mfspr " if xo == 339 else "mtspr ") + SPR[spr]
    return None


def main():
    blob = open(sys.argv[1], "rb").read()
    kernel_end = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0x16000
    found = {"kernel": collections.defaultdict(list), "main": collections.defaultdict(list)}
    for off, va, size in segments(blob):
        words = struct.unpack(">%dI" % (size // 4), blob[off:off + size // 4 * 4])
        for i, word in enumerate(words):
            name = classify(word)
            if name:
                at = va + i * 4
                found["kernel" if at < kernel_end else "main"][name].append(at)
    for part, table in found.items():
        print(part)
        for name, sites in sorted(table.items()):
            print("  %-16s %4d  %s" % (name, len(sites), " ".join(hex(a) for a in sites[:6])))


if __name__ == "__main__":
    main()
