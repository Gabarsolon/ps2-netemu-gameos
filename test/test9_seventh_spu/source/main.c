/* Test 9: can a program take the seventh SPU, give it back and start the next program without a freeze?
 *
 * It starts itself again and again. loop.cfg next to it says how: a number of starts, what to do, and how long to wait
 * before the next start, in milliseconds. /dev_hdd0/tmp/loop.txt has the starts that are left. */
#include <stdio.h>
#include <string.h>
#include <ppu-lv2.h>
#include <sys/process.h>
#include <sys/systime.h>
#include <sys/file.h>
#include <sysmodule/sysmodule.h>
#include <sys/spu.h>
#include "lend.h"

#define FOLDER "/dev_hdd0/game/TESTHIM01/USRDIR/"
#define KERNEL 0x8000000000000000ULL
#define SPU_RECORD (KERNEL + 0x3490A8)      /* see port/source/kernel.c */
#define SIX_AND_ONE 0x0000000600000001ULL
#define SEVEN 0x0000000700000000ULL

SYS_PROCESS_PARAM(1001, 0x10000)

typedef unsigned long long ull;
enum { NOTHING = 0, SIX = 1, SEVENTH = 2, ONLY_SEVENTH = 3, KEEP = 4, WITH_THREADS = 5, HOLD = 6, HOLD_SIX = 7, LEND = 8, AUTOMATIC = 9, RAW_BUSY = 10, MAILBOX = 11, SIGNALS = 12, LEFTOVERS = 13, SIX_RAW = 40, SIX_RAW_AGAIN = 41 };

static u64 peek(u64 a) { lv2syscall1(6, a); return p1; }
static void poke(u64 a, u64 v) { lv2syscall2(7, a, v); }
static s32 want_spus(u32 all, u32 raw) { lv2syscall2(169, all, raw); return (s32)p1; }

static u32 read_file(const char *path, char *to, u32 size)
{
    s32 file;
    u64 got = 0;
    if (!sysLv2FsOpen(path, SYS_O_RDONLY, &file, 0, NULL, 0)) {
        sysLv2FsRead(file, to, size - 1, &got);
        sysLv2FsClose(file);
    }
    to[got] = 0;
    return (u32)got;
}

static void write_file(const char *path, const char *text)
{
    s32 file;
    u64 done;
    if (sysLv2FsOpen(path, SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0))
        return;
    sysLv2FsWrite(file, text, strlen(text), &done);
    sysLv2FsClose(file);
}

/* Copies main memory to its own memory without end, see the comments. */
static u32 busy_size = 64;
static u32 busy[32] __attribute__((aligned(128))) = {
    0x01a00185,                             /* rdch $5,$ch3: signal 1, the address to read from */
    0x42080003, 0x40800004, 0x42200006, 0x40800087, 0x40802008,     /* to 0x1000, 16 KiB, tag 1, get */
    0x21a00803, 0x21a00884, 0x21a00905, 0x21a00986, 0x21a00a07, 0x21a00a88, 0x327ffd00};
static u8 data[0x4000] __attribute__((aligned(0x4000)));

/* What the port's SPU programs leave behind: 1 an event mask, 2 a running decrementer, 4 a reservation of a cache line. */
static void add_leftovers(u32 which)
{
    static const u32 code[3][6] = {
        {0x40ffff89, 0x21a00089},                                   /* il $9,-1 ; wrch $ch1,$9 */
        {0x40ffff89, 0x21a00389},                                   /* il $9,-1 ; wrch $ch7,$9 */
        {0x21a00803, 0x21a00884, 0x21a00905, 0x4080680a, 0x21a00a8a, 0x01a00d89}};      /* getllar, rdch $9,$ch27 */
    u32 loop[7], n = 6;                                             /* the loop begins at word 6 and is relative */
    memcpy(loop, busy + n, sizeof loop);
    for (u32 i = 0; i < 3; i++)
        for (u32 k = 0; which >> i & 1 && k < 6 && code[i][k]; k++)
            busy[n++] = code[i][k];
    memcpy(busy + n, loop, sizeof loop);
    busy_size = ((n + 7) * 4 + 15) & ~15u;
}

#ifdef FILLER                               /* a file that makes this program as big as the port: GameOS decrypts it for longer */
__asm__(".section .data.filler,\"aw\"\n .globl filler\nfiller: .incbin \"" FILLER "\"\n .previous");
extern u8 filler[];
#endif

