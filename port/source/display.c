/* The TV. The emulator programs the display chip itself and shows a picture by giving the graphics driver its address in
 * video memory (0x115f00). GameOS has the same driver command, but only takes addresses it has been told about. */
#include <string.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/thread.h>
#include <sysutil/sysutil.h>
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

/* Bits of what the TV can show, as the emulator keeps them. With the two small modes of one kind alone (0x11) it would take 576
 * lines for everything, with 0x55 each game gets its own. */
enum { CAN_480 = 5, CAN_576 = 0x50, CAN_720P_50 = 0x200, CAN_720P_60 = 0x1000 };
static u32 tv_can = CAN_720P_50 | CAN_720P_60;

/* When the XMB has 480 or 576 lines, as on a CRT TV, the games have them too. Everything else gets 720p. */
static void choose_modes(void)
{
    videoState state;
    s32 r = videoGetState(0, 0, &state);
    u32 now = state.displayMode.resolution;
    if (!r && (now == VIDEO_RESOLUTION_480 || now == VIDEO_RESOLUTION_576)) {
        tv_can = now == VIDEO_RESOLUTION_480 ? CAN_480 : CAN_576;
        if (videoGetResolutionAvailability(0, VIDEO_RESOLUTION_480, VIDEO_ASPECT_AUTO, 0) == 1)
            tv_can |= CAN_480;
        if (videoGetResolutionAvailability(0, VIDEO_RESOLUTION_576, VIDEO_ASPECT_AUTO, 0) == 1)
            tv_can |= CAN_576;
    }
    LOG("  TV: the XMB has resolution %x, games get %x\n", (unsigned)now, (unsigned)tv_can);
}

static s32 configure(u32 width, u32 height)
{
    static u32 now, now_width;
    videoState state;
    videoConfiguration config;
    u32 best = height == 480 ? VIDEO_RESOLUTION_480 : height == 576 ? VIDEO_RESOLUTION_576 : VIDEO_RESOLUTION_720;
    s32 r = 0;
    if (best == now && width == now_width)
        return 0;
    now_width = width;
    if (best == now)                                        /* setting it again would blank the TV for a second */
        goto pictures;
    now = best;
    r = videoGetState(0, 0, &state);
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
pictures:;
    /* A TV mode with 480 or 576 lines is 720 wide. A picture of 640 starts 32 to the left, in the black end of the line before. */
    u32 left = width == 640 ? 32 * 4 : 0;
    for (u32 i = 0; i < PICTURES_HELD; i++)
        graphics_attribute(0x104, i, (u64)(left ? 720 : width) << 32 | height, (u64)PITCH << 32 | (FIRST + i * NEXT - left), 0);
    return r;
}

/* A program's pictures stay black until it has once gone through cellGcmSetFlip's handshake: queue a picture, clear the
 * driver's label 0x30, and wait in the graphics queue until the system (most likely the XMB) has set it again. After that the
 * short form below is enough. All of this is measured with test7_flip. The emulator has its own queue and labels, so this runs
 * before it starts, in a queue of its own: 1 MiB at "room", which the chip sees at 0 meanwhile. */
void display_prepare(u32 room)
{
    volatile u32 *queue = (volatile u32 *)(uintptr_t)room, *control = (volatile u32 *)(uintptr_t)(graphics_control() + 0x40);
    u32 at = 0x1000 / 4, mark = (context_number() ^ 0x55555555u) << 8;
    choose_modes();
    configure(tv_can & CAN_720P_60 ? 1280 : 720, tv_can & CAN_720P_60 ? 720 : tv_can & CAN_576 ? 576 : 480);
    for (u32 i = 0; i < PICTURES_HELD * NEXT; i += 4)
        U32(0xC0000000 + FIRST + i) = 0;
    if (graphics_map_once(0, room, 0x100000) || graphics_attribute(1, 0x1000, 0x1000, 0, 0))
        return;
    for (u32 n = 0; n < 12; n++) {
        const u32 words[] = {0x40000, 0x31337000, 0x4E000, 0xCAFEBABE, 0x4E944, n & 1,
                             0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1, 0x40060, 0x66616661,
                             0x4E924, 0x80000000u | mark | (n & 1)};
        for (u32 i = 0; i < sizeof words / 4; i++)
            queue[at++] = words[i];
        __asm__ volatile("sync");
        control[0] = at * 4;
        cellSysutilCheckCallback();
        for (u32 ms = 0; ms < 100 && control[1] != at * 4; ms++)
            sleep_us(1000);
        sleep_us(34000);
    }
    LOG("  TV handshake: put %x, get %x, output %x\n", (unsigned)control[0], (unsigned)control[1], (unsigned)U32(HEAD(1) + 8));
    graphics_unmap_once(0, 0x100000);
    memset((void *)(uintptr_t)room, 0, 0x100000);
}

/* The graphics commands that show a picture. The emulator's own version (0x115f00) gives the driver an address for both
 * outputs. GameOS accepts that, but the TV stays black (measured): like Sony's library, a program has to queue one of its
 * registered pictures and then ask for it by number, context included, on output 1. Returns the end of the commands. */
u32 display_flip(u32 to, u32 offset)
{
    u32 picture = (offset - FIRST) / NEXT;
    const u32 commands[] = {0x4E000, 0xCAFEBABE, 0x4E944, picture,
                            0x4E924, 0x80000000u | (context_number() ^ 0x55555555u) << 8 | picture};
    for (u32 i = 0; i < sizeof commands / 4; i++)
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
    /* the PS2's picture at 0, the finished one that the sound and picture program makes, the TV's first one, and the request */
    log_disc(0);
    LOG("    [output: %08x, label %x]\n", (unsigned)U32(HEAD(1) + 8), (unsigned)U32(0xA0000030));
    LOG("    [pixels: PS2 %x %x, finished %x %x %x, TV %x %x, request %x mode %x size %x %x]\n", (unsigned)U32(0xB4000000), (unsigned)U32(0xB4080000),
        (unsigned)U32(0xB5000000 + 100 * 0x1400 + 800), (unsigned)U32(0xB5000000 + 288 * 0x1400 + 800), (unsigned)U32(0xB5000000 + 289 * 0x1400 + 800),
        (unsigned)U32(0xC0000000 + FIRST + 100 * PITCH + 2560), (unsigned)U32(0xC0000000 + FIRST + 360 * PITCH + 2560),
        (unsigned)U32(SPU_SHADOW + 0x1A100), (unsigned)U32(SPU_SHADOW + 0x1A1C0), (unsigned)U32(SPU_SHADOW + 0x1A120), (unsigned)U32(SPU_SHADOW + 0x1A124));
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
        if (!(loops % 2))
            handle_lost_interrupts();
        if (!(loops % 50)) {
            patch_game();
            static u32 told;
            if (U64(0x74F010) != U64(0x74F7B8) && !told++)   /* test help: something cleared it once */
                LOG("stack for VU0 programs is now %llx\n", (unsigned long long)U64(0x74F010));
        }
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
        static u64 part[0x800];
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

void display_start(void)
{
    sys_ppu_thread_t id;
    LOG("  TV can do %x\n", (unsigned)TV_CAN);
    TV_CAN = tv_can;
    sysThreadCreate(&id, display_thread, NULL, 140, 0x8000, 0, (char *)"display");
}
