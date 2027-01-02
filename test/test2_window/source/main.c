/* Test 2: can the PS2 address window live below 4 GiB in a GameOS process, and can a process handle the
 * emulator's hardware register faults?
 *
 *  A  which addresses are in use before the test reserves anything
 *  B  the same PS2 RAM mapped at the places of its three mirrors, scratchpad below 0xc0000000
 *  C  page faults delivered to a thread that maps the page and lets the access continue
 *  D  the same, but the thread rewrites the faulting instruction, as the emulator does
 *
 * Result: /dev_hdd0/tmp/window.log. Every step is flushed, so a crash shows where it happened.
 */
#include <ppu-types.h>
#include <reent.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event_queue.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/process.h>
#include <sys/ppu_thread.h>
#include <sys/systime.h>
#include <sys/thread.h>

SYS_PROCESS_PARAM(1001, 0x10000);

#define SEG 0x10000000u
#define MIB 0x100000u
#define PAGE 0x10000u
#define PAGE_64K 0x200
/* Access by PPU threads and handlers only. LV2 refuses fault notification for ranges that SPUs may use. */
#define PPU_ONLY 0x00C
#define MAP_RW 0x40000
#define NO_SHM_KEY 0xFFFF000000000000ULL
#define PTR(p) ((u64)(uintptr_t)(p))
#define WORD(a) (*(volatile u32 *)(uintptr_t)(a))
#define FAULTS 32
#ifndef STAGE
#define STAGE 3                 /* 1: A and B, 2: also C, 3: also D */
#endif
/* LV2 announces a fault before it has parked the thread. Resuming the thread in between looks like a kernel
 * panic (0x1fa08), so the handler has the lower priority and also waits. */
#define FAULTER_PRIORITY 1100
#define HANDLER_PRIORITY 1500
#define PARK_US 2000

/* The SDK's heap would occupy the segment at 0x40000000, which the window needs. This replaces it. */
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

static s32 reserve(u32 size, u32 *a) { lv2syscall4(330, size, PAGE_64K | PPU_ONLY, SEG, PTR(a)); return (s32)p1; }
static s32 shm_create(u32 size, u32 *id) { lv2syscall4(332, NO_SHM_KEY, size, PAGE_64K, PTR(id)); return (s32)p1; }
static s32 shm_destroy(u32 id) { lv2syscall1(333, id); return (s32)p1; }
static s32 shm_map(u32 a, u32 id) { lv2syscall3(334, a, id, MAP_RW); return (s32)p1; }
static s32 shm_unmap(u32 a) { u32 id; lv2syscall2(335, a, PTR(&id)); return (s32)p1; }
static s32 notify(u32 a, u32 queue) { lv2syscall2(327, a, queue); return (s32)p1; }

struct attr { u64 attribute, access; u32 page, pad; };
static s32 page_attr(u32 a, struct attr *r) { lv2syscall2(351, a, PTR(r)); return (s32)p1; }

static inline u64 ticks(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }

/* --- A --- */
static void address_map(void)
{
    struct attr now, last;
    int open = 0;
    u32 start = 0;
    memset(&last, 0, sizeof last);
    LOG("A pages in use:\n");
    for (u32 n = 0; n <= 0x10000; n++) {
        u32 a = n << 16;
        memset(&now, 0, sizeof now);
        int used = n < 0x10000 && page_attr(a, &now) == 0;
        if (open && (!used || now.access != last.access || now.page != last.page)) {
            LOG("  %08x..%08x page=%x access=%llx\n", (unsigned)start, (unsigned)(a - 1), (unsigned)last.page,
                (unsigned long long)last.access);
            open = 0;
        }
        if (used && !open) {
            open = 1;
            start = a;
            last = now;
        }
    }
}

/* --- B --- */
static void mirrors(u32 base)
{
    u32 low = 0, high = 0, spr = 0;
    s32 r1 = shm_create(MIB, &low), r2 = shm_create(31 * MIB, &high), r3 = shm_create(PAGE, &spr);
    LOG("B create: ram_low=%x ram_high=%x scratchpad=%x\n", (unsigned)r1, (unsigned)r2, (unsigned)r3);
    if (r1 || r2 || r3)
        return;
    struct { const char *name; u32 addr, id; s32 ret; } m[] = {
        {"0x0 low", base, low, 0},
        {"0x0 high", base + MIB, high, 0},
        {"0x2 low", base + 0x20000000u, low, 0},
        {"0x2 high", base + 0x20000000u + MIB, high, 0},
        {"0x3 high", base + 0x30000000u + MIB, high, 0},
        {"scratchpad", base + 0x70000000u, spr, 0},
    };
    const int count = sizeof m / sizeof m[0];
    for (int i = 0; i < count; i++) {
        m[i].ret = shm_map(m[i].addr, m[i].id);
        LOG("  map %-28s %08x ret=%x\n", m[i].name, (unsigned)m[i].addr, (unsigned)m[i].ret);
    }
    if (!m[0].ret && !m[2].ret) {
        WORD(base + 0x1234) = 0x11223344;
        LOG("  low mirror reads %x\n", (unsigned)WORD(base + 0x20001234u));
    }
    if (!m[1].ret && !m[3].ret && !m[4].ret) {
        WORD(base + 0x30000000u + 0x1FFFFFCu) = 0x55667788;
        LOG("  high mirrors read %x %x\n", (unsigned)WORD(base + 0x1FFFFFCu), (unsigned)WORD(base + 0x21FFFFFCu));
    }
    for (int i = 0; i < count; i++)
        if (!m[i].ret)
            shm_unmap(m[i].addr);
    shm_destroy(low);
    shm_destroy(high);
    shm_destroy(spr);
}