static int signals;                         /* like the port: signals add up, and some are never read */
static u32 start_thread(u32 *group)
{
    static struct { u32 type, to, size, padding, from, padding2; } segment;     /* see port/source/sound.c */
    static sysSpuImage image;
    sysSpuThreadGroupAttribute group_attribute;
    sysSpuThreadAttribute attribute;
    sysSpuThreadArgument argument;
    u32 thread = 0;
    segment.type = SPU_SEGMENT_TYPE_COPY;
    segment.size = busy_size;
    segment.from = (u32)(uintptr_t)busy;
    image.type = SPU_IMAGE_TYPE_USER;
    image.segments = (u32)(uintptr_t)&segment;
    image.segmentCount = 1;
    memset(&group_attribute, 0, sizeof group_attribute);
    memset(&attribute, 0, sizeof attribute);
    memset(&argument, 0, sizeof argument);
    group_attribute.nsize = attribute.nsize = 5;
    group_attribute.name = "busy";
    attribute.name = "busy";
    if (sysSpuThreadGroupCreate(group, 1, 16, &group_attribute) || sysSpuThreadInitialize(&thread, *group, 0, &image, &attribute, &argument)
        || (signals && sysSpuThreadSetConfiguration(thread, SPU_SIGNAL1_OR | SPU_SIGNAL2_OR)) || sysSpuThreadGroupStart(*group))
        return 0;
    sysSpuThreadWriteSignal(thread, 0, (u32)(uintptr_t)data);
    if (signals) {
        sysUsleep(5000);
        sysSpuThreadWriteSignal(thread, 0, ~0u);
        sysSpuThreadWriteSignal(thread, 1, ~0u);
    }
    return thread;
}

/* The raw SPUs work on the same program until the end, like in the port: their queues of copies are full when they are stopped. */
#define RAW(n, a) (*(volatile u32 *)(uintptr_t)(0xE0000000u + (n) * 0x100000u + (a)))
static int raw_busy;
static void start_raw(u32 n)
{
    for (u32 i = 0; i < busy_size / 4; i++)
        RAW(n, 4 * i) = busy[i];
    RAW(n, 0x44034) = 0;                                    /* the next instruction */
    RAW(n, 0x5400C) = (u32)(uintptr_t)data;                 /* signal 1 */
    __sync_synchronize();
    RAW(n, 0x4401C) = 1;                                    /* run */
}

/* The way of the port: the kernel gets the SPU back by itself (port/source/lend.S). The program loads a library, takes the SPU
 * again, loads once more, and gives it back at the end. */
static int take_again(void)
{
    for (int ms = 0; ms < 4000; ms += 10) {
        if (!lend_change(1))
            return ms;
        sysUsleep(10000);
    }
    return -1;
}

static int automatic(int left)
{
    char text[240];
    u32 raw[5], group[2], spus = 0, threads = 0, cause, status;
    int first, second = -2;
    s32 all = -1, load[2] = {99, 99};
    u64 record = peek(SPU_RECORD), lent[4];
    write_file("/dev_hdd0/tmp/loop.txt", "0 left, installs                                                   \n");
    int installed = lend_install();
    if (installed) {
        snprintf(text, sizeof text, "   0 left, not installed: %d                       \n", installed);
        write_file("/dev_hdd0/tmp/loop.txt", text);
        return -1;
    }
    lent[0] = lend_count();
    write_file("/dev_hdd0/tmp/loop.txt", "0 left, installed                                                  \n");
    first = take_again();
    if (first >= 0)
        all = want_spus(7, 5);
    for (; spus < 5; spus++) {
        lv2syscall2(160, (u64)(uintptr_t)&raw[spus], 0);
        if (p1)
            break;
        if (raw_busy)
            start_raw(raw[spus]);
    }
    for (; threads < 2 && start_thread(&group[threads]); threads++)
        ;
    sysUsleep(50000);
    lent[1] = lend_count();
    write_file("/dev_hdd0/tmp/loop.txt", "0 left, 7 SPUs, loads                                              \n");
    load[0] = sysModuleLoad(SYSMODULE_PNGDEC);
    lent[2] = lend_count();
    write_file("/dev_hdd0/tmp/loop.txt", "0 left, loaded, takes it again                                     \n");
    second = take_again();
    load[1] = sysModuleLoad(SYSMODULE_JPGDEC);
    lent[3] = lend_count();
    write_file("/dev_hdd0/tmp/loop.txt", "0 left, loaded twice                                               \n");
    int third = left & 1 ? take_again() : -3;       /* every other time it has the SPU at the end */
    for (u32 i = 0; i < threads; i++) {
        sysSpuThreadGroupTerminate(group[i], 0);
        sysSpuThreadGroupJoin(group[i], &cause, &status);
        sysSpuThreadGroupDestroy(group[i]);
    }
    for (u32 i = 0; raw_busy && i < spus; i++)
        RAW(raw[i], 0x4401C) = 0;
    sysUsleep(2000);
    u32 state = raw_busy && spus ? RAW(raw[0], 0x44024) : 0;
    for (u32 i = 0; i < spus; i++) {
        lv2syscall1(161, raw[i]);
    }
    s32 back = lend_change(0);              /* without this the XMB cannot start a program after the last one (measured) */
    lend_remove_call();
    snprintf(text, sizeof text, "%4d left, %s %x; all %x, %u raw, %u threads, loads %x %x, took after %d %d %d ms, back %x, lent %llu %llu %llu %llu; %llx %llx\n",
             left, raw_busy ? "10, raw" : "9, raw", (unsigned)state, (unsigned)all, (unsigned)spus, (unsigned)threads, (unsigned)load[0], (unsigned)load[1], first, second, third,
             (unsigned)back,
             (ull)lent[0], (ull)lent[1], (ull)lent[2], (ull)lent[3], (ull)peek(record), (ull)peek(record + 8));
    write_file("/dev_hdd0/tmp/loop.txt", text);
    return all || load[0] || load[1] || second < 0;
}

