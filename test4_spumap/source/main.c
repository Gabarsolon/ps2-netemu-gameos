/* Test 4: can each raw SPU get its own address map?
 *
 * ps2_netemu gives every SPU its own segment table: address 0 is EE memory for one and IOP memory for another. GameOS
 * gives raw SPUs the map of the process. This test writes other entries into the segment registers of the program's own
 * raw SPUs, through the kernel write call of Cobra. No kernel code or data is changed. Needs LV2 4.93 CEX.
 *
 *  A  how many raw SPUs the program gets
 *  B  the path from an SPU number to its registers, read only
 *  C  normal transfers, then read back the segment numbers that the kernel filled in
 *  D  point address 0 of SPU 0 and SPU 1 to different memory, read it and write to it
 *  E  the same for memory that GameOS does not allow SPUs to use
 *
 * A step that finds something unexpected stops the test before anything is written.
 * Result: /dev_hdd0/tmp/spumap.log. Every step is flushed, so a crash shows where it happened.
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
#include <sys/raw_spu.h>
#include <sys/spu.h>
#include <sys/systime.h>

SYS_PROCESS_PARAM(1001, 0x10000);

#define PTR(p) ((u64)(uintptr_t)(p))
#define WORD(a) (*(volatile u32 *)(uintptr_t)(a))
#define LS(n) (0xE0000000u + (n) * 0x100000u)
#define PROBLEM(n) (LS(n) + 0x40000u)
#define KERNEL 0x8000000000000000ULL
#define RAW_TABLE (KERNEL + 0x349010)
#define VALID 0x08000000ULL
#define GET 0x40
#define PUT 0x20
#define AREAS 3
#define SPUS 5
#define KERNEL_ACCESS 0         /* 1 powered off the console on 2027-01-01, see README.md */

/* The SDK's heap would take address space that this test looks at. This replaces it. */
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

#if KERNEL_ACCESS
static u64 peek(u64 a) { lv2syscall3(8, 0x7777, 0x1006, a); return p1; }
static void poke(u64 a, u64 v) { lv2syscall4(8, 0x7777, 0x1007, a, v); }
#endif
static s32 reserve(u32 size, u32 flags, u32 *a) { lv2syscall4(330, size, flags, 0x10000000, PTR(a)); return (s32)p1; }
static s32 shm_create(u32 size, u32 *id) { lv2syscall4(332, 0xFFFF000000000000ULL, size, 0x200, PTR(id)); return (s32)p1; }
static s32 shm_map(u32 a, u32 id) { lv2syscall3(334, a, id, 0x40000); return (s32)p1; }

static const u32 program[] = {
    0x30802002, 0x30802203, 0x30802404, 0x42020005, 0x40800006, 0x21a00805, 0x21a00886, 0x21a00902, 0x21a00983,
    0x21a00a06, 0x21a00a84, 0x40800087, 0x21a00b07, 0x40800108, 0x21a00b88, 0x01a00c09, 0x00000042,
};

/* Returns the SPU status, or 0 if the transfer never ended. */
static u32 transfer(u32 n, u32 address, u32 command, int loud)
{
#define STEP(name) do { if (loud) LOG("   " name "\n"); } while (0)
    STEP("write program");
    for (u32 i = 0; i < sizeof program / 4; i++)
        WORD(LS(n) + i * 4) = program[i];
    WORD(LS(n) + 0x100) = address;
    WORD(LS(n) + 0x110) = 128;
    WORD(LS(n) + 0x120) = command;
    __asm__ volatile("eieio");
    STEP("read status");
    u32 status = WORD(PROBLEM(n) + 0x4024);
    if (loud)
        LOG("   status=%x, set start address\n", (unsigned)status);
    WORD(PROBLEM(n) + 0x4034) = 0;
    __asm__ volatile("eieio");
    STEP("start");
    WORD(PROBLEM(n) + 0x401C) = 1;
    __asm__ volatile("eieio");
    for (int i = 0; i < 200; i++) {
        status = WORD(PROBLEM(n) + 0x4024);
        if (!(status & 1))
            return status;
        sysUsleep(1000);
    }
    STEP("no end, stop it");
    WORD(PROBLEM(n) + 0x401C) = 0;
    return 0;
}

