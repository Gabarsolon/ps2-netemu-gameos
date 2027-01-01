/* Files. The emulator has its own driver for the hard disk's file system (0x1eb800..0x1ed960) under a small interface.
 * Here GameOS does the work behind the same interface. Paths start at the root of the hard disk. */
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <lv2/sysfs.h>
#include "emu.h"

enum { FILES = 8 };                                         /* the emulator's own limit */
static struct { int open, directory, drive; s32 fd; u64 footer; } file[FILES];

/* The emulator only accepts disc images with a description in 16 KiB behind the last sector: "LIMG", 1 for a DVD, the
 * number of sectors and their size. A plain image gets one here, without a change to the file. 0: it has its own. */
#define FOOTER 0x4000u
static u64 missing_footer(s32 fd, const char *name, u64 size)
{
    u32 magic = 0;
    u64 done;
    size_t n = strlen(name);
    if (n < 4 || strcasecmp(name + n - 4, ".iso") || size < 0x10000 || size % 2048)
        return 0;
    if (!sysLv2FsLSeek64(fd, size - FOOTER, 0, &done))
        sysLv2FsRead(fd, &magic, 4, &done);
    return magic == 0x4C494D47 ? 0 : size;
}

static void full_path(char *to, const char *path)
{
    strcpy(to, strncmp(path, "/dev_", 5) ? "/dev_hdd0" : "");
    strncat(to, path, 1000);
}

static s64 file_open(const char *path)
{
    char name[1040];
    s32 r, n = 0;
    while (n < FILES && file[n].open)
        n++;
    if (n == FILES)
        return -6;
    file[n].drive = !strncmp(path, DRIVE_FOLDER, strlen(DRIVE_FOLDER));
    if (file[n].drive) {
        LOG("    the disc in the drive, as %s\n", path);
        if (!drive_size() || strcmp(path, disc_image))      /* also asked for: an electronic manual next to the image */
            return -2;
        file[n].open = 1;
        file[n].directory = 0;
        file[n].footer = drive_size();
        return n;
    }
    full_path(name, path);
    sysFSStat stat;
    r = sysLv2FsStat(name, &stat);
    if (!r) {
        file[n].directory = (stat.st_mode & 0170000) == 0040000;
        r = file[n].directory ? sysLv2FsOpenDir(name, &file[n].fd) : sysLv2FsOpen(name, strstr(name, "ISO/") ? SYS_O_RDONLY : SYS_O_RDWR, &file[n].fd, 0, NULL, 0);
        if (r && !file[n].directory)
            r = sysLv2FsOpen(name, SYS_O_RDONLY, &file[n].fd, 0, NULL, 0);
        file[n].footer = r || file[n].directory ? 0 : missing_footer(file[n].fd, name, stat.st_size);
    }
    LOG("    file %s: %x\n", name, (unsigned)r);
    if (r)
        return -2;
    file[n].open = 1;
    return n;
}

