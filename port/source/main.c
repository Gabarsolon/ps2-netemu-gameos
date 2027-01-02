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
#include <sys/thread.h>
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
void sleep_us(u32 us) { lv2syscall1(141, us); }

/* Test help: wait this long after every line, so that the line can be read over FTP before a freeze. */
static u32 log_pause, pause_wanted;

/* Once the emulator runs, lines go to memory and log_thread writes them: an interrupt thread must not wait (see
 * interrupt_entry), and a write to the disk takes milliseconds. Before that they are written at once, for a crash. */
enum { LOG_SIZE = 0x20000 };
static char log_text[LOG_SIZE];
static volatile u32 log_end, log_written, log_later, log_thread_ended;

void LOG(const char *format, ...)
{
    char line[256];
    va_list list;
    u64 written;
    va_start(list, format);
    int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    if (n >= (int)sizeof line)
        n = sizeof line - 1;
    if (log_later && !log_pause) {
        u32 at = __sync_fetch_and_add(&log_end, (u32)n);
        for (int i = 0; i < n; i++)
            log_text[(at + i) % LOG_SIZE] = line[i];
        return;
    }
    sysLv2FsWrite(out, line, n, &written);
    sysLv2FsFsync(out);
    if (log_pause)
        sleep_us(log_pause);
}

static void log_write(u32 end)
{
    u64 written;
    if (end - log_written > LOG_SIZE)                       /* the disk was too slow: the oldest lines are gone */
        log_written = end - LOG_SIZE;
    while (log_written != end) {
        u32 at = log_written % LOG_SIZE, n = end - log_written;
        if (n > LOG_SIZE - at)
            n = LOG_SIZE - at;
        sysLv2FsWrite(out, log_text + at, n, &written);
        log_written += n;
    }
    sysLv2FsFsync(out);
}

/* Writes what was there one round earlier, so that every line in it is complete. */
static void log_thread(void *unused)
{
    (void)unused;
    u32 end = log_end;
    while (log_later) {
        sleep_us(100000);
        u32 next = log_end;
        if (log_written != end)
            log_write(end);
        end = next;
    }
    log_thread_ended = 1;
    sysThreadExit(0);
}

static void log_to_memory(void)
{
    sys_ppu_thread_t thread;
    log_later = 1;
    sysThreadCreate(&thread, log_thread, NULL, 1500, 0x4000, 0, (char *)"log");
}

/* From here on lines are written at once again. */
static void log_to_file(void)
{
    if (!log_later)
        return;
    log_later = 0;
    /* Two writers would push log_written past the end, and then 4 GiB go to the disk. A busy disk can take long. */
    while (!log_thread_ended)
        sleep_us(10000);
    log_write(log_end);
}

/* Test help: stops every raw SPU, says where it was, and writes its local store to /dev_hdd0/tmp/port_spu<n>.bin. */
/* Test help: stops the SPUs for a moment, saves where they are, their registers and their memory, and lets them go on.
 * A small program in the place of some code of theirs stores the registers. */
static void snapshot(void)
{
    static const u32 code[RAW_SPUS] = {0x30000, 0x1000, 0x8000, 0x15000, 0x4000};
    enum { PLACES = 24, STORE = 128 * 4 + 16, WORDS = (STORE + 2048) / 4 };
    static u32 saved[RAW_SPUS][WORDS], next[RAW_SPUS], part[0x1000];
    s32 file;
    u64 done;
    for (u32 i = 0; i < PLACES; i++) {
        char line[100];
        int at = 0;
        for (u32 n = 0; n < RAW_SPUS; n++) {
            u32 ps = SPU_LS(n) + 0x40000;
            U32(ps + 0x401C) = 0;
            while (U32(ps + 0x4024) & 1)
                ;
            at += snprintf(line + at, sizeof line - at, " %x", (unsigned)(next[n] = U32(ps + 0x4034)));
            if (i < PLACES - 1)
                U32(ps + 0x401C) = 1;
        }
        LOG("  SPUs at%s\n", line);
        if (i < PLACES - 1)
            sleep_us(1700);
    }
    for (u32 n = 0; n < RAW_SPUS; n++) {
        u32 ps = SPU_LS(n) + 0x40000, to = SPU_LS(n) + code[n];
        for (u32 i = 0; i < WORDS; i++)
            saved[n][i] = U32(to + i * 4);
        for (u32 i = 0; i < 128; i++)
            U32(to + i * 4) = 0x20800000 | (code[n] + STORE + i * 16) >> 2 << 7 | i;
        U32(to + 128 * 4) = 0;
        __asm__ volatile("sync");
        U32(ps + 0x4034) = code[n];
        U32(ps + 0x401C) = 1;
        do
            sleep_us(100);
        while (U32(ps + 0x4024) & 1);
    }
    if (!sysLv2FsOpen("/dev_hdd0/tmp/port_snap.bin", SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0)) {
        for (u32 n = 0; n < RAW_SPUS; n++)
            for (u32 a = 0; a < 0x40000; a += sizeof part) {
                for (u32 i = 0; i < sizeof part / 4; i++)
                    part[i] = U32(SPU_LS(n) + a + i * 4);
                sysLv2FsWrite(file, part, sizeof part, &done);
            }
        sysLv2FsWrite(file, saved, sizeof saved, &done);
        sysLv2FsWrite(file, next, sizeof next, &done);
        sysLv2FsClose(file);
    }
    for (u32 n = 0; n < RAW_SPUS; n++) {
        u32 ps = SPU_LS(n) + 0x40000;
        for (u32 i = 0; i < WORDS; i++)
            U32(SPU_LS(n) + code[n] + i * 4) = saved[n][i];
        __asm__ volatile("sync");
        U32(ps + 0x4034) = next[n];
        U32(ps + 0x401C) = 1;
    }
    LOG("snapshot saved\n");
}

