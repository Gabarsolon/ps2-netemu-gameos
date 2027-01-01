/* The TV. The emulator programs the display chip itself and shows a picture by giving the graphics driver its address in
 * video memory (0x115f00). GameOS has the same driver command, but only takes addresses it has been told about. */
#include <string.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/thread.h>
#include <sysutil/video.h>
#include "emu.h"

/* The emulator's record of its video mode, filled at 0x117554: width, height. */
#define SCREEN 0xB28B00u
/* Its four pictures, see 0x285954. They have room for 1280x720. */
enum { PICTURES_HELD = 4, FIRST = 0x100000, NEXT = 0x384000, PITCH = 1280 * 4 };
/* What GameOS keeps in the driver's page for each of the two outputs. */
#define HEAD(n) (graphics_driver_page() + 0x10B8 + (n) * 0x40)
#define LAST_FLIP(n) U64(HEAD(n))
#define BLANKS(n) U32(HEAD(n) + 0x34)

static volatile u32 wanted;

/* A task's stack is too small for the system's library, so the thread below does the work. */
void display_mode_changed(void)
{
    wanted++;
}

static s32 configure(u32 width, u32 height)
{
    videoState state;
    videoConfiguration config;
    u32 best = height == 480 ? VIDEO_RESOLUTION_480 : height == 576 ? VIDEO_RESOLUTION_576 : VIDEO_RESOLUTION_720;
    s32 r = videoGetState(0, 0, &state);
    LOG("  TV: state %x, %u, resolution %x aspect %x rates %x\n", (unsigned)r, state.state, state.displayMode.resolution,
        state.displayMode.aspect, state.displayMode.refreshRates);
    memset(&config, 0, sizeof config);
    config.resolution = best;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.aspect = VIDEO_ASPECT_AUTO;
    config.pitch = PITCH;
    r = videoConfigure(0, &config, NULL, 0);
    LOG("  TV: %ux%u, resolution %x: %x\n", (unsigned)width, (unsigned)height, (unsigned)best, (unsigned)r);
    for (u32 head = 0; head < 2; head++)
        graphics_attribute(0x101, head, 2, 0, 0);           /* show pictures at the blank */
    for (u32 i = 0; i < PICTURES_HELD; i++)
        graphics_attribute(0x104, i, (u64)width << 32 | height, (u64)PITCH << 32 | (FIRST + i * NEXT), 0);
    return r;
}

/* The graphics commands that show a picture. The emulator's own version (0x115f00) gives the driver an address for both
 * outputs. GameOS accepts that, but the TV stays black (measured): like Sony's library, a program has to queue one of its
 * registered pictures and then ask for it by number, context included, on output 1. Returns the end of the commands. */
u32 display_flip(u32 to, u32 offset)
{
    u32 picture = (offset - FIRST) / NEXT;
    const u32 commands[6] = {0x4E000, 0xCAFEBABE, 0x4E944, picture,
                             0x4E924, 0x80000000u | (context_number() ^ 0x55555555u) << 8 | picture};
    for (u32 i = 0; i < 6; i++)
        U32(to + i * 4) = commands[i];
    return to + sizeof commands;
}

/* The PS2's side of the picture, test help: the flags of the emulator's top page (see tools/rebase.py), what the front end
 * was told (on, busy), the PS2's video registers and the time of the next event. */
static void tell(u32 flips, u32 blanks)
{
    u32 fe = (u32)U64(0xB5B850) + 0x1A000, gs = 0xB5B108;
    LOG("    [TV: %u flips, %u blanks, picture %x | flags %08x %08x, at %x on %x busy %x, size %x %x | %llx %llx %llx %llx | %llx %llx %llx | %llx %llx %llx, state %x, IOP %u]\n",
        (unsigned)flips, (unsigned)blanks, (unsigned)U32(HEAD(1) + 12), (unsigned)U32(0x757008), (unsigned)U32(0x75700C),
        (unsigned)fe, (unsigned)U32(fe + 0x150), (unsigned)U32(fe + 0x100), (unsigned)U32(SCREEN + 0x10), (unsigned)U32(SCREEN + 0x14),
        (unsigned long long)U64(gs), (unsigned long long)U64(gs + 0x28), (unsigned long long)U64(gs + 0x40),
        (unsigned long long)U64(gs + 0x78), (unsigned long long)U64(gs + 0x160), (unsigned long long)U64(gs + 0x168),
        (unsigned long long)U64(gs + 0x178), (unsigned long long)U64(0x305F2A8 + 0x10060),
        (unsigned long long)U64(0x305F2A8 + 0x10070), (unsigned long long)U64(0x305F2A8 + 0x100B0),
        (unsigned)U32(0x305F2A8 + 0x10058), (unsigned)requests);
}

