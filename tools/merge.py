"""Put the patched emulator and the port into one GameOS program.

Usage: python merge.py <output of kcalls.py> <port ELF> <out.elf> [--rpcs3]

Keeps the port's segments, entry point and process parameters, and adds the emulator's segments at their own addresses,
the two code caches as executable segments and the lookup tables as data (see test3_codecache for why this works).
0..0xffff, the first page of the emulator, is left out: a process has no memory there.
--rpcs3 marks code as writable. RPCS3 needs that to let the recompilers write; a console would load it as data.
"""
import struct
import sys

CODE, DATA, READ = 0x400005, 0x600006, 0x400004
PAGE = 0x10000
NEVER = (0x17000, 0x18F00)                                  # page table code of the emulator's old kernel, never runs here
# address, size, flags of memory that starts as zeros. A segment needs some bytes in the file.
AREAS = ((0x04000000, 0x2000000, DATA), (0x10000000, 0x2000000, CODE), (0x13C00000, 0x400000, DATA),
         (0x18000000, 0x400000, CODE), (0x1C000000, 0x400000, DATA),
         (0x0E000000, 0x400000, DATA),                      # heaps of the emulator's own menu
         (0x00800000, 0x20000, DATA))                       # stack for the handlers of hardware registers, top 0x810000


def headers(blob):
    off, = struct.unpack_from(">Q", blob, 0x20)
    count, = struct.unpack_from(">H", blob, 0x38)
    return [list(struct.unpack_from(">IIQQQQQQ", blob, off + i * 56)) for i in range(count)]


def insert(emu, port):
    """Copies the port's code for the emulator (port/source/ipu.S) into it. Its head says where to, and which places branch to it."""
    at = port.index(b"EMUCODE1")
    to, size, count = struct.unpack_from(">III", port, at + 8)
    branches = [struct.unpack_from(">II", port, at + 24 + i * 8) for i in range(count)]
    code = port[at + 24 + count * 8:][:size]
    first = next(p for p in headers(emu) if p[0] == 1 and p[3] == 0)
    assert NEVER[0] <= to and to + size <= NEVER[1], "the code does not fit"
    emu[first[2] + to:first[2] + to + size] = code
    for a, entry in branches:
        struct.pack_into(">I", emu, first[2] + a, 0x48000000 | (to + entry - a) & 0x3FFFFFC)
    print("%d bytes of code at %#x, %d branches" % (size, to, count))


def main():
    emu, port, rpcs3 = bytearray(open(sys.argv[1], "rb").read()), open(sys.argv[2], "rb").read(), "--rpcs3" in sys.argv
    insert(emu, port)
    # The program headers must stay right behind the ELF header: a SELF's own header covers everything up to them, and
    # the console freezes when that gets large. One page in front of the port's file makes room.
    out = bytearray(port[:64].ljust(PAGE, b"\0") + port)
    segs = [p for p in headers(port) if not (p[0] == 1 and p[6] == 0)]
    for p in segs:
        p[2] += PAGE

    def add(va, flags, data, size):
        out.extend(bytes(-len(out) % PAGE + va % PAGE))
        segs.append([1, flags, len(out), va, va, len(data), size, PAGE])
        out.extend(data)

    for kind, flags, off, va, _pa, fsize, msize, _al in headers(emu):
        if kind != 1:
            continue
        data = emu[off:off + fsize]
        if va == 0:
            va, data, msize = PAGE, data[PAGE:], msize - PAGE
        add(va, CODE if flags & 1 else DATA, data or bytes(128), msize)
    for va, size, flags in AREAS:
        add(va, flags, bytes(128), size)

    load = sorted((p for p in segs if p[0] == 1), key=lambda p: p[3])
    for a, b in zip(load, load[1:]):
        assert (a[3] + a[6] + PAGE - 1) // PAGE <= b[3] // PAGE, "%x and %x share a page" % (a[3], b[3])
    segs = load + [p for p in segs if p[0] != 1]
    if rpcs3:
        for p in load:
            if p[1] & 1:
                p[1] |= 2
    out.extend(bytes(-len(out) % 16))
    struct.pack_into(">QQ", out, 0x20, 64, 0)                # no sections
    struct.pack_into(">HHHHH", out, 0x36, 56, len(segs), 64, 0, 0)
    for i, p in enumerate(segs):
        struct.pack_into(">IIQQQQQQ", out, 64 + i * 56, *p)
    open(sys.argv[3], "wb").write(out)
    print("%d segments, %.1f MiB of memory, file %.1f MiB" % (len(load), sum(p[6] for p in load) / 2**20, len(out) / 2**20))


if __name__ == "__main__":
    main()