void dump_spus(void)
{
    static u32 part[0x1000];
    dump_stacks();
    for (u32 n = 0; n < RAW_SPUS; n++) {
        u32 at = SPU_LS(n) + 0x40000, status = U32(at + 0x4024), queue = U32(at + 0x3104), tags = U32(at + 0x322C);
        char name[40];
        s32 file;
        u64 done;
#ifdef CONSOLE
        U32(at + 0x401C) = 0;               /* RPCS3 never returns from this while the program loops */
#endif
        for (u32 i = 0; i < 20 && U32(at + 0x4024) & 1; i++)
            sleep_us(1000);
        LOG("SPU %u: status %x, then %x at %x, DMA queue %x, tags %x, mailbox %x\n", (unsigned)n, (unsigned)status,
            (unsigned)U32(at + 0x4024), (unsigned)U32(at + 0x4034), (unsigned)queue, (unsigned)tags, (unsigned)U32(at + 0x4014));
        u64 errors = 0, interrupts = 0;
        { lv2syscall3(154, n, 0, PTR(&errors)); }
        { lv2syscall3(154, n, 2, PTR(&interrupts)); }
        LOG("  errors %llx, interrupts %llx\n", (unsigned long long)errors, (unsigned long long)interrupts);
        if (n == 0) {                       /* tools/spudma.py with TRACE_IOP=1: its last transfers, the newest last */
            u32 last = U32(SPU_LS(0) + 0x3F800);
            for (u32 i = 1; i <= 32; i++) {
                u32 slot = SPU_LS(0) + 0x3F400 + ((last + 16 * i) & 0x1F0);
                LOG("  transfer at %x: %08x\n", (unsigned)U32(slot + 0x200), (unsigned)U32(slot));
            }
        }
        snprintf(name, sizeof name, "/dev_hdd0/tmp/port_spu%u.bin", (unsigned)n);
        if (sysLv2FsOpen(name, SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0))
            continue;
        for (u32 a = 0; a < 0x40000; a += sizeof part) {
            for (u32 i = 0; i < sizeof part / 4; i++)
                part[i] = U32(SPU_LS(n) + a + i * 4);
            sysLv2FsWrite(file, part, sizeof part, &done);
        }
        sysLv2FsClose(file);
    }
    s32 file;                               /* the graphics commands the main CPU wrote */
    u64 done;
    if (!sysLv2FsOpen("/dev_hdd0/tmp/port_commands.bin", SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0)) {
        sysLv2FsWrite(file, (void *)0xB5390000, 0x20000, &done);
        sysLv2FsClose(file);
    }
}

#ifdef CONSOLE
/* The graphics chip must let go of the local stores before the SPUs go back to GameOS. */
/* Test help: the next run writes over the log, so a reload leaves a copy in port_old.log. */
static void keep_log(void)
{
    static u8 part[0x4000];
    s32 from, to;
    u64 got, done;
    if (sysLv2FsOpen("/dev_hdd0/tmp/port.log", SYS_O_RDONLY, &from, 0, NULL, 0))
        return;
    if (!sysLv2FsOpen("/dev_hdd0/tmp/port_old.log", SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &to, 0666, NULL, 0)) {
        while (!sysLv2FsRead(from, part, sizeof part, &got) && got)
            sysLv2FsWrite(to, part, got, &done);
        sysLv2FsClose(to);
    }
    sysLv2FsClose(from);
}