/* 6 raw SPUs and one for SPU threads: does the kernel allow it, which SPUs are they, and can it still borrow one? */
static void describe(char *to, u32 size, const char *what)
{
    u64 r = peek(SPU_RECORD);
    u32 used = strlen(to);
    snprintf(to + used, size - used, "%s %llx %llx %llx, free raw %x; ", what, (ull)peek(r), (ull)peek(r + 8), (ull)peek(r + 16),
             (unsigned)(peek(r + 8728) >> 32));
}

static u32 short_program(void)              /* what a thread answers that only says 7 */
{
    static const u32 code[4] = {0x40800383, 0x21a00e03, 0x00000101, 0x00000101};
    u32 kept[32], size = busy_size, group, cause = 99, status = 99;
    memcpy(kept, busy, sizeof kept);
    memcpy(busy, code, sizeof code);
    busy_size = sizeof code;
    start_thread(&group);
    sysSpuThreadGroupJoin(group, &cause, &status);
    sysSpuThreadGroupDestroy(group);
    memcpy(busy, kept, sizeof kept);
    busy_size = size;
    return cause << 16 | status;
}

static void six_raw(void)
{
    static char text[1200] = "0 left, six raw: ";
    u32 raw[6], spus = 0, group = 0, cause, status, answer[2];
    s32 load[2];
    #define SAY() write_file("/dev_hdd0/tmp/loop.txt", text)
    #define ADD(...) snprintf(text + strlen(text), sizeof text - strlen(text), __VA_ARGS__), SAY()
    ADD("installed %d; ", lend_install());
    ADD("took after %d ms; ", take_again());
    describe(text, sizeof text, "seven");
    ADD("7,6: ");
    s32 r = want_spus(7, 6);
    ADD("%x; ", (unsigned)r);
    describe(text, sizeof text, "then");
    for (; spus < 6; spus++) {
        lv2syscall2(160, (u64)(uintptr_t)&raw[spus], 0);
        if (p1)
            break;
        start_raw(raw[spus]);
    }
    ADD("%u raw; ", (unsigned)spus);
    describe(text, sizeof text, "now");
    answer[0] = short_program();
    ADD("thread says %x; ", (unsigned)answer[0]);
    start_thread(&group);
    sysUsleep(20000);
    load[0] = sysModuleLoad(SYSMODULE_PNGDEC);
    ADD("loaded %x, lent %llu; ", (unsigned)load[0], (ull)lend_count());
    describe(text, sizeof text, "lent");
    ADD("again after %d ms; ", take_again());
    describe(text, sizeof text, "back");
    u32 busy_now = 0;
    for (u32 i = 0; i < spus; i++)
        busy_now += RAW(raw[i], 0x44024) & 1;
    sysSpuThreadGroupTerminate(group, 0);
    sysSpuThreadGroupJoin(group, &cause, &status);
    sysSpuThreadGroupDestroy(group);
    answer[1] = short_program();
    ADD("%u raw at work, thread says %x; ", (unsigned)busy_now, (unsigned)answer[1]);
    if (spus == 6) {                        /* number 5 goes back to the threads, like when a video begins */
        RAW(5, 0x4401C) = 0;
        sysUsleep(2000);
        { lv2syscall1(161, raw[5]); }
        spus = 5;
        r = want_spus(7, 5);
        ADD("7,5: %x; ", (unsigned)r);
        describe(text, sizeof text, "then");
    }
    load[1] = sysModuleLoad(SYSMODULE_JPGDEC);
    ADD("loaded %x; ", (unsigned)load[1]);
    for (u32 i = 0; i < spus; i++)
        RAW(raw[i], 0x4401C) = 0;
    sysUsleep(2000);
    for (u32 i = 0; i < spus; i++)
        { lv2syscall1(161, raw[i]); }
    lend_change(0);
    lend_remove_call();
    describe(text, sizeof text, "end");
    ADD("done\n");
}

