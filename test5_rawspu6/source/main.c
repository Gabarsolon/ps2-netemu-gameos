/* Test 5: six raw SPUs, and SPU memory that the graphics chip can reach. Needs LV2 4.93 CEX with Cobra.
 *
 *  A  change one instruction of kernel call 169, ask for 6 raw SPUs, put the instruction back
 *  B  create the SPUs and run a transfer on each
 *  C  open the graphics chip and let it run one command from main memory
 *  D  show it the local stores of SPU 4 and SPU 5 with hypervisor call 221
 *  E  run commands out of a local store, copy from it and into it
 *
 * The kernel change is in memory only. Nothing is written when the kernel does not hold the expected instruction.
 * Result: /dev_hdd0/tmp/rawspu6.log. Every line is flushed before the step it announces.
 * ON_PC builds a version for RPCS3: no kernel access, 5 SPUs, and main memory in place of the local stores. */
#include <ppu-types.h>
#include <reent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/process.h>

SYS_PROCESS_PARAM(1001, 0x10000);

#define PTR(p) ((u64)(uintptr_t)(p))
#define WORD(a) (*(volatile u32 *)(uintptr_t)(a))
#define LS(n) (0xE0000000u + (n) * 0x100000u)
#define PROBLEM(n) (LS(n) + 0x40000u)
#define KERNEL 0x8000000000000000ULL
#define CHECK (KERNEL + 0x4AE78)            /* cmplw cr7,r31,r30 ; ble cr7,fail: raw must be less than usable */
#define OLD 0x409D00204BFFFF11ULL
#define NEW 0x419C00204BFFFF11ULL           /* blt: raw may be equal to usable */
/* Call 670 keeps only the bits 0xff0 of the context flags. Bit 2 asks the hypervisor for 64 KiB pages instead of 1 MiB,
 * and local stores are only aligned to 512 KiB. 1 changes that instruction while the context is opened. */
#ifndef SMALL_PAGES
#define SMALL_PAGES 0
#endif
#define FLAGS (KERNEL + 0xEBD88)            /* rlwinm r27,r4,0,20,27 ; mr r28,r3 */
#define FLAGS_OLD 0x549B05367C7C1B78ULL
#define FLAGS_NEW 0x549B053E7C7C1B78ULL     /* rlwinm r27,r4,0,20,31 */
#define RAW_TABLE (KERNEL + 0x349010)
#define IO_OF(n) (0xE010000u + ((n) - 4) * 0x100000u)
#define PART 0x10000u                       /* part of the local store that is shown: 0x10000..0x2ffff */
/* 1 on 2027-01-01: the changed check passed, then the kernel answered 0x8001000a (busy), because three SPU thread
 * groups of the system each need one normal SPU. 0 makes no kernel change: 5 raw SPUs, step D and E on SPU 4 only. */
#define SIX 0
#if SIX
#define SPUS 6u
#else
#define SPUS 5u
#endif

void *__librt_sbrk_r(struct _reent *reent, ptrdiff_t step)
{
    static char heap[0x40000] __attribute__((aligned(16)));
    static ptrdiff_t used;
    (void)reent;
    if (used + step < 0 || used + step > (ptrdiff_t)sizeof heap)
        return (void *)-1;
    used += step;
    return heap + used - step;
}

static s32 out;
static void LOG(const char *format, ...)
{
    static char line[256];
    va_list list;
    u64 written;
    va_start(list, format);
    int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    sysLv2FsWrite(out, line, n < (int)sizeof line ? n : (int)sizeof line - 1, &written);
    sysLv2FsFsync(out);
}

static void sleep_us(u32 us) { lv2syscall1(141, us); }
static s32 spu_initialize(u32 usable, u32 raw) { lv2syscall2(169, usable, raw); return (s32)p1; }
static s32 raw_create(u32 *id) { lv2syscall2(160, PTR(id), 0); return (s32)p1; }
static s32 raw_destroy(u32 id) { lv2syscall1(161, id); return (s32)p1; }
static s32 allocate(u32 size, u32 *at) { lv2syscall3(348, size, 0x400, PTR(at)); return (s32)p1; }