#define COMMAND_FILE "/dev_hdd0/tmp/port.cmd"
#define PROGRAM "/dev_hdd0/game/TESTHIM01/USRDIR/PORT.SELF"
/* The list of games: the same program as EBOOT.BIN. That one is signed like a store application, and another program cannot start
 * it, the XMB comes instead (measured). */
#define LAUNCHER "/dev_hdd0/game/TESTHIM01/USRDIR/MENU.SELF"
#define OLD_MENU "/dev_hdd0/game/TESTHIM01/USRDIR/port.menu"     /* tells the list to close GameOS's menu */
static volatile u32 again, quick, set_up_done;

static void clean_up(void)
{
    log_to_file();
    for (u32 n = 0; n < RAW_SPUS && n < spus; n++)
        for (u32 class = 0; class <= 2; class++) {
            lv2syscall3(151, n, class, 0);                                  /* interrupt mask: none */
        }
    finish_interrupts();                                                    /* before shutting_down, which blocks handlers */
    if (!quick) {
        sound_state();
        display_save(1);
    }
    shutting_down = 1;
    LOG("threads stop\n");
    pads_stop();
#ifdef CONSOLE
    second_back_end_stop();
#endif
    /* Before the SPU threads end: now the kernel moves the one on the seventh SPU away, with all its copies finished. When a thread
     * ended on that SPU, GameOS's own program got stuck there afterwards, and the console froze (measured). */
    give_spus_back();
    sound_stop();
    audio_stop();
    sleep_us(20000);
    for (u32 n = 0; n < RAW_SPUS && n < spus; n++)
        *(volatile u32 *)(uintptr_t)(SPU_LS(n) + 0x4401C) = 0;              /* run control: stop */
    sleep_us(20000);
    for (u32 n = 0; n < RAW_SPUS && n < spus; n++)
        LOG("SPU %u stopped: %x\n", (unsigned)n, (unsigned)U32(SPU_LS(n) + 0x44024));
    drive_stop();
    cards_save();
    stop_fault_reports();
    LOG("graphics: %x\n", (unsigned)graphics_close());
    /* Only the ones that exist: the emulator asks for 7. With the seventh SPU in use, number 6 is one of the scheduler's, and the
     * kernel crashes when a program wants to destroy it as a raw one (measured). */
    for (u32 n = 0; n < RAW_SPUS && n < spus; n++) {
        lv2syscall1(161, n);
        LOG("SPU %u: %x\n", (unsigned)n, (unsigned)p1);
    }
    vector_mode(0);
    LOG("cleaned up\n");
}

/* Ends a trial run in any case, so that the console gets back to the XMB. */
static void end_of_trial(void *unused)
{
    (void)unused;
    s32 file;
    u64 got = 0;
    char text[8] = "";
    u32 seconds = 0;                        /* how long, from a file; 0 or no file: 20 s, 999: no end */
    if (!sysLv2FsOpen("/dev_hdd0/game/TESTHIM01/USRDIR/port.time", SYS_O_RDONLY, &file, 0, NULL, 0)) {
        sysLv2FsRead(file, text, sizeof text - 1, &got);
        sysLv2FsClose(file);
        for (char *c = text; *c >= '0' && *c <= '9'; c++)
            seconds = seconds * 10 + (*c - '0');
    }
    if (!seconds)
        seconds = 20;
    /* A command from the PC (a file) ends the run early: "r" starts the program again, with whatever has been uploaded since,
     * "q" goes back to the XMB. An upper case letter saves the dumps first. */
    char command = 0;
    sysLv2FsUnlink(COMMAND_FILE);           /* what nobody has read in an earlier run */
    for (u32 quarter = 0; !command && (seconds == 999 || quarter < seconds * 4); quarter++) {
        sleep_us(250000);
        if (!sysLv2FsOpen(COMMAND_FILE, SYS_O_RDONLY, &file, 0, NULL, 0)) {
            got = 0;
            memset(text, 0, sizeof text);
            sysLv2FsRead(file, text, sizeof text - 1, &got);
            sysLv2FsClose(file);
            if (got)
                command = text[0], sysLv2FsUnlink(COMMAND_FILE);
            if (command == 'i') {                           /* test help: the picture on the TV */
                display_save(0);
                command = 0;
            }
            if (command == 's' || command == 'p') {
                command == 's' ? snapshot() : profile(text + 1);
                command = 0;
            }
#ifdef CONSOLE
            if (command == '1' || command == '2') {         /* test help: graphics back ends */
                most_back_ends = command - '0';
                command = 0;
            }
#endif
        }
        if (quit_wanted)
            command = 'q';
        /* Now and then the set-up stops for good while it clears an SPU. The reason is not known, a new start helps. */
        if (!set_up_done && !log_pause && quarter == 80) {
            LOG("the set-up hangs, clearing %x: new start\n", (unsigned)clearing);
            command = 'r';
        }
    }
    again = (command | 0x20) == 'r' ? AGAIN : quit_wanted == 2 ? MENU : XMB;
    if (command >= 'a')
        quick = 1;
    if (!quick && pause_wanted)
        sleep_us(30000000);
    log_pause = 0;
    if (!quick) {
        sample_cpu();
        dump_spus();
    }
    leave(quit_wanted ? "the player quits" : command ? "the PC asks for it" : "the trial time is over");
}
#endif

