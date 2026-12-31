"""Check whether PS2 address ranges stay apart when only some address bits are kept.

Usage: python window.py

The emulator's recompiler clears the upper half of each PS2 address before an access. If it cleared more bits,
the whole PS2 address space would fit in a smaller window. This lists which ranges would then share a 64 KiB page
although they are different things. "faults" ranges must stay unmapped, so that an access can be caught.
"""
PAGE = 0x10000
MIB = 1 << 20
RANGES = [                      # name, PS2 address, size, what has to be there
    ("RAM", 0x00000000, 32 * MIB, "ram"),
    ("registers", 0x10000000, 0x0FC00000, "faults"),
    ("ROM", 0x1FC00000, 4 * MIB, "rom"),
    ("RAM, uncached", 0x20000000, 32 * MIB, "ram"),
    ("RAM, uncached accelerated, from 1 MiB", 0x30100000, 31 * MIB, "ram"),
    ("scratchpad", 0x70000000, 0x4000, "scratchpad"),
    ("RAM, kernel", 0x80000000, 32 * MIB, "ram"),
    ("ROM, kernel", 0x9FC00000, 4 * MIB, "rom"),
    ("RAM, kernel uncached", 0xA0000000, 32 * MIB, "ram"),
    ("EE registers, kernel", 0xB0000000, 0x10000, "faults"),
    ("GS registers, kernel", 0xB2000000, 0x2000, "faults"),
    ("IOP side, kernel", 0xBA000000, 0x05C00000, "faults"),
    ("ROM, kernel uncached", 0xBFC00000, 4 * MIB, "rom"),
    ("kernel area at the top", 0xFFFF8000, 0x8000, "top"),
]


def pages(address, size, mask):
    first = address & mask
    return first // PAGE, (first + size - 1) // PAGE


def main():
    for mask in (0x1FFFFFFF, 0x3FFFFFFF, 0x7FFFFFFF):
        print("keep %#010x, window %d MiB" % (mask, (mask + 1) // MIB))
        clean = True
        for i, (name, address, size, kind) in enumerate(RANGES):
            for other, address2, size2, kind2 in RANGES[i + 1:]:
                a, b = pages(address, size, mask), pages(address2, size2, mask)
                if kind != kind2 and a[0] <= b[1] and b[0] <= a[1]:
                    clean = False
                    print("  %s / %s" % (name, other))
        if clean:
            print("  no overlaps")


if __name__ == "__main__":
    main()