#if KERNEL_ACCESS
static u64 registers[SPUS];

static int find_registers(u32 n)
{
    u64 table = peek(RAW_TABLE);
    if (table >> 28 != KERNEL >> 28)
        return LOG("  table %llx: not a kernel address\n", (unsigned long long)table), 0;
    u64 raw = peek(table + 0x21D8 + 8 * n);
    if (raw >> 60 != 8 || raw & 7)
        return LOG("  spu %u: object %llx\n", (unsigned)n, (unsigned long long)raw), 0;
    u64 spu = peek(raw);
    if (spu >> 60 != 8 || spu & 7)
        return LOG("  spu %u: spu %llx\n", (unsigned)n, (unsigned long long)spu), 0;
    u32 number = peek(spu + 0x50) >> 32;
    registers[n] = peek(spu + 0xA8);
    LOG("  spu %u: raw=%llx spu=%llx number=%u registers=%llx\n", (unsigned)n, (unsigned long long)raw,
        (unsigned long long)spu, (unsigned)number, (unsigned long long)registers[n]);
    return number == n && registers[n] >> 60 == 8 + 0 && !(registers[n] & 0xFFFF);
}

static u64 entry(u32 n, u32 index, u64 *vsid)
{
    poke(registers[n] + 0x61108, index);
    *vsid = peek(registers[n] + 0x61118);
    return peek(registers[n] + 0x61110);
}

static void set_entry(u32 n, u32 index, u64 address, u64 vsid)
{
    poke(registers[n] + 0x61108, index);
    poke(registers[n] + 0x61110, 0);
    poke(registers[n] + 0x61118, vsid);
    poke(registers[n] + 0x61110, address | VALID);
}

static u64 find(u32 n, u32 address)
{
    for (u32 i = 0; i < 8; i++) {
        u64 vsid, esid = entry(n, i, &vsid);
        if (esid & VALID && (esid & ~0xFFFFFFFULL) == (address & 0xF0000000u))
            return vsid;
    }
    return 0;
}

#endif

static u32 area[AREAS], number[AREAS];

static int memory(void)
{
    static const u32 flags[AREAS] = {0x20F, 0x20F, 0x20C};
    for (int i = 0; i < AREAS; i++) {
        s32 r1 = reserve(0x10000000, flags[i], &area[i]), r2 = shm_create(0x100000, &number[i]);
        s32 r3 = r1 || r2 ? -1 : shm_map(area[i], number[i]);
        LOG("  area %d: %08x flags=%x ret=%x %x %x\n", i, (unsigned)area[i], (unsigned)flags[i], (unsigned)r1,
            (unsigned)r2, (unsigned)r3);
        if (r3)
            return 0;
        for (u32 k = 0; k < 0x1000; k += 4)
            WORD(area[i] + k) = 0xA0000000u + ((u32)i << 24) + k;
    }
    return 1;
}

