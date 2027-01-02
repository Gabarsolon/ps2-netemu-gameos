/* Can a GameOS program read the sectors of a PS2 disc in the drive, and how fast? Reads only. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ppu-types.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/process.h>

SYS_PROCESS_PARAM(1001, 0x10000);

#define DRIVE 0x0101000000000006ULL
enum { SECTOR = 2048, MOST = 512 };
static u8 buffer[MOST * SECTOR] __attribute__((aligned(0x10000)));
static s32 out;
static u32 drive, flags;

static void LOG(const char *format, ...)
{
    char line[256];
    u64 done;
    va_list list;
    va_start(list, format);
    int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    sysLv2FsWrite(out, line, n, &done);
    sysLv2FsFsync(out);
}

static u64 now(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }
static u32 us(u64 since) { return (u32)((now() - since) * 10 / 798); }

static s32 read_sectors(u32 sector, u32 count, u32 *got)
{
    *got = 0;
    memset(buffer, 0, 128);
    lv2syscall7(602, drive, 0, sector, count, (u64)(uintptr_t)buffer, (u64)(uintptr_t)got, flags);
    return (s32)p1;
}

/* A command straight to the drive. Only commands that read. */
static s32 drive_command(const char *what, const u8 *bytes, u32 length, u32 blocks, u32 size)
{
    struct { u8 packet[32]; u32 length, blocks, size, protocol, in, unknown; } c;
    memset(&c, 0, sizeof c);
    memcpy(c.packet, bytes, length);
    c.length = length;
    c.blocks = blocks;
    c.size = size;
    c.protocol = blocks ? 3 : 0;                            /* DMA or no data */
    c.in = 1;
    memset(buffer, 0, 0x1000);
    u64 start = now();
    lv2syscall6(604, drive, 1, (u64)(uintptr_t)&c, sizeof c, (u64)(uintptr_t)buffer, blocks * size);
    s32 e = (s32)p1;
    u32 *w = (u32 *)buffer;
    LOG("  %s: %x, %u us: %08x %08x %08x %08x %08x\n", what, (unsigned)e, (unsigned)us(start), (unsigned)w[0], (unsigned)w[1], (unsigned)w[2],
        (unsigned)w[3], (unsigned)w[4]);
    return e;
}

static void one(const char *what, u32 sector, u32 count)
{
    u32 got;
    u64 start = now();
    s32 r = read_sectors(sector, count, &got);
    LOG("  %s: sector %u, %u: %x, got %u, %u us\n", what, (unsigned)sector, (unsigned)count, (unsigned)r, (unsigned)got, (unsigned)us(start));
}

/* Reads 8 MiB in a row in pieces of one size. */
static void row(u32 sector, u32 count)
{
    u32 got, longest = 0, pieces = 0;
    u32 total = count < 16 ? 1024 : 4096;
    u64 start = now();
    for (u32 n = 0; n < total; n += count, pieces++) {
        u64 begin = now();
        s32 r = read_sectors(sector + n, count, &got);
        u32 took = us(begin);
        if (r || got != count) {
            LOG("  pieces of %u: %x at %u, got %u\n", (unsigned)count, (unsigned)r, (unsigned)(sector + n), (unsigned)got);
            return;
        }
        if (took > longest && n)
            longest = took;
    }
    u32 all = us(start);
    LOG("  pieces of %u: %u KiB/s, longest %u us, mean %u us\n", (unsigned)count, (unsigned)((u64)total * 2 * 1000000 / all), (unsigned)longest,
        (unsigned)(all / pieces));
}