/* A: */
#ifndef ON_PC
static u64 peek(u64 a) { lv2syscall1(6, a); return p1; }
static u64 map_for_graphics(u32 context, u32 io, u64 real, u32 size)
{
    lv2syscall8(10, context, io, real, size, 0xE000000000000800ULL, 0, 0, 221);     /* flags as in the emulator */
    return p1;
}

#if SIX || SMALL_PAGES
static void poke(u64 a, u64 v) { lv2syscall2(7, a, v); }

/* Runs 128 KiB of code, so that no old kernel instruction stays in the instruction cache. */
__attribute__((noinline)) static void fill_instruction_cache(void) { __asm__ volatile(".rept 32768\n nop\n .endr"); }
#endif

#if SIX
static int six_raw_spus(void)
{
    s32 r = -1;
    u64 is = peek(CHECK);
    LOG("A kernel holds %08x %08x\n", (unsigned)(is >> 32), (unsigned)is);
    if (is != OLD)
        return LOG("  not the expected kernel, nothing changed\n"), 0;
    LOG("  change it\n");
    for (int i = 0; i < 3 && r; i++) {
        poke(CHECK, NEW);
        fill_instruction_cache();
        r = spu_initialize(6, 6);
        poke(CHECK, OLD);
        fill_instruction_cache();
    }
    is = peek(CHECK);
    LOG("  6 raw SPUs: %x, kernel holds %08x %08x again\n", (unsigned)r, (unsigned)(is >> 32), (unsigned)is);
    return !r && is == OLD;
}
#endif

static u64 real_address(u32 n)
{
    u64 table = peek(RAW_TABLE), raw, spu;
    if (table >> 28 != KERNEL >> 28)
        return 0;
    raw = peek(table + 0x21D8 + 8 * n);
    if (raw >> 60 != 8 || raw & 7)
        return 0;
    spu = peek(raw);
    if (spu >> 60 != 8 || spu & 7)
        return 0;
    return peek(spu + 0x58);
}
#endif

/* B: one transfer from main memory, program of test 4 */
static const u32 program[] = {
    0x30802002, 0x30802203, 0x30802404, 0x42020005, 0x40800006, 0x21a00805, 0x21a00886, 0x21a00902, 0x21a00983,
    0x21a00a06, 0x21a00a84, 0x40800087, 0x21a00b07, 0x40800108, 0x21a00b88, 0x01a00c09, 0x00000042,
};

static u32 transfer(u32 n, u32 address)
{
    u32 status = 1;
    for (u32 i = 0; i < sizeof program / 4; i++)
        WORD(LS(n) + i * 4) = program[i];
    WORD(LS(n) + 0x100) = address;
    WORD(LS(n) + 0x110) = 128;
    WORD(LS(n) + 0x120) = 0x40;
    __asm__ volatile("eieio; sync");
    WORD(PROBLEM(n) + 0x4034) = 0;
    __asm__ volatile("eieio");
    WORD(PROBLEM(n) + 0x401C) = 1;
    __asm__ volatile("eieio");
    for (int i = 0; i < 200 && status & 1; i++) {
        sleep_us(1000);
        status = WORD(PROBLEM(n) + 0x4024);
    }
    return status;
}

