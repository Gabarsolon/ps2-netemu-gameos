"""Glue for the sound and picture program and the video decoder, which run as SPU threads instead of raw SPUs.

Usage: python spuglue.py <spu-elf-gcc> <output header>

Nobody can reach the local store of an SPU thread from outside. A block of memory (the "shadow", 0x7f000000) stands in for it:
the main CPU and the I/O program use the shadow, and this glue, called from a few places in the two programs, moves what is
needed between the shadow and the local store. The header gets, for each program, the code and the branch for each place.
"""
import os
import re
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
SOURCE = os.path.join(HERE, '..', 'port', 'spu')
# program: where the glue goes, room, source, and places: address -> (what to do there, register, the word that is there)
SOUND = {
    **{a: ('count', r) for a, r in {0x1B8: 2, 0x754: 2, 0x8DC: 21, 0xABF4: 6, 0xB160: 49, 0xC30C: 72}.items()},
    **{a: ('read', r) for a, r in {0x7FC: 15, 0xEFF4: 81}.items()},
    **{a: ('record', r) for a, r in {0x684: 67, 0x6C4: 72, 0xAC40: 85, 0xB1A8: 85, 0xC358: 92}.items()},
    0x13F78: ('print', 2),                  # printf for debugging: stops the SPU until the main CPU has read the text
    0x16B00: ('picture', 80)}
IOP = {
    **{a: ('source', r) for a, r in {0x2F868: 82, 0x2F928: 96, 0x2FABC: 81, 0x3437C: 85, 0x34480: 84, 0x36AD8: 84,
                                     0x36CD4: 91, 0x38BD0: 95, 0x38D8C: 95, 0x3939C: 82, 0x3949C: 82, 0x39C1C: 82,
                                     0x39CA4: 81}.items()},
    **{a: ('tell', r) for a, r in {0x2F878: 81, 0x2F938: 82, 0x2FAE8: 82, 0x34384: 82, 0x34484: 83, 0x36AE4: 95,
                                   0x36CE4: 83, 0x38BDC: 86, 0x38D9C: 92, 0x393BC: 86, 0x394BC: 85, 0x39C2C: 83,
                                   0x39CB4: 83}.items()}}
VIDEO = {**{a: ('poll', 7) for a in (0x31984, 0x319F8, 0x31A6C, 0x31AD4)},
         **{a: ('count', 0) for a in (0x3199C, 0x31A10, 0x31A84, 0x31AEC)},
         **{a: ('read', 0) for a in (0x319A4, 0x31A18, 0x31A8C, 0x31AF4)}}
PROGRAMS = (('sound', 0x3A000, 0x1800, SOUND), ('iop', 0x3E580, 0xE80, IOP), ('video', 0x3B000, 0x3000, VIDEO))


def rchcnt(channel, r):
    return 0x00F << 21 | channel << 7 | r


def rdch(channel, r):
    return 0x00D << 21 | channel << 7 | r


def wrch(channel, r):
    return 0x10D << 21 | channel << 7 | r


def stqd(r, a, offset):
    return 0x24 << 24 | (offset >> 4 & 0x3FF) << 14 | a << 7 | r


# what the place holds in the original, and the code for it. {r}: register, {w}: the original word
KINDS = {
    'count': (lambda r: rchcnt(3, r), 'CALL_RESULT count, ${r}'),
    'read': (lambda r: rdch(3, r), 'CALL_RESULT read, ${r}'),
    'record': (lambda r: wrch(16, r), 'CALL record\n    wrch $ch16,${r}'),
    'picture': (lambda r: stqd(r, 1, -16), 'CALL picture\n    stqd ${r},-16($1)'),
    'print': (lambda r: 0x081 << 23 | (-1328 & 0xFFFF) << 7 | r, 'bi $0'),
    'source': (lambda r: wrch(16, r), 'stqa ${r},argument'),
    'poll': (lambda r: 0x061 << 23 | 0x10 >> 2 << 7 | r, 'stqa $99,stream\n    stqa $100,stream+16\n    stqa $101,stream+32\n'
             '    stqa $102,stream+48\n    CALL poll\n    lqa ${r},0x10'),
    'tell': (lambda r: wrch(21, r), 'CALL tell'),
}


