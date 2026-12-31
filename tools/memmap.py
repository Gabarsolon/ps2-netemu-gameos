"""Print ps2_netemu's built-in guest memory map and what it costs in main memory.

Usage: python memmap.py <decrypted ps2_netemu.elf>

The table address is for the build whose ELF entry is 0x14 and TOC is 0x751280.
"""
import struct
import sys

TABLE = 0x930FE8      # 36 records of 0x30 bytes
RECORDS = 36
APP_LIMIT = 213 << 20  # usual main memory for a GameOS game process; not measured here


def main():
    blob = open(sys.argv[1], "rb").read()
    phoff = struct.unpack(">Q", blob[0x20:0x28])[0]
    count = struct.unpack(">H", blob[0x38:0x3A])[0]
    loads = []
    for i in range(count):
        kind, _fl, off, va, _pa, fsize, msize, _al = struct.unpack(
            ">IIQQQQQQ", blob[phoff + i * 0x38:phoff + (i + 1) * 0x38])
        if kind == 1:
            loads.append((va, off, fsize, msize))

    def read(va, size):
        for base, off, fsize, _msize in loads:
            if base <= va < base + fsize:
                return blob[off + va - base:off + va - base + size]
        return b"\0" * size

    def u64(va):
        return struct.unpack(">Q", read(va, 8))[0]

    backing = {}
    print("%-16s %-18s %-10s %s" % ("name", "effective address", "size", "backing"))
    for i in range(RECORDS):
        rec = TABLE + i * 0x30
        name = read(u64(rec), 32).split(b"\0")[0].decode("latin1")
        obj = u64(rec + 0x10)
        size = struct.unpack(">I", read(obj + 0x10, 4))[0]
        ea = u64(rec + 8)
        if ea == 0xFFFFFF00000000:
            print("%-16s %-18s %-10s %x" % (name, "set at boot", "set at boot", obj))
            continue
        backing[obj] = (name, size)
        print("%-16s %-18s %-10s %x" % (name, "%#x" % ea, "%#x" % size, obj))

    image = max(va + msize for va, _off, _fs, msize in loads)
    objects = sum(size for _name, size in backing.values())
    total = image + objects
    mib = 1 << 20
    print("\nimage incl. bss  %6.1f MiB" % (image / mib))
    print("backing objects  %6.1f MiB (%d, each counted once)" % (objects / mib, len(backing)))
    print("total            %6.1f MiB" % (total / mib))
    print("over 213 MiB by  %6.1f MiB, before USB, disk and stack buffers" % ((total - APP_LIMIT) / mib))


if __name__ == "__main__":
    main()