/* C: */
static u32 handle, context, block;
static u64 video, control, driver_info, reports;
static s32 device_map(u64 *at, u64 *more) { lv2syscall3(675, PTR(at), PTR(more), 8); return (s32)p1; }
static s32 video_allocate(u32 size) { lv2syscall7(668, PTR(&handle), PTR(&video), size, 0x80000, 0x300000, 15, 8); return (s32)p1; }
static s32 context_allocate(void)
{
    lv2syscall6(670, PTR(&context), PTR(&control), PTR(&driver_info), PTR(&reports), handle, SMALL_PAGES ? 0x822 : 0x820);
    return (s32)p1;
}
#if SMALL_PAGES && !defined(ON_PC)
static s32 context_open(void)
{
    u64 is = peek(FLAGS);
    LOG("\n  kernel holds %08x %08x\n", (unsigned)(is >> 32), (unsigned)is);
    if (is != FLAGS_OLD)
        return LOG("  not the expected kernel, nothing changed\n"), -1;
    LOG("  change it\n");
    poke(FLAGS, FLAGS_NEW);
    fill_instruction_cache();
    s32 r = context_allocate();
    poke(FLAGS, FLAGS_OLD);
    fill_instruction_cache();
    is = peek(FLAGS);
    LOG("  kernel holds %08x %08x again\n ", (unsigned)(is >> 32), (unsigned)is);
    return is == FLAGS_OLD ? r : -1;
}
#else
#define context_open context_allocate
#endif
static s32 context_free(void) { lv2syscall1(671, context); return (s32)p1; }
static s32 map_block(u32 io, u32 at, u32 size) { lv2syscall5(672, context, io, at, size, 0xE000000000000800ULL); return (s32)p1; }
static s32 queue_start(void) { lv2syscall6(674, context, 1, 0, 0, 0, 0); return (s32)p1; }

static u32 next;
static void command(u32 word) { WORD(block + next) = word; next += 4; }

/* Lets the chip run what was added. True when it arrives at the reference value. */
static int finish(u32 value)
{
    command(0x00040050);
    command(value);
    __asm__ volatile("sync");
    WORD((u32)control + 0x40) = next;
    for (int i = 0; i < 300; i++) {
        if (WORD((u32)control + 0x48) == value && WORD((u32)control + 0x44) == next)
            return 1;
        sleep_us(1000);
    }
    LOG("  no answer: put %x get %x ref %x\n", (unsigned)WORD((u32)control + 0x40), (unsigned)WORD((u32)control + 0x44),
        (unsigned)WORD((u32)control + 0x48));
    return 0;
}

static void copy(u32 from, u32 to, u32 size)
{
    command(2 << 18 | 0x2184); command(0xFEED0001); command(0xFEED0001);
    command(8 << 18 | 0x230C); command(from); command(to); command(0); command(0); command(size); command(1);
    command(0x0101); command(0);
    command(1 << 18 | 0x2310); command(0);
}

static int graphics(void)
{
    u64 device = 0, more = 0;
    LOG("C device %x", (unsigned)device_map(&device, &more));
    LOG(", video memory %x", (unsigned)video_allocate(0xF800000));
    s32 r = context_open();
    LOG(", context %x (%x), control %x\n", (unsigned)r, (unsigned)context, (unsigned)control);
    if (r)
        return 0;
    r = allocate(0x400000, &block);
    LOG("  main memory %x at %x", (unsigned)r, (unsigned)block);
    if (r)
        return 0;
    r = map_block(0, block, 0x100000);
    LOG(", mapped %x", (unsigned)r);
    LOG(", queue %x\n", (unsigned)queue_start());
    if (r)
        return 0;
    command(1 << 18 | 0x2000); command(0x31337303);         /* the copy engine */
    command(1 << 18 | 0x2180); command(0x66604200);         /* where it reports the end of a copy */
    r = finish(0x1001);
    LOG("  command from main memory: %s\n", r ? "ok" : "failed");
    if (!r)
        return 0;
    for (u32 i = 0; i < 0x100; i += 4) {
        WORD(block + 0x82000 + i) = 0x77000000u + i;
        WORD(block + 0x83000 + i) = 0;
    }
    copy(0x82000, 0x83000, 0x100);
    r = finish(0x1002);
    LOG("  copy inside main memory: %s, first %x last %x\n", r ? "ok" : "stuck", (unsigned)WORD(block + 0x83000),
        (unsigned)WORD(block + 0x830FC));
    return r && WORD(block + 0x830FC) == 0x770000FCu;
}

