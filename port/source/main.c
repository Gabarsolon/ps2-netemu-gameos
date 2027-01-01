/* Runs ps2_netemu inside a GameOS process. tools/merge.py puts the patched emulator into the same program.
 *
 * This file takes the place of the emulator's own start function and kernel: it maps the memory, calls the emulator's
 * set-up functions in their original order, answers its kernel and hypervisor calls and switches between its tasks.
 * docs/CALLS.md describes what each call has to do.
 */
#include <ppu-types.h>
#include <reent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/process.h>
#include "emu.h"

SYS_PROCESS_PARAM(1001, 0x10000);

/* The SDK's heap would take 64 MiB. Nothing here needs more than this. */
void *__librt_sbrk_r(struct _reent *reent, ptrdiff_t step)
{
    static char heap[0x20000] __attribute__((aligned(16)));
    static ptrdiff_t used;
    (void)reent;
    if (used + step < 0 || used + step > (ptrdiff_t)sizeof heap)
        return (void *)-1;
    used += step;
    return heap + used - step;
}

/* --- log: every line is flushed, so a crash shows where it happened --- */
static s32 out = -1;
void LOG(const char *format, ...)
{
    char line[256];
    va_list list;
    u64 written;
    va_start(list, format);
    int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    sysLv2FsWrite(out, line, n < (int)sizeof line ? n : (int)sizeof line - 1, &written);
    sysLv2FsFsync(out);
}

void leave(const char *why)
{
    LOG("port stopped: %s\n", why);
    lv2syscall1(22, 1);
    for (;;)
        ;
}

/* --- what trap.S reads: table of contents, thread pointers, and where the main CPU thread's stack is --- */
u64 port_state[8] __attribute__((aligned(16)));

extern u64 emu_call(u32 code, const u64 *args);
u64 emu(u32 code, u64 a, u64 b, u64 c, u64 d)
{
    u64 args[8] = {a, b, c, d, 0, 0, 0, 0};
    return emu_call(code, args);
}

/* --- memory --- */
#define PAGE_64K 0x200
#define PPU_SPU 0
static s32 reserve(u32 size, u32 *a) { lv2syscall4(330, size, PAGE_64K, 0x10000000, PTR(a)); return (s32)p1; }
static s32 shm_create(u32 size, u32 *id) { lv2syscall4(332, 0xFFFF000000000000ULL, size, PAGE_64K, PTR(id)); return (s32)p1; }
static s32 shm_map(u32 a, u32 id) { lv2syscall3(334, a, id, 0x40000); return (s32)p1; }

enum { EE_LOW, EE_HIGH, EE_ROM, IOP_RAM, IOP_SPAD, SPU2_RAM, SOUND, SCRATCH, VU0_DATA, GS_MEM, RING, BLOCKS };
static const u32 block_size[BLOCKS] = {0x100000, 0x1F00000, 0x400000, 0x200000, 0x10000, 0x200000, 0x10000, 0x10000,
                                       0x10000, 0x1700000, 0x1000000};
static const struct { u32 at, block; } view[] = {
    {EE_BASE, EE_LOW},              {EE_BASE + 0x100000, EE_HIGH},
    {EE_BASE + 0x20000000, EE_LOW}, {EE_BASE + 0x20100000, EE_HIGH}, {EE_BASE + 0x30100000, EE_HIGH},
    {EE_BASE + 0x1FC00000, EE_ROM}, {EE_BASE + 0x70000000, SCRATCH},
    {IOP_BASE, IOP_RAM},            {IOP_BASE + 0x1F800000, IOP_SPAD}, {IOP_BASE + 0x1FC00000, EE_ROM},
    {SPU2_BASE, SPU2_RAM},          {SPU2_BASE + 0x200000, SPU2_RAM},  {SOUND_BASE, SOUND},
    {0x91000000, VU0_DATA},         {GS_BASE, GS_MEM},             {RING_BASE, RING},
};

static void window(u32 size, u32 wanted)
{
    u32 base = 0;
    s32 r = reserve(size, &base);
    if (r || base != wanted) {
        LOG("window: %x at %x instead of %x\n", (unsigned)r, (unsigned)base, (unsigned)wanted);
        leave("no address window");
    }
}

static void map_memory(void)
{
    u32 id[BLOCKS];
    s32 r;
    /* The graphics context takes a free 256 MiB range for itself. The PS2 window has one it does not need, at
     * 0xa0000000, and the order of these three steps leaves exactly that one. */
    window(0x60000000u, EE_BASE);
    graphics_open();
    window(0x10000000u, 0xB0000000u);
    for (u32 i = 0; i < BLOCKS; i++)
        if ((r = shm_create(block_size[i], &id[i])) != 0) {
            LOG("memory block %u, %x bytes: %x\n", (unsigned)i, (unsigned)block_size[i], (unsigned)r);
            leave("not enough memory");
        }
    for (u32 i = 0; i < sizeof view / sizeof *view; i++)
        if ((r = shm_map(view[i].at, id[view[i].block])) != 0) {
            LOG("map %x: %x\n", (unsigned)view[i].at, (unsigned)r);
            leave("mapping");
        }
    struct { u32 total, free; } info = {0, 0};
    lv2syscall1(352, PTR(&info));
    LOG("memory mapped, %u KiB of %u KiB left\n", (unsigned)(info.free >> 10), (unsigned)(info.total >> 10));
}

