/* Test 3: can the emulator's generated code stay at its own addresses, as extra program segments?
 *
 * The program has a second and a third read+execute segment at the places of the EE and VU0 code caches, and data
 * segments for the lookup tables, where tools/tables.py puts them. They take no space in the file. See CMakeLists.txt.
 *
 *  A  free memory and what the kernel says about each area
 *  B  each area starts as zeros
 *  C  write code at the start, in the middle and at the end of both caches, run it, change it, run it again
 *  D  generated code calls the program with an absolute branch, and branches to the other end of the cache
 *  E  the data areas keep what is written, and which address ranges are still free
 *
 * Result: /dev_hdd0/tmp/codecache.log. Every step is flushed, so a crash shows where it happened.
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

SYS_PROCESS_PARAM(1001, 0x10000);

#define SEG 0x10000000u
#define PAGE 0x10000u
#define LINE 128u
#define PTR(p) ((u64)(uintptr_t)(p))
#define AT(a) ((volatile u32 *)(uintptr_t)(a))
#define BLR 0x4E800020u
#define LI_R3(n) (0x38600000u | (n))

#define HEAD(name) const u32 name##_head[LINE / 4] __attribute__((section("." #name ".head"), used, aligned(128))) = {0}
HEAD(ee_cache);
HEAD(vu_cache);
HEAD(vu_data);
HEAD(ee_lut);
HEAD(rom_lut);

static const struct { const char *name; u32 start, size; int code; } area[] = {
    {"EE code cache", 0x10000000, 48 << 20, 1},
    {"VU0 code cache", 0x18000000, 4 << 20, 1},
    {"VU0 data", 0x1C000000, 4 << 20, 0},
    {"EE lookup", 0x04000000, 32 << 20, 0},
    {"ROM lookup", 0x13C00000, 4 << 20, 0},
};
#define AREAS (sizeof area / sizeof *area)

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

static u64 ticks(void)
{
    u64 t;
    __asm__ volatile("mftb %0" : "=r"(t));
    return t;
}

static void flush(u32 start, u32 size)
{
    for (u32 a = start & -LINE; a < start + size; a += LINE)
        __asm__ volatile("dcbst 0,%0" : : "b"((u64)a));
    __asm__ volatile("sync");
    for (u32 a = start & -LINE; a < start + size; a += LINE)
        __asm__ volatile("icbi 0,%0" : : "b"((u64)a));
    __asm__ volatile("sync; isync");
}

/* Calls code at an address. A function pointer would need a descriptor. */
static u32 run(u32 address)
{
    register u64 result __asm__("r3") = 0;
    register u64 target __asm__("r12") = address;
    __asm__ volatile("mtctr %1; bctrl" : "+r"(result), "+r"(target) : : "lr", "ctr", "r0", "r4", "r5", "r6", "r7", "r8",
                     "r9", "r10", "r11", "cc", "memory");
    return (u32)result;
}

/* What generated code calls: adds 5 to r3. */
__asm__(".section .text\n.balign 4\nadd_five:\n\taddi 3,3,5\n\tblr\n");
extern const char add_five[];
static u32 add_five_address(void)
{
    u32 a;
    __asm__("lis %0,add_five@h; ori %0,%0,add_five@l" : "=r"(a));
    return a;
}

static int code(u32 a)
{
    AT(a)[0] = LI_R3(22);
    AT(a)[1] = BLR;
    flush(a, 8);
    LOG("  %08x written", (unsigned)a);
    u32 first = run(a);
    LOG(", returned %u", (unsigned)first);
    AT(a)[0] = LI_R3(24);
    flush(a, 4);
    u32 second = run(a);
    LOG(", changed %u\n", (unsigned)second);
    return first == 22 && second == 24;
}

