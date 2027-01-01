/* A PS2 disc in the console's disc drive, as the file DRIVE_FOLDER "<serial>.iso" for the emulator.
 *
 * GameOS lets a program read the drive's sectors, but starting a program from the XMB takes away the access profile that the
 * XMB reads discs with, and the hypervisor refuses a program that wants to set it itself (80010505). The XMB may, so webMAN,
 * which runs inside the XMB, makes the call for the port.
 *
 * The emulator reads one sector at a time. A thread reads ahead into a cache, and the other tasks go on while one waits. */
#include <stdio.h>
#include <string.h>
#include <sys/mutex.h>
#include <sys/sem.h>
#include <sys/thread.h>
#include "emu.h"

#define DRIVE 0x0101000000000006ULL
enum { SECTOR = 2048, PART = 16, PART_SIZE = PART * SECTOR, AHEAD = 12, MOST_PARTS = 64, NONE = -1 };
/* GameOS needs memory of its own for a read. Without it every read of more than a few sectors ends with 80010001. */
enum { RESERVE = 0x60000 };
enum { PS2_DVD = 0xFF61, PS2_CD = 0xFF60 };

static u32 handle, sectors, parts;
static u8 *cache;
static struct { s32 number; u32 used; } part[MOST_PARTS];  /* number: which 16 sectors of the disc */
static u32 clock_hand;
static volatile s32 wanted = NONE, failed = NONE, last = NONE;
static volatile int running;
static sys_mutex_t lock;
static sys_sem_t work;
static sys_ppu_thread_t reader;
static u32 reads, read_us, longest_us, waits, waited_us;

