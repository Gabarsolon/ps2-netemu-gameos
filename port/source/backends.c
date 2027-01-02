/* The second graphics back end, role 7. The original swaps it with the video decoder on one SPU: in when no video has been decoded
 * for more than a picture (0x49dc0 calls 0x11a7d8), out as soon as the game touches the decoder (0x11a8c8). The front end then
 * shares the PS2's drawing between both back ends.
 *
 * Here the decoder is an SPU thread and stays. Without video it has next to nothing to do and shares the seventh SPU with the
 * sound program. The SPU it leaves becomes the sixth raw one, number 5, and the back end runs there (kernel.c). With video the
 * decoder gets an SPU of its own again. 0x285b34(n) starts and stops back ends and waits until the front end knows about it. */
#ifdef CONSOLE
#include "emu.h"

#define MESSAGES (*(volatile u32 *)(uintptr_t)(u32)U64(0x751280 - 29136))   /* how many the decoder has got */
#define VIDEO 16                            /* more of them in one picture are a video */
#define QUIET (79800000ull / 2)             /* so long without one before the back end comes in */

volatile u32 most_back_ends = 2;            /* test help: the commands "1" and "2" change it while a game runs */
static volatile u32 running;
static u64 busy_at;                         /* time of the last video, or of a failure */
static u32 changes;

static u64 ticks(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }

int second_back_end_runs(void) { return running; }

static void out(const char *why)
{
    u64 from = ticks();
    emu(0x285B34, 1, 0, 0, 0);
    running = 0;
    s32 r = spare_spu_back();
    if (changes++ < 40)
        LOG("  one graphics back end, %s: %x, %u us\n", why, (unsigned)r, (unsigned)((ticks() - from) * 10 / 798));
}

/* Once for each picture, in place of the emulator's question how many back ends there are (0x49fa4). */
u32 back_ends(void)
{
    static u32 last;
    u32 now = MESSAGES, video = now - last > VIDEO;
    last = now;
    if (video)
        busy_at = ticks();
    if (running && (video || most_back_ends < 2))
        out(video ? "a video" : "as told");
    return (u32)emu(0x285B58, 0, 0, 0, 0);
}

/* In place of 0x11a7d8. */
void second_back_end_in(void)
{
    u64 from = ticks();
    if (running || most_back_ends < 2 || from - busy_at < QUIET)
        return;
    s32 r = spare_spu_out();
    if (r) {
        busy_at = from;                     /* GameOS has the seventh SPU, for example. Again in half a second */
        if (changes++ < 40)
            LOG("  no SPU for the second back end: %x\n", (unsigned)r);
        return;
    }
    running = 1;
    emu(0x285B34, 2, 0, 0, 0);
    if (changes++ < 40)
        LOG("  two graphics back ends, %u us\n", (unsigned)((ticks() - from) * 10 / 798));
}

/* At the end of a run, when nothing draws any more. */
void second_back_end_stop(void)
{
    if (!running)
        return;
    running = 0;
    U32(SPU_LS(SPARE_SPU) + 0x4401C) = 0;
    sleep_us(20000);
    LOG("second back end stopped: %x, SPU back: %x\n", (unsigned)U32(SPU_LS(SPARE_SPU) + 0x44024), (unsigned)spare_spu_back());
}
#endif