static int run(void)
{
    LOG("A usable=6 raw=5: %x\n", (unsigned)sysSpuInitialize(6, 5));
    for (u32 i = 0; i < SPUS; i++) {
        sys_raw_spu_t id = 99;
        s32 r = sys_raw_spu_create(&id, NULL);
        LOG("  create: ret=%x id=%u\n", (unsigned)r, (unsigned)id);
        if (r || id != i)
            return 0;
    }
    if (!memory())
        return 0;

#if KERNEL_ACCESS
    u64 known = peek(KERNEL + 0x363BE0 + 8 * 377);      /* entry of call 377 in the 4.93 CEX call table */
    LOG("B kernel word %llx, registers:\n", (unsigned long long)known);
    if (known != KERNEL + 0x303D48)
        return 0;
    for (u32 n = 0; n < SPUS; n++)
        if (!find_registers(n))
            return 0;

    LOG("C normal transfers:\n");
    u64 vsid[AREAS] = {0};
    for (int i = 0; i < 2; i++) {
        u32 status = transfer(0, area[i] + 0x80, GET, 0);
        vsid[i] = find(0, area[i]);
        LOG("  %08x: status=%x data=%x segment=%llx\n", (unsigned)area[i], (unsigned)status, (unsigned)WORD(LS(0) + 0x400),
            (unsigned long long)vsid[i]);
        if (!vsid[i] || WORD(LS(0) + 0x400) != 0xA0000080u + ((u32)i << 24))
            return 0;
    }
    for (u32 i = 0; i < 8; i++) {
        u64 v, e = entry(0, i, &v);
        LOG("  entry %u: %llx %llx\n", (unsigned)i, (unsigned long long)e, (unsigned long long)v);
    }

    LOG("D own maps:\n");
    for (u32 n = 0; n < 2; n++) {
        set_entry(n, 7, 0, vsid[n]);
        u32 got = transfer(n, 0x100, GET), data = WORD(LS(n) + 0x400);
        WORD(LS(n) + 0x400) = 0x600D0000u + n;
        u32 put = transfer(n, 0x2000, PUT, 0);
        LOG("  spu %u at 0x100: status=%x data=%x, written: status=%x memory=%x\n", (unsigned)n, (unsigned)got,
            (unsigned)data, (unsigned)put, (unsigned)WORD(area[n] + 0x2000));
        if (data != 0xA0000100u + (n << 24) || WORD(area[n] + 0x2000) != 0x600D0000u + n)
            return 0;
    }

    /* The segment numbers of one process should differ by a fixed step per 256 MiB. */
    s64 step = ((s64)(vsid[1] >> 12) - (s64)(vsid[0] >> 12)) / (s64)((area[1] >> 28) - (area[0] >> 28));
    u64 guess = ((vsid[0] >> 12) + step * ((s64)(area[2] >> 28) - (s64)(area[0] >> 28))) << 12 | (vsid[0] & 0xFFF);
    LOG("E step=%lld, area 2 should be %llx\n", (long long)step, (unsigned long long)guess);
    set_entry(2, 7, 0, guess);
    u32 status = transfer(2, 0x100, GET, 0);
    LOG("  status=%x data=%x\n", (unsigned)status, (unsigned)WORD(LS(2) + 0x400));

    int good = 0;
    for (int i = 0; i < 1000; i++) {
        u32 n = i & 1;
        transfer(n, 0x100, GET, 0);
        good += WORD(LS(n) + 0x400) == 0xA0000100u + (n << 24);
    }
    LOG("  still right after the test: %d of 1000\n", good);
#else
    LOG("B plain transfers, no kernel access:\n");
    for (u32 n = 0; n < SPUS; n++) {
        for (int i = 0; i < 2; i++) {
            LOG("  spu %u reads %08x\n", (unsigned)n, (unsigned)area[i] + 0x80);
            u32 got = transfer(n, area[i] + 0x80, GET, 1), data = WORD(LS(n) + 0x400);
            LOG("   status=%x data=%x\n", (unsigned)got, (unsigned)data);
            if (data != 0xA0000080u + ((u32)i << 24))
                return 0;
        }
        WORD(LS(n) + 0x400) = 0x600D0000u + n;
        LOG("  spu %u writes\n", (unsigned)n);
        u32 put = transfer(n, area[0] + 0x2000 + n * 0x80, PUT, 1);
        LOG("   status=%x memory=%x\n", (unsigned)put, (unsigned)WORD(area[0] + 0x2000 + n * 0x80));
        if (WORD(area[0] + 0x2000 + n * 0x80) != 0x600D0000u + n)
            return 0;
    }
#endif
    return 1;
}

int main(void)
{
    sysLv2FsOpen("/dev_hdd0/tmp/spumap.log", SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &out, 0666, NULL, 0);
    LOG("test4_spumap\n");
    int complete = run();
    for (u32 n = 0; n < SPUS; n++)
        LOG("  destroy %u: %x\n", (unsigned)n, (unsigned)sys_raw_spu_destroy(n));
    LOG(complete ? "test4 done\n" : "test4 stopped\n");
    sysLv2FsClose(out);
    return 0;
}