static u64 ticks(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
static u32 us(u64 since) { return (u32)((ticks() - since) * 10 / 798); }

/* The XMB's profile for discs, 0x29, by way of webMAN's system call page. */
#define DISC_PROFILE "/syscall.ps3?864|0x5004|0x29"

/* Opens one of webMAN's pages. Returns when webMAN has done what the page is for. */
s32 ask_webman(const char *page)
{
    char request[96], answer[512];
    u32 length = (u32)snprintf(request, sizeof request, "GET %s HTTP/1.0\r\n\r\n", page);
    struct { u8 length, family; u16 port; u32 address; u8 zero[8]; } to = {16, 2, 80, 0x7F000001, {0}};
    struct { s64 seconds, us; } limit = {4, 0};
    u64 start = ticks();
    s32 s, r;
    { lv2syscall3(713, 2, 1, 0); s = (s32)p1; }
    if (s < 0) {
        LOG("webMAN: no socket: %x\n", (unsigned)s);
        return s;
    }
    { lv2syscall5(711, s, 0xFFFF, 0x1006, PTR(&limit), sizeof limit); }    /* time limit for answers */
    { lv2syscall3(702, s, PTR(&to), sizeof to); r = (s32)p1; }
    if (r >= 0) {
        { lv2syscall6(710, s, PTR(request), length, 0, 0, 0); r = (s32)p1; }
        for (s32 n = r; n > 0;) {                           /* the call is done when the page ends */
            lv2syscall6(707, s, PTR(answer), sizeof answer, 0, 0, 0);
            n = (s32)p1;
        }
    }
    { lv2syscall1(714, s); }
    LOG("webMAN asked for %s: %x, %u us\n", page, (unsigned)r, (unsigned)us(start));
    return r < 0 ? r : 0;
}

static s32 read_drive(u32 sector, u32 count, void *to)
{
    u32 got = 0;
    u64 start = ticks();
    lv2syscall7(602, handle, 0, sector, count, PTR(to), PTR(&got), 0);
    s32 r = (s32)p1;
    u32 took = us(start);
    reads++;
    read_us += took;
    if (took > longest_us)
        longest_us = took;
    return r ? r : got == count ? 0 : -1;
}

/* Reads with patience: the profile may be missing, or the disc has to spin up. */
static s32 read_surely(u32 sector, u32 count, void *to)
{
    s32 r = 0;
    for (u32 tries = 0; tries < 12 && !shutting_down; tries++) {
        r = read_drive(sector, count, to);
        if (!r)
            return 0;
        LOG("drive: sector %u: %x\n", (unsigned)sector, (unsigned)r);
        if (!(tries % 3))
            ask_webman(DISC_PROFILE);
        else
            sleep_us(300000);
    }
    return r;
}

static s32 find(s32 number)
{
    for (u32 i = 0; i < parts; i++)
        if (part[i].number == number)
            return (s32)i;
    return NONE;
}

/* What the emulator waits for comes first, then the parts behind the last one it has used. */
static s32 next_part(void)
{
    s32 number = wanted, end = (s32)((sectors + PART - 1) / PART);
    if (number != NONE && number != failed && find(number) == NONE)
        return number;
    if (last != NONE)
        for (s32 i = 1; i <= AHEAD && last + i < end; i++)
            if (find(last + i) == NONE && last + i != failed)
                return last + i;
    return NONE;
}

static void reader_thread(void *unused)
{
    (void)unused;
    while (running) {
        sysMutexLock(lock, 0);
        s32 number = next_part();
        u32 i = 0;
        if (number != NONE) {
            for (u32 k = 1; k < parts; k++)
                if (part[k].used < part[i].used)
                    i = k;
            part[i].number = NONE;
            part[i].used = ++clock_hand;
        }
        sysMutexUnlock(lock);
        if (number == NONE) {
            sysSemWait(work, 0);
            continue;
        }
        u32 first = (u32)number * PART, count = sectors - first < PART ? sectors - first : PART;
        s32 r = read_surely(first, count, cache + i * PART_SIZE);
        sysMutexLock(lock, 0);
        if (r)
            failed = number;
        else
            part[i].number = number;
        sysMutexUnlock(lock);
        disc_arrived();
    }
    sysThreadExit(0);
}

/* Copies a piece of one part if it is there. */
static int take(s32 number, u32 from, void *to, u32 size)
{
    sysMutexLock(lock, 0);
    s32 i = find(number);
    int news = last != number;
    if (i != NONE) {
        memcpy(to, cache + (u32)i * PART_SIZE + from, size);
        part[i].used = ++clock_hand;
        last = number;
    } else
        wanted = number;
    sysMutexUnlock(lock);
    if (i == NONE || news)
        sysSemPost(work, 1);
    return i != NONE;
}

s64 drive_read(u64 offset, void *at, s32 size)
{
    u8 *to = at;
    if (size < 0 || offset + (u32)size > (u64)sectors * SECTOR)
        return -5;
    for (u32 left = (u32)size; left;) {
        s32 number = (s32)(offset / PART_SIZE);
        u32 from = (u32)(offset % PART_SIZE), n = PART_SIZE - from < left ? PART_SIZE - from : left;
        u64 start = ticks();
        int waited = 0;
        while (!take(number, from, to, n)) {
            waited = 1;
            if (failed == number) {
                failed = NONE;
                LOG("drive: part %x cannot be read\n", (unsigned)number);
                return -5;
            }
            wait_for_disc();
        }
        if (waited) {
            waits++;
            waited_us += us(start);
        }
        offset += n;
        to += n;
        left -= n;
    }
    return size;
}

u64 drive_size(void) { return (u64)sectors * SECTOR; }

void log_drive_reads(void)
{
    if (sectors)
        LOG("    [drive: %u reads, %u ms, longest %u us; the emulator waited %u times, %u ms; %u KiB cache]\n", (unsigned)reads,
            (unsigned)(read_us / 1000), (unsigned)longest_us, (unsigned)waits, (unsigned)(waited_us / 1000), (unsigned)(parts * PART_SIZE >> 10));
}

static u32 little(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

/* The serial number from SYSTEM.CNF: "BOOT2 = cdrom0:\SLES_123.45;1". */
static int read_serial(char *serial, u32 size)
{
    static u8 sector[PART_SIZE] __attribute__((aligned(128)));
    s32 r = read_surely(16, 1, sector);
    if (r || memcmp(sector + 1, "CD001", 5)) {
        LOG("drive: no file system: %x\n", (unsigned)r);
        return 0;
    }
    LOG("drive: disc \"%.32s\", %u sectors\n", (char *)sector + 40, (unsigned)sectors);
    u32 at = little(sector + 158), length = little(sector + 166);
    if (read_surely(at, length > PART_SIZE ? PART : (length + SECTOR - 1) / SECTOR, sector))
        return 0;
    for (u32 i = 0; i + 33 < length && i + 33 < PART_SIZE;) {
        u32 entry = sector[i];
        if (!entry) {                                       /* the rest of this sector is empty */
            i = (i / SECTOR + 1) * SECTOR;
            continue;
        }
        if (sector[i + 32] >= 10 && !memcmp(sector + i + 33, "SYSTEM.CNF", 10)) {
            u32 file = little(sector + i + 2);
            if (read_surely(file, 1, sector))
                return 0;
            sector[SECTOR - 1] = 0;
            char *name = strstr((char *)sector, "BOOT2");
            if (!name || !(name = strchr(name, ':')))
                return 0;
            name += strspn(name, ":\\/ ");
            u32 n = strcspn(name, "; \r\n");
            if (!n || n >= size)
                return 0;
            memcpy(serial, name, n);
            serial[n] = 0;
            return 1;
        }
        i += entry;
    }
    return 0;
}

/* With a PS2 DVD in the drive: its path for the emulator. Otherwise 0, and the image file is used. */
int drive_start(char *path, u32 size)
{
    static u8 info[64] __attribute__((aligned(16)));
    struct { u32 total, free; } memory = {0, 0};
    u32 real = 0, used = 0, other = 0, at = 0;
    char serial[32];
    sys_mutex_attr_t mutex = {.attr_protocol = SYS_MUTEX_PROTOCOL_PRIO, .attr_recursive = SYS_MUTEX_ATTR_NOT_RECURSIVE,
                              .attr_pshared = SYS_MUTEX_ATTR_NOT_PSHARED, .attr_adaptive = SYS_MUTEX_ATTR_NOT_ADAPTIVE, .name = "drive"};
    sys_sem_attr_t sem = {.attr_protocol = 2, .attr_pshared = 0x200, .name = "drive"};
    { lv2syscall4(8, 0x7020, PTR(&real), PTR(&used), PTR(&other)); }       /* Cobra: disc in the drive, what it counts as */
    LOG("drive: disc type %x, used as %x\n", (unsigned)real, (unsigned)used);
    if (used == PS2_CD)
        LOG("drive: PS2 CDs are not supported yet\n");
    if (used != PS2_DVD)
        return 0;
    { lv2syscall4(600, DRIVE, 0, PTR(&handle), 0); if ((s32)p1) return 0; }
    { lv2syscall2(609, DRIVE, PTR(info)); if ((s32)p1) return 0; }
    sectors = U32(PTR(info) + 0x2C);
    ask_webman(DISC_PROFILE);
    if (U32(PTR(info) + 0x30) != SECTOR || !sectors || !read_serial(serial, sizeof serial)) {
        sectors = 0;
        lv2syscall1(601, handle);
        return 0;
    }
    for (parts = MOST_PARTS; parts >= 16 && !at; parts /= 2) {
        { lv2syscall3(348, parts * PART_SIZE, 0x200, PTR(&at)); if ((s32)p1) at = 0; }
        { lv2syscall1(352, PTR(&memory)); }
        if (at && memory.free >= RESERVE)
            break;
        if (at && parts > 16) { lv2syscall1(349, at); }
        if (parts > 16)
            at = 0;
    }
    if (!at || sysMutexCreate(&lock, &mutex) || sysSemCreate(&work, &sem, 0, 0x7FFFFFFF)) {
        LOG("drive: no memory\n");
        sectors = 0;
        return 0;
    }
    LOG("drive: %u KiB cache, %u KiB of memory left\n", (unsigned)(parts * PART_SIZE >> 10), (unsigned)(memory.free >> 10));
    cache = (u8 *)(uintptr_t)at;
    for (u32 i = 0; i < parts; i++)
        part[i].number = NONE;
    running = 1;
    sysThreadCreate(&reader, reader_thread, NULL, 200, 0x4000, THREAD_JOINABLE, (char *)"disc drive");
    snprintf(path, size, DRIVE_FOLDER "%s.iso", serial);
    return 1;
}

void drive_stop(void)
{
    u64 unused;
    if (!sectors)
        return;
    log_drive_reads();
    running = 0;
    sysSemPost(work, 1);
    sysThreadJoin(reader, &unused);
    lv2syscall1(601, handle);
    LOG("drive: closed\n");
}