void leave(const char *why)
{
    static volatile u32 once;
    while (__sync_lock_test_and_set(&once, 1))
        sleep_us(1000000);
    LOG("port stopped: %s\n", why);
#ifdef CONSOLE
    if (again == MENU)
        close_system_menu();
    clean_up();
    if (again) {
        s32 note;
        if (again != MENU)
            keep_log();
        else if (system_menu && !sysLv2FsOpen(OLD_MENU, SYS_O_WRONLY | SYS_O_CREAT, &note, 0666, NULL, 0))
            sysLv2FsClose(note);
        LOG("next: %s\n", again == MENU ? LAUNCHER : PROGRAM);
        sysProcessExitSpawn2(again == MENU ? LAUNCHER : PROGRAM, NULL, NULL, 0, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_64K);
        LOG("it does not start\n");
    }
#endif
    lv2syscall1(22, 1);
    for (;;)
        ;
}

/* Ends the run without dumps. Then comes the XMB, this program again, or the list of games. */
void end_run(int next, const char *why)
{
#ifdef CONSOLE
    again = (u32)next;
    quick = 1;
    log_pause = 0;
#else
    (void)next;
#endif
    leave(why);
}

/* --- what trap.S reads: table of contents, thread pointers, and where the main CPU thread's stack is --- */
u64 port_state[8] __attribute__((aligned(16)));

extern u64 emu_call(u32 code, const u64 *args);
u64 emu(u32 code, u64 a, u64 b, u64 c, u64 d)
{
    u64 args[9] = {a, b, c, d, 0, 0, 0, 0, 0};
    return emu_call(code, args);
}

/* --- memory --- */
#define PAGE_64K 0x200
#define PAGE_1M 0x400
/* Call 327 (report faults to a queue, see sched.c) accepts a range that SPUs can use only with 0x10000, which needs the access
 * rights in the low digit. Leaving the SPUs out (0x20c) and giving them a second view
 * elsewhere did not work: the IOP program never got its first instructions. The reason is not known. */
#define REPORT_FAULTS 0x1000F
#define PPU_SPU 0
static s32 reserve(u32 size, u32 page, u32 *a) { lv2syscall4(330, size, page, 0x10000000, PTR(a)); return (s32)p1; }
static s32 shm_create(u32 size, u32 page, u32 *id) { lv2syscall4(332, 0xFFFF000000000000ULL, size, page, PTR(id)); return (s32)p1; }
static s32 shm_map(u32 a, u32 id) { lv2syscall3(334, a, id, 0x40000); return (s32)p1; }

enum { EE_LOW, EE_HIGH, EE_ROM, IOP_RAM, IOP_SPAD, SPU2_RAM, SOUND, SCRATCH, VU0_DATA, GS_MEM, RING, SPU5, SPU6, SPU7, BLOCKS };
static const u32 block_size[BLOCKS] = {0x100000, 0x1F00000, 0x400000, 0x200000, 0x10000, 0x200000, 0x10000, 0x100000,
                                       0x10000, 0x1700000, 0x1000000, 0x60000, 0x60000, 0x60000};