/* Test help: how the disc is read. */
static u64 ticks(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
enum { READS = 48 };
static struct { u32 ms, sector, size, took; } disc_read[READS];
static u32 disc_reads, disc_bytes, disc_us;
void log_disc(int all)
{
    LOG("    [disc: %u reads, %u KiB, %u ms, last at sector %x]\n", (unsigned)disc_reads, (unsigned)(disc_bytes >> 10), (unsigned)(disc_us / 1000),
        (unsigned)disc_read[(disc_reads - 1) % READS].sector);
    log_drive_reads();
    log_events();
    for (u32 i = disc_reads > READS ? disc_reads - READS : 0; all && i < disc_reads; i++)
        LOG("  disc read %u at %u ms: sector %x, %x bytes, %u us\n", (unsigned)i, (unsigned)disc_read[i % READS].ms, (unsigned)disc_read[i % READS].sector,
            (unsigned)disc_read[i % READS].size, (unsigned)disc_read[i % READS].took);
}

static s64 file_transfer(u64 n, u64 offset, void *at, s32 size, int write)
{
    u64 done = 0, start = ticks();
    s32 r;
    if (n >= FILES || !file[n].open || file[n].directory)
        return -3;
    if (file[n].footer && write)
        return -5;
    if (file[n].footer && offset >= file[n].footer) {
        u32 footer[4] = {0x4C494D47, 1, (u32)(file[n].footer / 2048), 2048}, from = (u32)(offset - file[n].footer);
        memset(at, 0, size);
        if (from < sizeof footer)
            memcpy(at, (char *)footer + from, sizeof footer - from < (u32)size ? sizeof footer - from : (u32)size);
        return size;
    }
    if (file[n].drive) {
        s64 got = drive_read(offset, at, size);
        r = got < 0 ? (s32)got : 0;
        done = (u64)got;
    } else {
        r = sysLv2FsLSeek64(file[n].fd, offset, 0, &done);
        done = 0;
    }
    if (!r && !file[n].drive)
        r = write ? sysLv2FsWrite(file[n].fd, at, size, &done) : sysLv2FsRead(file[n].fd, at, size, &done);
    if (file[n].footer) {
        u32 i = disc_reads++ % READS, us = (u32)((ticks() - start) * 10 / 798);
        disc_read[i].ms = (u32)(start / 79800);
        disc_read[i].sector = (u32)(offset / 2048);
        disc_read[i].size = size;
        disc_read[i].took = us;
        disc_us += us;
        disc_bytes += size;
    }
    if (r)
        LOG("    file %u, %x bytes at %x%08x: %x\n", (unsigned)n, (unsigned)size, (unsigned)(offset >> 32), (unsigned)offset,
            (unsigned)r);
    return r ? -5 : (s64)done;
}

static s64 file_stat(u64 n, u32 to)
{
    sysFSStat stat = {0};
    if (n >= FILES || !file[n].open || file[n].directory || (!file[n].drive && sysLv2FsFStat(file[n].fd, &stat)))
        return -3;
    if (file[n].drive)
        stat.st_size = drive_size();
    memset((void *)(uintptr_t)to, 0, 0x30);
    U64(to + 0x18) = stat.st_mtime;
    U64(to + 0x28) = stat.st_size + (file[n].footer ? FOOTER : 0);
    return 0;
}

/* One directory entry in the layout of the disk: number, length of the entry, type, length of the name, name. */
static s64 file_next(u64 n, u32 to)
{
    sysFSDirent entry;
    u64 got = 0;
    if (n >= FILES || !file[n].open || !file[n].directory)
        return -9;
    if (sysLv2FsReadDir(file[n].fd, &entry, &got) || !got)
        return 0;
    u32 length = strlen(entry.d_name), total = (8 + length + 4) & ~3u;
    U32(to) = 1;
    U32(to + 4) = total << 16 | (entry.d_type == 1 ? 4u : 8u) << 8 | length;
    strcpy((char *)(uintptr_t)(to + 8), entry.d_name);
    return total;
}

static s64 file_close(u64 n)
{
    if (n >= FILES || !file[n].open)
        return -3;
    if (!file[n].drive)
        file[n].directory ? sysLv2FsCloseDir(file[n].fd) : sysLv2FsClose(file[n].fd);
    file[n].open = 0;
    return 0;
}

/* What 0x12be04 leaves for the hard disk task, without the disk itself. */
static void disk_setup(void)
{
    u32 object = 0x241C850, buffer = memory(0x100000), iop = memory(0x20000);
    memset((void *)(uintptr_t)(object + 8), 0, 0xAB8);
    U32(object + 0x54) = 0xFFFFFFFFu;
    U64(object + 0x38) = (u64)-1;
    U64(object + 0x20) = buffer;
    U64(object + 0x28) = buffer;
    U64(object + 0xBC0) = iop;
    U64(object + 0xBC8) = iop + 0x10000;
}

/* Fonts come from the system flash, through a second driver (0x1e5a00..0x1e8900) with calls like those of stdio. A file is
 * known by a number that is not 0. */
enum { FLASH_FILES = 8 };
static struct { int open; s32 fd; } flash[FLASH_FILES];

static u64 flash_open(const char *path)
{
    for (u32 n = 0; n < FLASH_FILES; n++)
        if (!flash[n].open) {
            s32 r = sysLv2FsOpen(path, SYS_O_RDONLY, &flash[n].fd, 0, NULL, 0);
            LOG("    flash file %s: %x\n", path, (unsigned)r);
            flash[n].open = !r;
            return r ? 0 : n + 1;
        }
    LOG("    flash file %s: too many are open\n", path);
    return 0;
}

static s32 flash_file(u64 n) { return n - 1 < FLASH_FILES && flash[n - 1].open ? flash[n - 1].fd : -1; }

static s64 flash_seek(u64 n, s64 offset, s32 from)
{
    u64 at = 0;
    return sysLv2FsLSeek64(flash_file(n), offset, from, &at) ? -1 : (s64)at;
}

/* The result is the number of bytes asked for, as in the original, or 0. */
static u64 flash_read(void *to, u64 size, u64 n)
{
    u64 done = 0;
    return sysLv2FsRead(flash_file(n), to, size, &done) ? 0 : size;
}

static s64 flash_close(u64 n)
{
    s32 r = sysLv2FsClose(flash_file(n));
    if (n - 1 < FLASH_FILES)
        flash[n - 1].open = 0;
    return r;
}

int file_call(struct frame *f, u32 number)
{
    u64 *r = f->r;
    switch (number) {                                       /* 0x3960..0x3af0: a layer on top that can also read CONFIG files */
    case 0x3960: number = FILE_CALLS; break;
    case 0x39B0: number = FILE_CALLS + 4; break;
    case 0x3A00: case 0x3AA0: number = FILE_CALLS + 2; break;
    case 0x3A50: case 0x3AF0: r[3] = (u64)-2; return 1;     /* encrypted settings of Sony's own images */
    }
    switch (number) {
    case FILE_CALLS + 0: r[3] = file_open((const char *)(uintptr_t)r[4]); return 1;
    case FILE_CALLS + 1: r[3] = file_close((u32)r[3]); return 1;
    case FILE_CALLS + 2: r[3] = file_transfer((u32)r[3], r[4], (void *)(uintptr_t)r[5], (s32)r[6], 0); return 1;
    case FILE_CALLS + 3: r[3] = file_transfer((u32)r[3], r[4], (void *)(uintptr_t)r[5], (s32)r[6], 1); return 1;
    case FILE_CALLS + 4: r[3] = file_stat((u32)r[3], (u32)r[4]); return 1;
    case FILE_CALLS + 5: r[3] = file_next((u32)r[3], (u32)r[4]); return 1;
    case FILE_CALLS + 6: disk_setup(); r[3] = 1; return 1;
    case FILE_CALLS + 7: r[3] = flash_open((const char *)(uintptr_t)r[3]); return 1;
    case FILE_CALLS + 8: r[3] = flash_read((void *)(uintptr_t)r[3], (u64)(u32)r[4] * (u32)r[5], r[6]); return 1;
    case FILE_CALLS + 9: r[3] = flash_seek(r[3], (s64)r[4], (s32)r[5]) < 0 ? (u64)-1 : 0; return 1;
    case FILE_CALLS + 10: r[3] = (u64)flash_seek(r[3], 0, 1); return 1;
    case FILE_CALLS + 11: r[3] = (u64)flash_close(r[3]); return 1;
    }
    return 0;
}