/* Like the port: two threads work on SPUs 5 and 6, and number 5 goes to the raw SPUs and back again and again. */
static void six_raw_again(int rounds)
{
    static char text[1200];
    u32 raw[6], spus = 0, group[2], cause, status;
    s32 r = 0, load = 0;
    u32 done = 0;
    snprintf(text, sizeof text, "0 left, again: ");
    ADD("installed %d; ", lend_install());
    ADD("took after %d ms; ", take_again());
    r = want_spus(7, 5);
    for (; spus < 5; spus++) {
        lv2syscall2(160, (u64)(uintptr_t)&raw[spus], 0);
        if (p1)
            break;
        start_raw(raw[spus]);
    }
    start_thread(&group[0]);
    start_thread(&group[1]);
    sysUsleep(50000);
    ADD("7,5: %x, %u raw, two threads; ", (unsigned)r, (unsigned)spus);
    for (; (int)done < rounds && !r; done++) {
        if (!done)
            ADD("asks; ");
        r = lend_change(3);
        if (!done)
            ADD("7,6: %x; ", (unsigned)r);
        if (r)
            break;
        { lv2syscall2(160, (u64)(uintptr_t)&raw[5], 0); r = (s32)p1; }
        if (!done)
            ADD("raw %x, id %u; ", (unsigned)r, (unsigned)raw[5]);
        if (r)
            break;
        start_raw(raw[5]);
        if (!done)
            ADD("works; ");
        sysUsleep(20000);
        if (done == 1) {
            load = sysModuleLoad(SYSMODULE_PNGDEC);
            ADD("loaded %x; ", (unsigned)load);
            ADD("again after %d ms; ", take_again());
        }
        RAW(raw[5], 0x4401C) = 0;
        sysUsleep(2000);
        { lv2syscall1(161, raw[5]); r = (s32)p1; }
        if (!done)
            ADD("ended %x; ", (unsigned)r);
        r = want_spus(7, 5);
        if (!done)
            ADD("7,5: %x; ", (unsigned)r);
        sysUsleep(20000);
    }
    ADD("%u rounds, last %x; ", (unsigned)done, (unsigned)r);
    lend_change(0);
    for (u32 i = 0; i < 2; i++) {
        sysSpuThreadGroupTerminate(group[i], 0);
        sysSpuThreadGroupJoin(group[i], &cause, &status);
        sysSpuThreadGroupDestroy(group[i]);
    }
    for (u32 i = 0; i < spus; i++)
        RAW(raw[i], 0x4401C) = 0;
    sysUsleep(2000);
    for (u32 i = 0; i < spus; i++)
        { lv2syscall1(161, raw[i]); }
    lend_remove_call();
    describe(text, sizeof text, "end");
    ADD("done\n");
}