def assembly(places):
    lines = ['#include "glue.inc"', '    .text']
    for a, (kind, r) in sorted(places.items()):
        lines += ['    .align 2', '    .global place_%x' % a, 'place_%x:' % a, '    ' + KINDS[kind][1].format(r=r),
                  '    br back_%x' % a]
    return '\n'.join(lines) + '\n'


def build(gcc, name, base, room, places):
    with tempfile.TemporaryDirectory() as t:
        path = lambda f: os.path.join(t, f)
        open(path('places.S'), 'w').write(assembly(places))
        script = ['SECTIONS {', '. = %#x;' % base,
                  '.all : { *(.text .text.*) *(.rodata .rodata.*) *(.data .data.*) . = ALIGN(16); *(.bss .bss.* COMMON) . = ALIGN(16); }',
                  '/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame) }', '}']
        open(path('glue.ld'), 'w').write('\n'.join(script))
        backs = ['-Wl,--defsym=back_%x=%#x' % (a, a + 4) for a in places]
        # min-pagesize: the local store starts at 0, and GCC would throw away what we do with its first 4 KiB
        subprocess.check_call([gcc, '-O2', '-Wall', '--param=min-pagesize=0', '-fno-delete-null-pointer-checks', '-nostdlib', '-nostartfiles', '-I', SOURCE, '-Wl,-T,' + path('glue.ld'),
                               '-Wl,--no-check-sections', '-Wl,--build-id=none', '-Wl,-e,0', *backs, '-o', path('glue.elf'), path('places.S'),
                               os.path.join(SOURCE, name + '.c')])
        d = open(path('glue.elf'), 'rb').read()
    # one section holds everything; its zeros at the end count too
    shoff, = struct.unpack_from('>I', d, 32)
    size, count, strings = struct.unpack_from('>HHH', d, 46)
    sections = [struct.unpack_from('>10I', d, shoff + size * i) for i in range(count)]
    names = d[sections[strings][4]:][:sections[strings][5]]
    name_of = lambda s: names[s[0]:names.index(b'\0', s[0])].decode()
    code = next(s for s in sections if name_of(s) == '.all')
    data = bytes(d[code[4]:code[4] + code[5]]) if code[1] == 1 else b''
    if code[3] != base or len(data) > room or not data:
        raise SystemExit('%s: %#x bytes at %#x do not fit' % (name, len(data), code[3]))
    table = next(s for s in sections if s[1] == 2)
    text = d[sections[table[6]][4]:]
    symbols = {}
    for at in range(table[4], table[4] + table[5], 16):
        n, value = struct.unpack_from('>II', d, at)
        symbols[text[n:text.index(b'\0', n)].decode()] = value
    words = struct.unpack('>%dI' % (len(data) // 4), data)
    out = ['#define GLUE_%s %#xu' % (name.upper(), base),
           'static const u32 glue_%s[] = {' % name]
    out += ['    ' + ' '.join('%#x,' % w for w in words[i:i + 12]) for i in range(0, len(words), 12)]
    out += ['};', 'static const struct glue_place glue_%s_places[] = {     /* address, old word, new word */' % name]
    for a, (kind, r) in sorted(places.items()):
        to = symbols['place_%x' % a]
        out.append('    {%#x, %#x, %#x},' % (a, KINDS[kind][0](r), 0x064 << 23 | (to - a >> 2 & 0xFFFF) << 7))
    print('%s: %#x bytes of %#x, %d places' % (name, len(data), room, len(places)))
    return out + ['};']


def main():
    gcc, out = sys.argv[1:3]
    lines = ['/* Made by tools/spuglue.py. */', 'struct glue_place { u32 at, old, new; };']
    for program in PROGRAMS:
        lines += build(gcc, *program)
    open(out, 'w', newline='\n').write('\n'.join(lines) + '\n')


if __name__ == '__main__':
    main()