/* --- C and D --- */
extern u32 patch_here[];
static u32 fault_base, original;
static volatile int patching, finished;
static volatile u64 faulted_at;
static volatile u32 got;
static u32 pages[FAULTS];

static __attribute__((noinline, noclone)) u32 patched_load(u32 addr)
{
    u32 v;
    __asm__ volatile(".globl patch_here\npatch_here:\n\tlwbrx %0, 0, %1" : "=r"(v) : "r"((u64)addr));
    return v;
}

static void write_code(u32 *at, u32 word)
{
    *(volatile u32 *)at = word;
    __asm__ volatile("dcbst 0,%0\n\tsync\n\ticbi 0,%0\n\tisync" : : "r"(at) : "memory");
}

static void faulting_thread(void *arg)
{
    (void)arg;
    u32 sum = 0;
    for (u32 i = 0; i < FAULTS; i++) {
        if (patching)
            write_code(patch_here, original);
        faulted_at = ticks();
        sum += patching ? patched_load(fault_base + 0x8000000u + i * PAGE) : WORD(fault_base + i * PAGE);
    }
    got = sum;
    finished = 1;
    sysThreadExit(0);
}

static int fault_test(u32 queue, int patch)
{
    sys_ppu_thread_t thread;
    sys_event_t e;
    char name[] = "faults";
    u64 delay = 0;
    patching = patch;
    finished = 0;
    u32 first = fault_base + (patch ? 0x8000000u : 0);
    s32 r = sysThreadCreate(&thread, faulting_thread, NULL, FAULTER_PRIORITY, 0x4000, THREAD_JOINABLE, name);
    if (r) {
        LOG("  thread: %x\n", (unsigned)r);
        return 0;
    }
    for (int i = 0; i < FAULTS; i++) {
        r = sysEventQueueReceive(queue, &e, 3000000);
        u64 now = ticks();
        if (r) {
            LOG("  no fault event %d: %x\n", i, (unsigned)r);
            return 0;
        }
        delay += now - faulted_at;
        if (i == 0) {
            LOG("  event: %llx %llx %llx %llx, thread %llx, instruction at %x\n", (unsigned long long)e.source,
                (unsigned long long)e.data_1, (unsigned long long)e.data_2, (unsigned long long)e.data_3,
                (unsigned long long)thread, (unsigned)(uintptr_t)patch_here);
        }
        if ((u32)e.data_1 != first + i * PAGE) {
            LOG("  event %d came from %llx again\n", i, (unsigned long long)e.data_1);
            return 0;
        }
        if (patch)      /* li rT, 1 into the register the load would have filled */
            write_code(patch_here, 0x38000001u | (original & 0x03E00000u));
        else if ((r = shm_map(fault_base + i * PAGE, pages[i])) != 0)
            LOG("  map: %x\n", (unsigned)r);
        sysUsleep(PARK_US);
        lv2syscall1(57, thread);
        if ((s32)p1) {
            LOG("  recover %d: %x\n", i, (unsigned)p1);
            return 0;
        }
    }
    for (int i = 0; i < 100 && !finished; i++)
        sysUsleep(10000);
    if (!finished) {
        LOG("  thread did not finish\n");
        return 0;
    }
    u64 ret;
    sysThreadJoin(thread, &ret);
    LOG("  %d faults, sum=%x, %llu ticks from access to handler (79.8 ticks = 1 us)\n", FAULTS, (unsigned)got,
        (unsigned long long)(delay / FAULTS));
    return 1;
}

static int faults(u32 base)
{
    sys_event_queue_t queue;
    sys_event_queue_attr_t attr;
    memset(&attr, 0, sizeof attr);
    attr.attr_protocol = SYS_EVENT_QUEUE_PRIO;
    attr.type = SYS_EVENT_QUEUE_PPU;
    fault_base = base;
    original = patch_here[0];
    s32 r = sysEventQueueCreate(&queue, &attr, SYS_EVENT_QUEUE_KEY_LOCAL, 32);
    s32 n = notify(base, queue);
    LOG("C queue=%x notification=%x\n", (unsigned)r, (unsigned)n);
    if (r || n)
        return 1;
    for (int i = 0; i < FAULTS; i++)
        if ((r = shm_create(PAGE, &pages[i])) != 0) {
            LOG("  page %d: %x\n", i, (unsigned)r);
            return 1;
        }
    if (!fault_test(queue, 0))
        return 0;
    if (STAGE < 3)
        return 1;
    LOG("D rewrite the instruction\n");
    write_code(patch_here, original);
    LOG("  program code is writable\n");
    return fault_test(queue, 1);
}

int main(void)
{
    if (sysLv2FsOpen("/dev_hdd0/tmp/window.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0))
        return 1;
    LOG("test2 start\n");
    address_map();
    sys_ppu_thread_t self;
    sysThreadGetId(&self);
    u32 range[8];
    int count = 0;
    while (count < 8 && reserve(SEG, &range[count]) == 0)
        count++;
    LOG("reserved %d ranges, first %08x\n", count, count ? (unsigned)range[0] : 0);
    if (count >= 7) {
        mirrors(range[0]);
        sysThreadSetPriority(self, HANDLER_PRIORITY);
        if (STAGE > 1 && !faults(range[4])) {
            LOG("test2 stopped\n");
            sysLv2FsClose(out);
            sysProcessExit(1);
        }
    }
    LOG("test2 done\n");
    sysLv2FsClose(out);
    sysProcessExit(0);
}