int main(void)
{
    static u8 info[64] __attribute__((aligned(16)));
    static const char *paths[] = {"/dev_bdvd", "/dev_ps2disc", "/dev_bdvd/SYSTEM.CNF", "/dev_ps2disc/SYSTEM.CNF"};
    u32 got, last;
    sysFSStat stat;
    sysLv2FsOpen("/dev_hdd0/tmp/disc.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0);
    for (u32 i = 0; i < 4; i++)
        LOG("%s: %x\n", paths[i], (unsigned)sysLv2FsStat(paths[i], &stat));
    u64 start = now();
    { lv2syscall4(600, DRIVE, 0, (u64)(uintptr_t)&drive, 0); LOG("open: %x, %u us\n", (unsigned)p1, (unsigned)us(start)); }
    { lv2syscall2(609, DRIVE, (u64)(uintptr_t)info); LOG("info: %x\n", (unsigned)p1); }
    for (u32 i = 0; i < 64; i += 16)
        LOG("  %08x %08x %08x %08x\n", (unsigned)*(u32 *)(info + i), (unsigned)*(u32 *)(info + i + 4), (unsigned)*(u32 *)(info + i + 8), (unsigned)*(u32 *)(info + i + 12));
    static u32 types[3];
    { lv2syscall4(8, 0x7020, (u64)(uintptr_t)&types[0], (u64)(uintptr_t)&types[1], (u64)(uintptr_t)&types[2]);
      LOG("Cobra: %x, disc in the drive %x, in use %x, emulated %x\n", (unsigned)p1, (unsigned)types[0], (unsigned)types[1], (unsigned)types[2]); }
    static struct { s32 size, emulation; char file[0x800]; } state;
    for (s32 length = 0x80; length <= 0x800; length += 4) { /* the length of the name depends on the version */
        memset(&state, 0, sizeof state);
        state.size = length + 8;
        state.emulation = -1;
        lv2syscall2(8, 0x7023, (u64)(uintptr_t)&state);
        if (!(s32)p1) {
            LOG("Cobra's image: kind %d, \"%.150s\", length %x\n", (int)state.emulation, state.file, (unsigned)length);
            break;
        }
    }
    drive_command("ready", (const u8[12]){0}, 12, 0, 0);
    drive_command("event", (const u8[12]){0x4A, 1, 0, 0, 0x10, 0, 0, 0, 8}, 12, 1, 8);
    drive_command("profile", (const u8[12]){0x46, 2, 0, 0, 0, 0, 0, 0, 16}, 12, 1, 16);
    drive_command("capacity", (const u8[12]){0x25}, 12, 1, 8);
    drive_command("read 10", (const u8[12]){0x28, 0, 0, 0, 0, 16, 0, 0, 1}, 12, 1, 2048);
    drive_command("read 12", (const u8[12]){0xA8, 0, 0, 0, 0, 16, 0, 0, 0, 1}, 12, 1, 2048);
    /* The last argument: which one does the drive accept? */
    for (flags = 0; flags < 8; flags++) {
        LOG(" flags %u:", (unsigned)flags);
        one("storage call", 16, 16);
        if (!memcmp(buffer + 1, "CD001", 5))
            break;
    }
    /* Starting a program takes the drive's access profile away. 0x29 is the one the XMB reads discs with (Cobra's source). */
    flags = 0;
    start = now();
    { lv2syscall2(864, 0x5004, 0x29); LOG("profile 29: %x, %u us\n", (unsigned)p1, (unsigned)us(start)); }
    /* Now the XMB makes the same call for it (webMAN's system call page, from the PC). */
    LOG("waiting\n");
    for (u32 i = 0; i < 24; i++) {
        one("waiting for the XMB", 16, 16);
        if (!memcmp(buffer + 1, "CD001", 5))
            break;
        lv2syscall1(141, 500000);
    }
    one("first", 16, 1);
    last = (u32)buffer[84] << 24 | (u32)buffer[85] << 16 | (u32)buffer[86] << 8 | buffer[87];
    LOG("volume \"%.5s\" \"%.32s\", %u sectors\n", buffer + 1, buffer + 40, (unsigned)last);
    if (!memcmp(buffer + 1, "CD001", 5)) {
        one("boot sectors", 0, 16);
        one("last", last - 1, 1);
        one("behind the last", last, 1);
        one("start", 1000, 16);
        static const u32 sizes[] = {1, 4, 16, 32, 64, 128, 256, 512};
        for (u32 i = 0; i < 8; i++)
            row(20000 + 6000 * i, sizes[i]);
        row(last - 20000, 64);
        u32 at = 12345, sum = 0, longest = 0;
        for (u32 i = 0; i < 40; i++) {                      /* anywhere on the disc */
            at = at * 1103515245 + 12345;
            start = now();
            read_sectors((at >> 4) % (last - 64), 16, &got);
            u32 took = us(start);
            sum += took;
            longest = took > longest ? took : longest;
        }
        LOG("  far jumps: mean %u us, longest %u us\n", (unsigned)(sum / 40), (unsigned)longest);
        sum = longest = 0;
        for (u32 i = 0; i < 40; i++) {                      /* within 20 MB */
            at = at * 1103515245 + 12345;
            start = now();
            read_sectors(100000 + (at >> 4) % 10000, 16, &got);
            u32 took = us(start);
            sum += took;
            longest = took > longest ? took : longest;
        }
        LOG("  near jumps: mean %u us, longest %u us\n", (unsigned)(sum / 40), (unsigned)longest);
        one("again", 100000, 16);
        one("again", 100000, 16);
    }
    { lv2syscall1(601, drive); LOG("close: %x\ntest done\n", (unsigned)p1); }
    sysLv2FsClose(out);
    return 0;
}