static const struct { u32 at, block; } view[] = {
    {EE_BASE, EE_LOW},              {EE_BASE + 0x100000, EE_HIGH},
    {EE_BASE + 0x20000000, EE_LOW}, {EE_BASE + 0x20100000, EE_HIGH}, {EE_BASE + 0x30100000, EE_HIGH},
    {EE_BASE + 0x1FC00000, EE_ROM}, {EE_BASE + 0x3FC00000, EE_ROM}, /* 0x9fc00000 and 0xbfc00000 */
    {EE_BASE + 0x70000000, SCRATCH},
    /* The PS2's kernel maps 0xffff8000 to 0x78000, for stacks that start at 0; the idle thread has one. Nobody reads it at the
     * other address, so the unused end of the scratchpad's block serves. */
    {EE_BASE + 0x7FF00000, SCRATCH},
    {IOP_BASE, IOP_RAM},            {IOP_BASE + 0x1F800000, IOP_SPAD}, {IOP_BASE + 0x1FC00000, EE_ROM},
    {SPU2_BASE, SPU2_RAM},          {SPU2_BASE + 0x200000, SPU2_RAM},  {SOUND_BASE, SOUND},
    /* VU0 sees VU1's registers behind its data memory. The real ones are in the VU1 program's local store; here VU0 gets
     * plain memory, the free start of its own block. The PS2's kernel only clears them. To do for games that use them. */
    {0x91000000, VU0_DATA},         {0x91010000, VU0_DATA},
    {GS_BASE, GS_MEM},             {RING_BASE, RING},
    {SPU_SHADOW, SPU5}, {SPU_SHADOW + 0x100000, SPU6}, {SPU_SHADOW + 0x200000, SPU7},
};

/* The graphics chip can only use memory in 1 MiB pages, and all of a 256 MiB range has to have the same page size. The
 * scratchpad shares its range with the graphics memory. */
static u32 page_of(u32 block) { return block == SCRATCH || block == GS_MEM ? PAGE_1M : PAGE_64K; }