/* D and E for one SPU */
static int graphics_and_spu(u32 n)
{
    u32 ring = LS(n) + PART, io = IO_OF(n);
#ifdef ON_PC
    ring = block + 0x100000 * (n - 2) + PART;
    LOG("D main memory as local store of SPU %u: %x\n", (unsigned)n, (unsigned)map_block(io - PART, ring - PART, 0x100000));
#else
    u64 real = real_address(n);
    LOG("D SPU %u is at %x%08x\n", (unsigned)n, (unsigned)(real >> 32), (unsigned)real);
    if (!real || real & 0x3FFFF)
        return 0;
    LOG("  hypervisor call 221\n");
    u64 r = map_for_graphics(context, io, real + PART, 0x20000);
    LOG("  answer %x%08x\n", (unsigned)(r >> 32), (unsigned)r);
    if (r)
        return 0;
#endif
    /* Copies first: a wrong copy does not stop the command queue. */
    for (u32 i = 0; i < 0x100; i += 4) {
        WORD(ring + 0x8000 + i) = 0x5B000000u + (n << 16) + i;
        WORD(ring + 0x9000 + i) = 0;
        WORD(block + 0x80000 + i) = 0;
        WORD(block + 0x81000 + i) = 0xAB000000u + (n << 16) + i;
    }
    LOG("E copy out of the local store\n");
    copy(io + 0x8000, 0x80000, 0x100);
    int ok = finish(0x2000 + n), good = 0;
    for (u32 i = 0; i < 0x100; i += 4)
        good += WORD(block + 0x80000 + i) == 0x5B000000u + (n << 16) + i;
    LOG("  %s, %d of 64 words right, first %x\n", ok ? "ended" : "stuck", good, (unsigned)WORD(block + 0x80000));
    if (!ok)
        return 0;
    LOG("  copy into the local store\n");
    copy(0x81000, io + 0x9000, 0x100);
    ok = finish(0x3000 + n);
    int good2 = 0;
    for (u32 i = 0; i < 0x100; i += 4)
        good2 += WORD(ring + 0x9000 + i) == 0xAB000000u + (n << 16) + i;
    LOG("  %s, %d of 64 words right, first %x\n", ok ? "ended" : "stuck", good2, (unsigned)WORD(ring + 0x9000));
    if (!ok || good != 64)
        return 0;
    LOG("  run commands out of the local store\n");
    WORD(ring) = 0x00040050;
    WORD(ring + 4) = 0x4000 + n;
    WORD(ring + 8) = 0x20000000u | (next + 4);              /* jump back behind the jump */
    __asm__ volatile("eieio; sync");
    command(0x20000000u | io);
    ok = finish(0x5000 + n);
    LOG("  %s\n", ok ? "ok" : "failed");
    return ok && good2 == 64;
}

static int run(void)
{
#if SIX
    if (!six_raw_spus())
        return 0;
#else
    LOG("A 5 raw SPUs: %x\n", (unsigned)spu_initialize(6, 5));
#endif
    for (u32 i = 0; i < SPUS; i++) {
        u32 id = 99;
        s32 r = raw_create(&id);
        LOG("B create: %x, number %u\n", (unsigned)r, (unsigned)id);
        if (r || id != i)
            return 0;
    }
    static u32 data[32] __attribute__((aligned(128)));
    for (u32 i = 0; i < 32; i++)
        data[i] = 0xC0DE0000u + i;
    for (u32 i = 0; i < SPUS; i++) {
        LOG("  SPU %u runs", (unsigned)i);
        u32 status = transfer(i, (u32)PTR(data));
        u32 first = WORD(LS(i) + 0x400), last = WORD(LS(i) + 0x47C);
        LOG(": status %x, data %x..%x\n", (unsigned)status, (unsigned)first, (unsigned)last);
        if (first != 0xC0DE0000u || last != 0xC0DE001Fu)
            return 0;
    }
    return graphics() && graphics_and_spu(4) && (SPUS < 6 || graphics_and_spu(5));
}

int main(void)
{
    sysLv2FsOpen("/dev_hdd0/tmp/rawspu6.log", SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &out, 0666, NULL, 0);
    LOG("test5 starts\n");
    int ok = run();
    LOG("%s\n", ok ? "all passed" : "ended early");
    /* The chip must let go of the local stores before the SPUs are given back. */
    if (context)
        LOG("free graphics context: %x\n", (unsigned)context_free());
    for (u32 i = 0; i < SPUS; i++)
        raw_destroy(i);
    LOG("SPUs given back\ntest5 done\n");
    sysLv2FsClose(out);
    return 0;
}