/* The emulator's region objects hold a physical address at +8. Here it is the address in this process. */
static const struct { u32 object, at; } region[] = {
    {0x931798, 0x10000},   {0x9317B0, 0x300000},  {0x9317C8, 0x800000},   {0x931738, EE_BASE},     {0x9317E0, 0x10000000},
    {0x933848, 0x18000000}, {0x933860, 0x1C000000}, {0x933878, 0x04000000}, {0x933890, 0x13C00000}, {0x9316A8, IOP_BASE},
    {0x9338A8, EE_BASE + 0x1FC00000}, {0x9338C0, IOP_BASE + 0x1F800000}, {0x9338D8, SPU2_BASE}, {0x9316F0, SOUND_BASE},
    {0x931768, EE_BASE + 0x70000000}, {0x931750, EE_BASE + 0x70002000}, {0x9338F0, 0x9100C000}, {0x9316D8, GS_BASE},
    {0x931780, RING_BASE}, {0x931708, 0x748000},
};

static void constructors(void)
{
    /* the original list is at 0x8000, below the first address a process may use */
    static const u32 list[] = {0x71E808, 0x71F000, 0x71FDB0, 0x720830, 0x720A10, 0x7215F8, 0x721D78, 0x722348, 0x722558,
                               0x723188, 0x72B228, 0x72BA50, 0x72C1A0, 0x7320F8, 0x733B20, 0x734678, 0x734DB0, 0x736A18,
                               0x73A468, 0x744FE0, 0x7456A0, 0x746360, 0x7469C0, 0x747920, 0x748010, 0x7480B8, 0x7481F0,
                               0x748B68};
    static u64 old_kernel[0x1000 / 8];
    U64(0x7492F8) = PTR(old_kernel);      /* an object of the old kernel, only used by its constructor */
    for (u32 i = 0; i < sizeof list / sizeof *list; i++)
        emu((u32)U64(list[i]), 0, 0, 0, 0);
}

static u64 value(u32 object) { return U64(object + 8); }

#define STEP(code, ...) (LOG("  %x\n", code), emu(code, __VA_ARGS__))
static void set_up(void)
{
    static const u32 map_of_spu[7] = {0x20840, 0x208C0, 0x20940, 0x20980, 0x20A00, 0x20A50, 0x20A90};
    static const u32 program[5][2] = {{0, 0x9346B0}, {1, 0x9346E0}, {6, 0x9346C8}, {2, 0x9346F8}, {3, 0x934698}};

    for (u32 i = 0; i < 4; i++)
        U64(0x933F80 + 0x180 + 8 * i) = 0x7FFFFFFFFFFFFFFFULL;          /* no event timer is running */
    U64(0x933F80 + 0x1D8) = 1;
    U32(0x300334) = 1;
    LOG("set-up\n");
    lv2syscall2(169, 6, 5);
    LOG("  6 SPUs, 5 of them raw: %x\n", (unsigned)p1);
    STEP(0x1139AC, 0, 0, 0, 0);
    for (u32 i = 0; i < 5; i++)
        STEP(0x11289C, program[i][0], program[i][1], 0, 0);
    STEP(0x11A610, 0, 0, 0, 0);
    STEP(0x205F4, -1, value(0x9316C0), value(0x9316D8), 0);
    STEP(0x20708, 0, 0, 0, 0);
    graphics_connect();
    STEP(0x19080, 0, 0, 0, 0);
    (void)map_of_spu;
    STEP(0x1D7E8, 0, 0, 0, 0);
    STEP(0x1160B8, 0, 0, 0, 0);
    STEP(0x1E7C0, 0xB46100, 0, 0, 0);
    STEP(0x1FF08, 0, 0, 0, 0);
    STEP(0x1EC30, value(0x9316A8), value(0x931720), 0, 0);
    STEP(0x1EE28, value(0x931738), value(0x931750), value(0x931768), 0);
    STEP(0x1FB74, 0, 0, 0, 0);
    STEP(0x132808, 0, 0, 0, 0);
    STEP(0x202D0, 0, 0, 0, 0);
    STEP(0x137CA4, 0, 0, 0, 0);
    STEP(0x1F818, value(0x931780), 0, 0, 0);
    STEP(0x1F538, 0, 0, 0, 0);
    STEP(0x1FD3C, 0, 0, 0, 0);
    STEP(0x202FC, 0, 0, 0, 0);
    LOG("first part done\n");
}

int main(void)
{
    u64 toc, tls;
    u32 flags = SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC;
    if (sysLv2FsOpen("/dev_hdd0/tmp/port.log", flags, &out, 0666, NULL, 0))
        return 1;
    LOG("port starts\n");
    __asm__ volatile("mr %0,2" : "=r"(toc));
    __asm__ volatile("mr %0,13" : "=r"(tls));
    port_state[0] = toc;
    port_state[1] = port_state[2] = tls;
    map_memory();
    for (u32 i = 0; i < sizeof region / sizeof *region; i++)
        U64(region[i].object + 8) = region[i].at;
    constructors();
    LOG("constructors done\n");
    set_up();
    leave("end of what exists");
}