int main(void)
{
    char text[200];
    int left = 0, what = 0, wait = 0, spus = 0;
    s32 took = -1, gave = -1, module = 99;
    u32 raw[5], group[2] = {0, 0}, threads = 0, again = 0;
    s64 released = 99;
    u64 record = peek(SPU_RECORD), counts;

    read_file(FOLDER "loop.cfg", text, sizeof text);
    sscanf(text, "%d %d %d", &left, &what, &wait);
    if (left <= 0)
        return 0;
#ifdef FILLER
    *(volatile u8 *)filler;                 /* keeps it */
#endif
    if (what == SIX_RAW || what == SIX_RAW_AGAIN) {
        what == SIX_RAW ? six_raw() : six_raw_again(wait);
        return 0;
    }
    if (what == AUTOMATIC || what == RAW_BUSY || what == MAILBOX || what == SIGNALS || what >= LEFTOVERS) {
        if (what >= LEFTOVERS)              /* 13: all, otherwise 13 + the sum of which ones */
            add_leftovers(what == LEFTOVERS ? 7 : what - LEFTOVERS);
        raw_busy = what == RAW_BUSY || what == MAILBOX;
        signals = what == SIGNALS;
        if (what == MAILBOX) {              /* each SPU also leaves a message in its outbound mailbox that nobody reads */
            memmove(busy + 2, busy + 1, 12 * sizeof busy[0]);
            busy[1] = 0x21a00e05;           /* wrch $ch28,$5 */
        }
        if (automatic(left))
            return 1;
        snprintf(text, sizeof text, "%d %d %d                \n", left - 1, what, wait);
        write_file(FOLDER "loop.cfg", text);
        if (left > 1)
            sysProcessExitSpawn2(FOLDER "LOOP.SELF", NULL, NULL, 0, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_64K);
        return 0;
    }
    counts = peek(record);
    if (what == SIX || what == HOLD_SIX)
        took = want_spus(6, 5);
    if (what >= SEVENTH && what != HOLD_SIX && (counts == SIX_AND_ONE || counts == SEVEN) && !(took = want_spus(7, 0))) {
        poke(record, SEVEN);
        took = want_spus(7, 5);
    }
    if (what == SIX || what == SEVENTH || what == HOLD || what == HOLD_SIX || what == KEEP || what == WITH_THREADS || what == LEND)
        for (; spus < 5; spus++) {
            lv2syscall2(160, (u64)(uintptr_t)&raw[spus], 0);
            if (p1)
                break;
        }
    if (what == WITH_THREADS || what == LEND)
        for (; threads < 2 && start_thread(&group[threads]); threads++)
            ;
    sysUsleep(100000);
    if (what == HOLD || what == HOLD_SIX) {
        write_file("/dev_hdd0/tmp/loop.txt", "0 left, it holds the SPUs now\n                                        ");
        sysUsleep(2000000);
        module = sysModuleLoad(SYSMODULE_PNGDEC);       /* GameOS has to decrypt it */
        write_file("/dev_hdd0/tmp/loop.txt", "0 left, the library is there \n                                        ");
        sysUsleep(1000 * wait);
        wait = 0;
    }
    if (what == LEND && !took) {            /* gives it back while both threads work, loads a library, looks at the threads */
        u64 spu = peek(record + 6 * 0x438 + 0x20);
        poke(record, SIX_AND_ONE);
        gave = want_spus(6, 5);
        lv2syscall8(10, spu, 0, 0, 0, 0, 0, 0, 54);
        released = (s64)p1;
        write_file("/dev_hdd0/tmp/loop.txt", "0 left, it is lent                                                 \n");
        module = sysModuleLoad(SYSMODULE_PNGDEC);
        took = 1;
    }
    for (u32 i = 0; i < threads; i++) {
        u32 cause, status;
        sysSpuThreadGroupTerminate(group[i], 0);
        sysSpuThreadGroupJoin(group[i], &cause, &status);
        again += !!sysSpuThreadGroupDestroy(group[i]);
    }
    for (int i = 0; i < spus; i++) {
        lv2syscall1(161, raw[i]);
    }
    if (what >= SEVENTH && what != KEEP && what != HOLD_SIX && !took) {
        poke(record, SIX_AND_ONE);
        u64 spu = peek(record + 6 * 0x438 + 0x20);      /* the hypervisor's number of the seventh SPU */
        gave = want_spus(6, (u32)peek(record + 8));
        if (!gave) {                        /* the kernel does not look whether the hypervisor let it go: ask once more */
            lv2syscall8(10, spu, 0, 0, 0, 0, 0, 0, 54);
            released = (s64)p1;
        }
    }
    snprintf(text, sizeof text, "%4d left, %d %4d; took %x, %d raw, %u threads, %u not gone, gave %x, again %d, module %x; %llx %llx %llx\n", left, what, wait, (unsigned)took, spus,
             threads, again, (unsigned)gave, (int)released, (unsigned)module, (ull)counts, (ull)peek(record), (ull)peek(record + 8));
    write_file("/dev_hdd0/tmp/loop.txt", text);
    snprintf(text, sizeof text, "%d %d %d                \n", left - 1, what, wait);
    write_file(FOLDER "loop.cfg", text);
    sysUsleep(1000 * wait);
    if (left > 1)
        sysProcessExitSpawn2(FOLDER "LOOP.SELF", NULL, NULL, 0, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_64K);
    return 0;
}