static void display_thread(void *unused)
{
    u64 flip[2] = {0, 0}, blank[2] = {0, 0};
    u32 done = 0, flips = 0, loops = 0;
    (void)unused;
    while (!shutting_down) {
        if (wanted != done && U32(SCREEN + 0x10)) {
            done = wanted;
            configure(U32(SCREEN + 0x10), U32(SCREEN + 0x14));
        }
        int flipped = 0, blanked = 0;
        for (u32 n = 0; n < 2; n++) {
            u64 f = LAST_FLIP(n), b = BLANKS(n);
            flipped |= f != flip[n];
            blanked |= b != blank[n];
            flip[n] = f;
            blank[n] = b;
        }
        if (flipped) {
            flips++;
            flip_done();
        }
        (void)blanked;                                      /* the emulator has its own clock for now: picture_thread */
        if (!(loops++ % 2000))
            tell(flips, (u32)blank[1]);
        sleep_us(1000);
    }
    sysThreadExit(0);
}

/* Test help: saves what is on the TV, from video memory. The driver's page has the real address, 0x500000 above ours. */
void display_save(void)
{
    static u32 row[1280];
    u32 width = U32(SCREEN + 0x10), height = U32(SCREEN + 0x14), at = U32(HEAD(1) + 12) - 0x500000;
    s32 file;
    u64 done;
    if (at < FIRST || at > FIRST + 3 * NEXT || width > 1280 || height > 720)
        return;
    if (sysLv2FsOpen("/dev_hdd0/tmp/port_picture.bin", SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &file, 0666, NULL, 0))
        return;
    for (u32 y = 0; y < height; y++) {
        for (u32 x = 0; x < width; x++)
            row[x] = U32(0xC0000000u + at + y * PITCH + x * 4);
        sysLv2FsWrite(file, row, width * 4, &done);
    }
    sysLv2FsClose(file);
    LOG("picture at %x saved, %ux%u\n", (unsigned)at, (unsigned)width, (unsigned)height);
    static const struct { const char *name; u32 from, size; } big[] = {
        {"/dev_hdd0/tmp/port_gs.bin", 0xB4000000u, 0x1700000}, {"/dev_hdd0/tmp/port_video.bin", 0xC0000000u, 0x1000000}};
    for (u32 i = 0; i < 2; i++) {
        if (sysLv2FsOpen(big[i].name, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_TRUNC, &file, 0666, NULL, 0))
            continue;
        static u64 part[0x8000];
        for (u32 a = 0; a < big[i].size; a += sizeof part) {
            for (u32 k = 0; k < sizeof part / 8; k++)
                part[k] = U64(big[i].from + a + k * 8);
            sysLv2FsWrite(file, part, sizeof part, &done);
        }
        sysLv2FsClose(file);
    }
}

/* What the TV can show, as the emulator's settings have it (read at 0x11b258, used at 0x262664 to choose the mode). */
#define TV_CAN (*(volatile u32 *)(uintptr_t)((u32)U64(0x74DBD0) + 0x1C))
enum { CAN_720P_50 = 0x200, CAN_720P_60 = 0x1000 };

void display_start(void)
{
    sys_ppu_thread_t id;
    LOG("  TV can do %x\n", (unsigned)TV_CAN);
    TV_CAN = CAN_720P_50 | CAN_720P_60;
    sysThreadCreate(&id, display_thread, NULL, 140, 0x8000, 0, (char *)"display");
}
