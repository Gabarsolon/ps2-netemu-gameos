/* In the sound and picture program, see tools/spuglue.py. Addresses below 0x40000 are in its local store. */
#include "common.h"

#define HERE(a) ((volatile unsigned *)(a))
extern volatile unsigned result[4];
static unsigned pending, polls, working, left;
static volatile unsigned block[0x320 / 4] __attribute__((aligned(128)));

/* Signals that the program has not seen yet. The data they are about is in the shadow: two blocks of 64 bytes that the I/O
 * program has filled. */
static void poll(void)
{
    unsigned new = signal(0);
    if (!new)
        return;
    pending |= new;
    move(HERE(0x2E000), SHADOW + 0x2E000, 64, MFC_GET_CMD);
    move(HERE(0x2E200), SHADOW + 0x2E200, 64, MFC_GET_CMD);
    wait_for(1u << TAG);
}

/* GameOS stops the clock of an SPU thread (the decrementer) while another one has the SPU. The program makes a sample when its
 * clock reaches the value at 0x2f000, so that one moves by the time that is missing. The main CPU's clock in the shadow is up to
 * a millisecond old, which makes ours a little late but lets no error grow. */
static unsigned alone;                                      /* the decoder has an SPU of its own */
static void catch_up(void)
{
    static volatile unsigned now[8] __attribute__((aligned(16)));
    static unsigned offset, set;                            /* our time is offset - decrementer */
    enum { MOST = 79800 * 15 };                             /* more than the buffers hold would be lost */
    move(now, SHADOW + CLOCK, 16, MFC_GET_CMD);
    wait_for(1u << TAG);
    alone = now[1];
    unsigned clock = spu_readch(SPU_RdDec);
    int late = (int)(now[0] - (offset - clock));
    if (!set || late > 0) {
        offset = now[0] + clock;
        if (set) {
            now[6] += late;
            HERE(0x2F000)[0] += late > MOST ? MOST : late;
        }
        set = now[0] != 0;
    }
    now[4]++;
    move(now + 4, SHADOW + CLOCK + 16, 16, MFC_PUT_CMD);    /* for the log */
    wait_for(1u << TAG);
}

/* The program calls this before each sample and while it waits for the time of the next. When it has made all that are due, this
 * is the moment to let the video decoder work, if there is something for it to do. */
static void share(void)
{
    static volatile unsigned start[32] __attribute__((aligned(128))), signals[32] __attribute__((aligned(128)));
    static unsigned rounds;
    if (alone) {                                            /* still? The SPU count changes while games run */
        if (rounds++ & 63)
            return;
        catch_up();
        if (alone)
            return;
    }
    if (rounds++ & 3 || (int)(HERE(0x2F000)[0] - spu_readch(SPU_RdDec)) >= 0)
        return;
    move(start, VIDEO_SHADOW, 128, MFC_GET_CMD);
    move(signals, VIDEO_SHADOW + SIGNAL, 128, MFC_GET_CMD);
    wait_for(1u << TAG);
    if (!start[5] || !start[17] || signals[3] || signals[8])
        yield();
    catch_up();
}

void count(void)
{
    poll();
    if (!pending)
        share();
    result[0] = pending != 0;
}

void read(void)
{
    while (!pending)
        poll();
    result[0] = pending;
    pending = 0;
}

/* Before the program offers its blocks to the I/O program: two of them carry data from here. */
void record(void)
{
    move(HERE(0x2E080), SHADOW + 0x2E080, 64, MFC_PUT_CMD);
    move(HERE(0x2E280), SHADOW + 0x2E280, 64, MFC_PUT_CMD);
    wait_for(1u << TAG);
}

static void copy(unsigned from, unsigned to)
{
    for (; from < to; from += 16)
        *(volatile vector unsigned *)from = *(volatile vector unsigned *)((unsigned)block + from - 0x1A100);
}

/* Once per round of the main loop, 48000 times a second. The main CPU asks for a picture with a block of values at 0x1a100;
 * its first word is not 0 until the picture is done. */
void picture(void)
{
    static volatile unsigned zero[4] __attribute__((aligned(16)));
    if (polls++ & 7)
        return;
    move(block, SHADOW + 0x1A100, 0x320, MFC_GET_CMD);
    wait_for(1u << TAG);
    HERE(0x1A150)[0] = block[0x50 / 4];                     /* is the PS2's video output on? */
    if (!HERE(0x1A100)[0]) {
        if (working) {
            working = 0;
            move(zero, SHADOW + 0x1A100, 4, MFC_PUT_CMD);
            wait_for(1u << TAG);
        } else if (block[0]) {
            move(block, SHADOW + 0x1A100, 0x320, MFC_GET_CMD);  /* again: the first word was the last one written */
            wait_for(1u << TAG);
            /* Only what the main CPU writes (its 0x261f18). The places between belong to this program: 0x1a130
             * and 0x1a140 say where the pictures are, 0x1a190 how long a line is. */
            copy(0x1A120, 0x1A130);
            copy(0x1A160, 0x1A190);
            copy(0x1A1A0, 0x1A1E0);
            copy(0x1A250, 0x1A420);
            working = 1;
            HERE(0x1A100)[0] = block[0];
        }
    }
    if (left++ & 15)
        return;
    /* settings from the main CPU, and two values for it */
    move(HERE(0x2E784), SHADOW + 0x2E784, 4, MFC_GET_CMD);
    move(HERE(0x2E7C0), SHADOW + 0x2E7C0, 32, MFC_GET_CMD);
    move(HERE(0x35150), SHADOW + 0x35150, 16, MFC_GET_CMD);
    move(HERE(0x2E788), SHADOW + 0x2E788, 8, MFC_PUT_CMD);
    move(HERE(0x35140), SHADOW + 0x35140, 4, MFC_PUT_CMD);
    wait_for(1u << TAG);
}
