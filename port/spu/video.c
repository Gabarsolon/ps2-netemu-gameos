/* In the video decoder (spu_ipu), see tools/spuglue.py. Addresses below 0x40000 are in its local store.
 *
 * The main CPU writes a command at 0x10 or a control value at 0x40 (a double word whose second half is 0), or values at 0xb0
 * to 0x130 followed by a signal. The decoder answers in the other places and counts what it has done at 0x70.
 * Two places go both ways: where the decoder's output goes (0xd0) and how much is left to send (0xe0). The main CPU writes them
 * without a signal (its 0x29898 and 0x298f8), while the decoder has nothing to do, and then starts the output with signal 0x90. */
#define SHADOW 0x7F100000u
#include "common.h"

#define HERE(a) ((volatile unsigned *)(a))
#define QUAD(a) (*(volatile vector unsigned *)(unsigned)(a))
enum { COMMAND = 0x10, CONTROL = 0x40, DONE = 0x70, TICKS = 80, SLICE = 3000 * TICKS, IDLE = 200 * TICKS,
       OUT_ADDRESS = 0xD0, OUT_SIZE = 0xE0, OUT_START = 0x90 };

extern volatile unsigned result[4];
static const unsigned short answers[] = {0, 0x20, 0x30, 0x50, 0x60, 0x80, 0x90, 0xA0, 0xD0, 0xE0, 0xF0, 0x140, 0x150, 0x160, 0x170,
                                         0x320, 0x330, 0x370, DONE};
static const unsigned short values[] = {0xB0, 0xC0, 0x100, 0x110, 0x120, 0x130, 0x300, 0x310, 0x350, 0x360};
enum { ANSWERS = sizeof answers / sizeof *answers, VALUES = sizeof values / sizeof *values };
static volatile vector unsigned told[ANSWERS], none, busy;
static volatile unsigned start[32] __attribute__((aligned(128))), block[0x300 / 4] __attribute__((aligned(128)));
static unsigned pending, running, since, worked;
volatile unsigned counts[8] __attribute__((aligned(16)));      /* commands, controls, signals, yields, polls: for the log */

static int different(vector unsigned a, vector unsigned b)
{
    return spu_extract(spu_gather(spu_cmpeq(a, b)), 0) != 15;
}

/* What has changed goes to the shadow, the counter last. */
static int tell(void)
{
    int changed = 0;
    for (int i = 0; i < ANSWERS; i++) {
        vector unsigned now = QUAD(answers[i]);
        if (running && !different(now, told[i]))
            continue;
        told[i] = now;
        move(&told[i], SHADOW + answers[i], 16, answers[i] == DONE ? MFC_PUTB_CMD : MFC_PUT_CMD);
        changed = 1;
    }
    if (changed)
        wait_for(1u << TAG);
    return changed;
}

static int take(unsigned at)
{
    if (start[at / 4 + 1])
        return 0;
    QUAD(at) = *(volatile vector unsigned *)&start[at / 4];
    none = spu_splats(~0u);
    move(&none, SHADOW + at, 16, MFC_PUT_CMD);              /* the answer comes later, so nobody has written here again */
    wait_for(1u << TAG);
    return 1;
}

static void tell_busy(unsigned value)
{
    busy = spu_splats(value);
    move(&busy, SHADOW + VIDEO_BUSY, 16, MFC_PUT_CMD);
    wait_for(1u << TAG);
}

/* Each time the decoder looks for something new to do. */
void poll(void)
{
    if (!running) {
        spu_writech(SPU_WrDec, ~0u);
        since = worked = ~0u;
    }
    int work = tell();
    running = 1;
    move(start, SHADOW, 128, MFC_GET_CMD);
    wait_for(1u << TAG);
    if (take(COMMAND))
        work = 1, counts[0]++;
    if (take(CONTROL))
        work = 1, counts[1]++;
    unsigned new = signal(0);
    if (new) {
        pending |= new;
        work = 1, counts[2]++;
        for (unsigned t = spu_readch(SPU_RdDec); t - spu_readch(SPU_RdDec) < 16;)
            ;                                               /* the values were written just before the signal */
        move(block, SHADOW + 0x80, 0x300, MFC_GET_CMD);
        wait_for(1u << TAG);
        for (int i = 0; i < VALUES; i++)
            QUAD(values[i]) = *(volatile vector unsigned *)&block[(values[i] - 0x80) / 4];
        if ((new & 0x1F0) == OUT_START)
            for (unsigned at = OUT_ADDRESS; at <= OUT_SIZE; at += 16)
                QUAD(at) = *(volatile vector unsigned *)&block[(at - 0x80) / 4];
    }
    unsigned now = spu_readch(SPU_RdDec);
    if (!(counts[4]++ & 0xFFF)) {
        move(counts, SHADOW + 0x54040, 32, MFC_PUT_CMD);
        wait_for(1u << TAG);
    }
    if (work)
        worked = now;
    if (worked - now < IDLE && since - now < SLICE)
        return;
    /* The sound program gets its turn. It gives the SPU back when it has nothing to do and sees a reason in the shadow. */
    int left = worked - now < IDLE;
    if (left)
        tell_busy(1);
    counts[3]++;
    yield();
    if (left)
        tell_busy(0);
    since = worked = spu_readch(SPU_RdDec);
}

void count(void)
{
    result[0] = pending != 0;
}

void read(void)
{
    result[0] = pending;
    pending = 0;
}