static void window(u32 size, u32 page, u32 wanted)
{
    u32 base = 0;
    s32 r = reserve(size, page, &base);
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
    window(0x60000000u, PAGE_64K | REPORT_FAULTS, EE_BASE);
    graphics_open();
    window(0x10000000u, PAGE_1M, 0xB0000000u);
    for (u32 i = 0; i < BLOCKS; i++)
        if ((r = shm_create(block_size[i], page_of(i), &id[i])) != 0) {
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

/* Test help: says when a step has overwritten the emulator's code. */
static void code_check(void)
{
    static u32 sum[0x28];
    for (u32 page = 0; page < 0x27; page++) {
        u32 total = 0, zero = 0, first = 0;
        for (u32 a = 0x19000 + page * 0x10000; a < 0x19000 + (page + 1) * 0x10000; a += 4) {
            total = total * 31 + U32(a);
            if (!U32(a) && !zero++)
                first = a;
        }
        if (sum[page] && sum[page] != total)
            LOG("  CODE CHANGED near %x, %u zero words, first %x\n", (unsigned)(0x19000 + page * 0x10000), (unsigned)zero, (unsigned)first);
        sum[page] = total;
    }
}

/* Test help: the address of the step before which the program ends, as text in a file. */
static u32 cut_at;
/* With the file port.again it does not end there: it waits for the seventh SPU and starts itself again, to look for rare freezes. */
static void leave_early(const char *why)
{
#ifdef CONSOLE
    sysFSStat file;
    if (!sysLv2FsStat("/dev_hdd0/game/TESTHIM01/USRDIR/port.again", &file)) {
        again = AGAIN;
        quick = 1;
        for (u32 i = 0; i < 300 && !has_seventh_spu(); i++)
            sleep_us(10000);
        LOG("seventh SPU: %d\n", has_seventh_spu());
        sleep_us(300000);
    }
#endif
    leave(why);
}
static void step(u32 code)
{
    LOG("  %x\n", (unsigned)code);
    if (code == cut_at)
        leave_early("cut");
}
static int from_drive = 1;
#define STEP(code, ...) (step(code), emu(code, __VA_ARGS__), code_check())
static void set_up(void)
{
    static const u32 map_of_spu[7] = {0x20840, 0x208C0, 0x20940, 0x20980, 0x20A00, 0x20A50, 0x20A90};
    static const u32 program[5][2] = {{0, 0x9346B0}, {1, 0x9481E8}, {6, 0x9346C8}, {2, 0x9346F8}, {3, 0x934698}};
    /* number 1 is the graphics back end here, not the sound program: see tools/spuaddr.py */

    for (u32 i = 0; i < 4; i++)
        U64(0x933F80 + 0x180 + 8 * i) = 0x7FFFFFFFFFFFFFFFULL;          /* no event timer is running */
    U64(0x933F80 + 0x1D8) = 1;
    U32(0x300334) = 1;
    LOG("set-up\n");
#ifdef CONSOLE
    if (from_drive)
        drive_unlock();                     /* with 7 SPUs taken it does not work any more */
    take_spus(5);
#else
    lv2syscall2(169, 6, 5);
    LOG("  6 SPUs, 5 of them raw: %x\n", (unsigned)p1);
#endif
    STEP(0x1139AC, 0, 0, 0, 0);
    for (u32 i = 0; i < 5; i++)
        STEP(0x11289C, program[i][0], program[i][1], 0, 0);
    STEP(0x11A610, 0, 0, 0, 0);
    STEP(0x205F4, -1, value(0x9316C0), value(0x9316D8), 0);
    STEP(0x20708, 0, 0, 0, 0);
    graphics_connect();
#ifdef CONSOLE
    vector_mode(1);
    display_prepare(GS_BASE);
#endif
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

/* tools/spudma.py gives each SPU program a table that turns its addresses into addresses of this process. These
 * entries were open there. Each one is the new address minus the SPU address it belongs to, modulo 2^32. */
static u32 real_control;    /* 1: the front end drives the real graphics registers. RPCS3 cannot run commands out of a local store. */
#define FRONT_END_CONTROL (real_control ? 0 : PTR(fake_control) - 0xA0100000u)
static void finish_spu_tables(void)
{
    const struct { u32 word, value; } open[] = {
        {0x1C1CE34, 0x757000 - 0xD0000000u}, {0x1C56934, 0x757000 - 0xD0000000u}, {0x8B3634, 0x757000 - 0xD0000000u},
        {0x8BF234, 0x757000 - 0xD0000000u},  {0x1C7F034, 0x757000 - 0xD0000000u}, {0x1CCA7B4, 0x757000 - 0xD0000000u},
        {0x1C1CE40, memory(0x10000)},                               /* a ring of 64 KiB for the trace that the IOP program keeps */
        /* graphics registers: three programs get their address from the main CPU code, which already has the new one.
         * spu_spu2 reads the reports at 0xa0020000 itself. */
        {0x1C7F028, FRONT_END_CONTROL}, {0x1C8FE28, 0}, {0x1CCA7A8, 0}, {0x1C56928, 0xA0300000u - 0xA0020000u},
        {0x1C5690C, 0xC0000000u - 0x30000000u},                     /* video memory */
        {0x8BF240, RING_BASE},
        {0x8B3604, 0x9100C000u - 0x11004000u},                      /* VU0 data memory, for DMA from EE memory */
    };
    for (u32 i = 0; i < sizeof open / sizeof *open; i++)
        U32(open[i].word) = open[i].value;
}

/* On the console the graphics front end and the back ends need none of the address stubs of tools/spudma.py: every address they use
 * is the same in this process. The one exception is the shared page at 0xd0000000, which the front end gets as a parameter, so
 * it gets the real address instead. A stub takes about 100 cycles and the front end runs a million of them a second, so this puts
 * the original instructions back. */
#define FRONT_END 0x1C58400                 /* the programs as the emulator loads them */
#define BACK_END 0x1C7F400
static u32 without_stubs(u32 program, u32 code, u32 code_end, u32 stubs, u32 stubs_end)
{
    u32 count = 0;
    for (u32 a = code; a < code_end; a += 4) {
        u32 w = U32(program + a), to = (a + (u32)(s32)(s16)(w >> 7) * 4) & 0x3FFFC;
        if ((w & 0xFF80007F) != 0x32000000 || to < stubs || to >= stubs_end)        /* br to a stub */
            continue;
        u32 copy = U32(program + to), shift = U32(program + to + 8), from;
        if (copy >> 24 == 0x04)             /* ori copy,x,0 */
            from = copy >> 7 & 127;
        else if (shift >> 21 == 0x079)      /* rotmi a,x,-28 */
            from = shift >> 7 & 127;
        else
            leave("unknown address stub");
        U32(program + a) = 0x10Du << 21 | 18 << 7 | from;                           /* wrch $ch18,x */
        count++;
    }
    return count;
}

/* Before 0x20588, which copies the programs into the SPUs. */
static void graphics_without_stubs(void)
{
    if (!real_control)                      /* RPCS3: the front end's control registers are somewhere else */
        return;
    u32 front = without_stubs(FRONT_END, 0xC00, 0x16400, 0x26C60, 0x27000), back = without_stubs(BACK_END, 0x500, 0xF800, 0x10A60, 0x11080);
    LOG("graphics programs: %u and %u transfers without a stub\n", (unsigned)front, (unsigned)back);
    if (front != 68 || back != 32)
        leave("wrong number of address stubs");
}

/* Behind 0x20588, which fills in the parameters, and before 0x20360, which starts the programs. */
static void real_shared_page(void)
{
    u32 parameters = (u32)U64(0x74DAA0);
    if (!real_control)
        return;
    if (U32(parameters + 0x34) != 0xD0000000u)
        leave("no shared page in the graphics parameters");
    U32(parameters + 0x34) = 0x757000;
}

static void set_up_2(void)
{
    u32 to = EE_BASE + 0x1FC00000;
    memset((void *)to, 0, 0x400000);
    memcpy((void *)to, (void *)0x950A00, 0xB20A00 - 0x950A00);          /* the PS2's ROM */
    finish_spu_tables();
    graphics_without_stubs();
    U64(0x1BD9800 + 0x3000) = 0x4300;                                   /* see tools/spuaddr.py */
    LOG("second part\n");
    STEP(0x191BC, 0, 0, 0, 0);
    STEP(0x1E808, 0xB46100, 0, 0, 0);
    STEP(0x20588, 0, 0, 0, 0);
    /* 0x1cc90, 0x1bfbc and 0x1e584 set the video mode through the display's registers. GameOS has them. */
    graphics_watch();
    display_start();
    real_shared_page();
    STEP(0x20360, 0, 0, 0, 0);
    /* Memory for USB and Bluetooth. Their tasks do not run, because GameOS has the devices, but other code uses the memory. */
    U64(0x934958 + 0x20) = U64(0x934958 + 0x28) = memory(0x60000);      /* its pool: address, address for devices */
    U64(0x934988 + 0x20) = U64(0x934988 + 0x28) = memory(0x80000);      /* the next one holds the object made at 0xb28c4 */
    STEP(0xB9D54, 0, 0, 0, 0);
    STEP(0xB28C4, 0, 0, 0, 0);                                          /* the USB controller that PS2 programs see */
    pads_start();
    STEP(0x133C80, 0, 0, 0, 0);
    STEP(0x12BE04, 0, 0, 0, 0);
    /* It opens the console's encryption device for encrypted memory cards, which GameOS keeps for itself. A card command also
     * marks what it changes in the buffer of that device, for raw cards too. */
    STEP(0x137AF8, 0, 0, 0, 0);
    U64(0x245D000 + 0x20) = memory(0x20000);
    STEP(0x1D768, 0, 0, 0, 0);
    STEP(0x200E4, 0, 0, 0, 0);
    STEP(0x122B68, 0, 0, 0, 0);
    STEP(0x20094, 0, 0, 0, 0);
    sound_start();
    audio_start();
    STEP(0x1EC84, 0, 0, 0, 0);
    STEP(0x1FBC0, 0, 0, 0, 0);
    STEP(0x1F54C, 0, 0, 0, 0);
    /* State 1 means: the decoder is in, the second graphics back end (SPU 7) is out. Calls 22 keep it that way. */
    U32(0xB46080) = 1;
    video_start();
    STEP(0x1FB80, 0, 0, 0, 0);
    STEP(0x1F900, 0, 0, 0, 0);
    STEP(0x1FAB0, 0, 0, 0, 0);
    STEP(0x1E724, 0, 0, 0, 0);
    /* The emulator sets these in the SPUs' privileged registers (0x1ecf4, 0x1f940, 0x20520), which a process cannot reach.
     * 1 and 2: several senders' bits add up in signal register 1 and 2, instead of the last one winning. */
    LOG("front end at %llx\n", (unsigned long long)U64(0x305F240 + 56));
    static const struct { u32 spu, mode; } modes[] = {{0, 3}, {2, 2}, {4, 3}};
    for (u32 i = 0; i < sizeof modes / sizeof *modes; i++) {
        lv2syscall2(196, modes[i].spu, modes[i].mode);
        LOG("SPU %u signal mode: %x\n", (unsigned)modes[i].spu, (unsigned)p1);
    }
    LOG("second part done\n");
}

/* A trial run ends after the stage whose digit is in this file. Without the file everything runs. A second digit is the
 * pause after every line of the second set-up part, in units of 0.5 seconds. An "r" after it lets the front end drive the
 * real graphics registers, which works on the console. */
static u32 last_stage = 9;
static void read_last_stage(void)
{
    s32 cut;
    char text[9] = "";
    u64 length = 0;
    if (!sysLv2FsOpen("/dev_hdd0/game/TESTHIM01/USRDIR/port.cut", SYS_O_RDONLY, &cut, 0, NULL, 0)) {
        sysLv2FsRead(cut, text, sizeof text - 1, &length);
        sysLv2FsClose(cut);
        for (char *c = text; (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'); c++)
            cut_at = cut_at << 4 | (u32)(*c <= '9' ? *c - '0' : *c - 'a' + 10);
    }
    s32 file;
    char digit[3] = {0, 0, 0};
    u64 got = 0;
    s32 r = sysLv2FsOpen("/dev_hdd0/game/TESTHIM01/USRDIR/port.stage", SYS_O_RDONLY, &file, 0, NULL, 0);
    LOG("stage file: %x\n", (unsigned)r);
    if (r)
        return;
    sysLv2FsRead(file, digit, 3, &got);
    sysLv2FsClose(file);
    if (got >= 1 && digit[0] >= '0' && digit[0] <= '9')
        last_stage = digit[0] - '0';
    if (got >= 2 && digit[1] >= '0' && digit[1] <= '9')
        pause_wanted = (digit[1] - '0') * 500000;
    real_control = got == 3 && digit[2] == 'r';
}

static void stage(u32 number)
{
    log_pause = number == 3 ? pause_wanted : 0;
    LOG("stage %u of %u passed\n", (unsigned)number, (unsigned)last_stage);
    if (number >= last_stage)
        leave_early("last stage");
}

/* The PS2 image to start: one line in this file, without /dev_hdd0. */
/* What the launcher has written: the path of an image, or "drive". */
static void read_disc_path(void)
{
    s32 file;
    u64 got = 0;
    static char path[256];
    if (sysLv2FsOpen("/dev_hdd0/game/TESTHIM01/USRDIR/port.disc", SYS_O_RDONLY, &file, 0, NULL, 0))
        return;
    sysLv2FsRead(file, path, sizeof path - 1, &got);
    sysLv2FsClose(file);
    path[strcspn(path, "\r\n")] = 0;
    if (path[0] == '/') {
        strcpy(disc_image, path);
        from_drive = 0;
    }
}

int main(void)
{
    u64 toc, tls;
    /* Not truncated: a crash loses a file whose size has just changed. local/console_port.sh uploads a blank one. */
    if (sysLv2FsOpen("/dev_hdd0/tmp/port.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0))
        return 1;
    static char blank[0x4000];
    u64 size = 0, done;
    memset(blank, '\n', sizeof blank);      /* what an earlier run has left, without a change of the size */
    sysLv2FsLSeek64(out, 0, 2, &size);
    sysLv2FsLSeek64(out, 0, 0, &done);
    for (u64 i = 0; i < size; i += sizeof blank)
        sysLv2FsWrite(out, blank, size - i < sizeof blank ? size - i : sizeof blank, &done);
    sysLv2FsLSeek64(out, 0, 0, &done);
    LOG("port starts at %llx\n", (unsigned long long)__builtin_ppc_get_timebase());
#ifdef CONSOLE
    {                                       /* for test scripts: a small file that changes with each start */
        static char id[20];
        s32 file;
        u64 done;
        snprintf(id, sizeof id, "%016llx\n", (unsigned long long)__builtin_ppc_get_timebase());
        if (!sysLv2FsOpen("/dev_hdd0/tmp/port.run", SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0)) {
            sysLv2FsWrite(file, id, 17, &done);
            sysLv2FsClose(file);
        }
    }
#endif
    read_last_stage();
    patch_load();
    read_disc_path();
    stage(0);
    __asm__ volatile("mr %0,2" : "=r"(toc));
    __asm__ volatile("mr %0,13" : "=r"(tls));
#ifdef CONSOLE
    sys_ppu_thread_t end;
    sysThreadCreate(&end, end_of_trial, NULL, 10, 0x4000, 0, (char *)"end of trial");
#endif
    port_state[0] = toc;
    port_state[1] = port_state[2] = tls;
    map_memory();
    stage(1);
    for (u32 i = 0; i < sizeof region / sizeof *region; i++)
        U64(region[i].object + 8) = region[i].at;
    constructors();
    LOG("constructors done\n");
    stage(2);
    set_up();
    stage(3);
    set_up_2();
    stage(4);
    set_up_done = 1;
    log_to_memory();
    if (from_drive && !drive_start(disc_image, 256))
        end_run(MENU, "no PS2 disc that can be read");
    LOG("the game: %s\n", disc_image);
    cards_setup(disc_image);
    run_emulator();
    leave("end of what exists");
}
