/* The TV. The emulator programs the display chip itself and shows a picture by giving the graphics driver its address in
 * video memory (0x115f00). GameOS has the same driver command, but only takes addresses it has been told about. */
#include <string.h>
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

/* The PS2's side of the picture, test help: the flags of the emulator's top page (see tools/rebase.py), what the front end
 * was told (on, busy), the PS2's video registers and the time of the next event. */
static void tell(u32 flips, u32 blanks)
{
    u32 fe = (u32)U64(0xB5B850) + 0x1A000, gs = 0xB5B108;
    LOG("    [TV: %u flips, %u blanks, picture %x | flags %08x %08x, at %x on %x busy %x, size %x %x | %llx %llx %llx %llx | %llx %llx %llx | %llx %llx %llx, state %x]\n",
        (unsigned)flips, (unsigned)blanks, (unsigned)U32(HEAD(1) + 12), (unsigned)U32(0x757008), (unsigned)U32(0x75700C),
        (unsigned)fe, (unsigned)U32(fe + 0x150), (unsigned)U32(fe + 0x100), (unsigned)U32(SCREEN + 0x10), (unsigned)U32(SCREEN + 0x14),
        (unsigned long long)U64(gs), (unsigned long long)U64(gs + 0x28), (unsigned long long)U64(gs + 0x40),
        (unsigned long long)U64(gs + 0x78), (unsigned long long)U64(gs + 0x160), (unsigned long long)U64(gs + 0x168),
        (unsigned long long)U64(gs + 0x178), (unsigned long long)U64(0x305F2A8 + 0x10060),
        (unsigned long long)U64(0x305F2A8 + 0x10070), (unsigned long long)U64(0x305F2A8 + 0x100B0),
        (unsigned)U32(0x305F2A8 + 0x10058));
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

void display_start(void)
{
    sys_ppu_thread_t id;
    sysThreadCreate(&id, display_thread, NULL, 140, 0x8000, 0, (char *)"display");
}