static int calls(u32 start, u32 size)
{
    /* start: li r3,1; b far    far: mflr r11; bla add_five; mtlr r11; blr
     * At places that C did not use: RPCS3 does not notice when an instruction becomes one of another kind. */
    start += 0x1000;
    size -= 0x2000;
    u32 far = start + (size < (31 << 20) ? size : 31 << 20) - PAGE, five = add_five_address();
    AT(start)[0] = LI_R3(1);
    AT(start)[1] = 0x48000000u | (far - (start + 4));
    AT(far)[0] = 0x7D6802A6u;
    AT(far)[1] = 0x48000003u | five;
    AT(far)[2] = 0x7D6803A6u;
    AT(far)[3] = BLR;
    flush(start, 8);
    flush(far, 16);
    u32 got = run(start);
    LOG("  %08x -> %08x -> program at %08x: returned %u\n", (unsigned)start, (unsigned)far, (unsigned)five, (unsigned)got);
    return got == 6;
}

static int zeros(u32 start, u32 size)
{
    u64 sum = 0;
    for (const u64 *p = (const u64 *)(uintptr_t)start, *end = p + size / 8; p < end; p++)
        sum |= *p;
    return sum == 0;
}

int main(void)
{
    int good = 1;
    struct { u32 total, free; } memory = {0, 0};
    if (sysLv2FsOpen("/dev_hdd0/tmp/codecache.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0))
        return 1;
    LOG("test3 start\n");
    {
        lv2syscall1(352, PTR(&memory));
        LOG("A memory %x free %x result %x\n", (unsigned)memory.total, (unsigned)memory.free, (unsigned)p1);
    }
    for (unsigned i = 0; i < AREAS; i++) {
        u64 attribute[4] = {0};
        lv2syscall2(351, area[i].start, PTR(attribute));
        LOG("  %-15s %08x: result %x attribute %llx access %llx page %llx\n", area[i].name, (unsigned)area[i].start,
            (unsigned)p1, (unsigned long long)attribute[0], (unsigned long long)attribute[1],
            (unsigned long long)attribute[2]);
    }
    LOG("B\n");
    for (unsigned i = 0; i < AREAS; i++) {
        int zero = zeros(area[i].start, area[i].size);
        LOG("  %-15s %s\n", area[i].name, zero ? "all zeros" : "NOT zeros");
        good &= zero;
    }
    LOG("C\n");
    for (unsigned i = 0; i < AREAS; i++)
        if (area[i].code) {
            good &= code(area[i].start);
            good &= code(area[i].start + area[i].size / 2);
            good &= code(area[i].start + area[i].size - PAGE);
        }
    LOG("D\n");
    for (unsigned i = 0; i < AREAS; i++)
        if (area[i].code)
            good &= calls(area[i].start, area[i].size);
    u64 t = ticks();
    flush(area[0].start, area[0].size);
    LOG("  flushing the EE cache: %llu us\n", (unsigned long long)((ticks() - t) * 10 / 798));
    LOG("E\n");
    for (unsigned i = 0; i < AREAS; i++)
        if (!area[i].code) {
            u32 last = area[i].start + area[i].size - 4;
            *AT(area[i].start) = 0x12345678;
            *AT(last) = 0x9ABCDEF0;
            int kept = *AT(area[i].start) == 0x12345678 && *AT(last) == 0x9ABCDEF0;
            LOG("  %-15s %s\n", area[i].name, kept ? "keeps data" : "LOSES data");
            good &= kept;
        }
    LOG("  pages in use outside the areas:");
    for (u32 n = 1; n < 0x10000; n++) {
        u64 attribute[4];
        u32 address = n << 16;
        int mine = 0;
        for (unsigned i = 0; i < AREAS; i++)
            mine |= address - area[i].start < area[i].size;
        if (mine)
            continue;
        lv2syscall2(351, address, PTR(attribute));
        if (!(s32)p1)
            LOG(" %x", (unsigned)n);
    }
    LOG("\n");
    int ranges = 0;
    for (u32 a; ranges < 12; ranges++) {
        lv2syscall4(330, SEG, 0x20C, SEG, PTR(&a));
        if ((s32)p1) {
            LOG("  no more: %x\n", (unsigned)p1);
            break;
        }
        LOG("  free range %08x\n", (unsigned)a);
    }
    LOG(good ? "test3 done, all good\n" : "test3 done, WITH ERRORS\n");
    sysLv2FsClose(out);
    sysProcessExit(0);
}
