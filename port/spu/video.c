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
enum { COMMAND = 0x10, CONTROL = 0x40, DONE = 0x70, TICKS = 80, SLICE = 3000 * TICKS, IDLE = 200 * TICKS, LOOKS = 16,
       OUT_ADDRESS = 0xD0, OUT_SIZE = 0xE0, OUT_START = 0x90 };

extern volatile unsigned result[4];
static const unsigned short values[] = {0xB0, 0xC0, 0x100, 0x110, 0x120, 0x130, 0x300, 0x310, 0x350, 0x360};
/* Where the decoder's answers are: one bit for each 16 bytes of these lines of 128. The counter is in the first line. */
enum { VALUES = sizeof values / sizeof *values, FIRST = 1 | 4 | 8 | 32 | 64 | 128, SECOND = 1 | 2 | 4 | 32 | 64 | 128,
       THIRD = 16 | 32 | 64 | 128, LAST = 4 | 8 | 128 };
static volatile vector unsigned told[0x380 / 16], busy;
static volatile unsigned start[32] __attribute__((aligned(128))), answer[32] __attribute__((aligned(128))), block[0x300 / 4] __attribute__((aligned(128)));
static unsigned pending, running, since, worked, alone, left_at, waits_from, emptying;
/* For the log: commands, controls, signals, yields, polls, time at work, time without anything to do, last command, and then
 * how many commands there were of each of the 16 kinds. */
volatile unsigned counts[32] __attribute__((aligned(16)));

static inline int different(vector unsigned a, vector unsigned b)
{
    return spu_extract(spu_orx(spu_xor(a, b)), 0) != 0;
}

/* The main CPU waits for every single answer, hundreds of thousands of times a second, so the time of each transfer counts.
 * Whole lines with a reservation are the quickest way in both directions: the SPU keeps them in a small cache of its own, and
 * the main CPU gets them from there, not from memory. */
static int get_line(volatile unsigned *to, unsigned line)
{
    spu_mfcdma32(to, SHADOW + line, 128, 0, MFC_GETLLAR_CMD);
    return spu_readch(MFC_RdAtomicStat);
}

static int put_line(volatile unsigned *from, unsigned line)
{
    spu_mfcdma32(from, SHADOW + line, 128, 0, MFC_PUTLLC_CMD);
    return !(spu_readch(MFC_RdAtomicStat) & MFC_PUTLLC_STATUS);
}

/* What has changed in this line goes to the shadow, all at once. */
static int tell_line(unsigned line, unsigned places)
{
    volatile vector unsigned *here = &QUAD(line), *old = &told[line / 16], *out = (volatile vector unsigned *)answer;
    unsigned changed = 0;
    for (unsigned k = 0; k < 8; k++)
        if (places >> k & 1 && (!running || different(here[k], old[k]))) {
            old[k] = here[k];
            changed |= 1u << k;
        }
    if (!changed)
        return 0;
    do {
        get_line(answer, line);
        for (unsigned k = 0; k < 8; k++)
            if (changed >> k & 1)
                out[k] = old[k];
    } while (!put_line(answer, line));
    return 1;
}

/* The program's registers 99 to 102: bit position in the stream, how many bits it has from there, and the 32 bytes around it. */
volatile vector unsigned stream[4];

/* After command 4 (read n bits) the next 64 bits of the stream and the position go along with the result, with a mark in the
 * control value. The main CPU can answer the next such commands from them without asking here (source/ipu.S). */
static void look_ahead(void)
{
    enum { RESULT = 0xA0, THERE = 0x08000000 };
    unsigned at = spu_extract(stream[0], 0) & 127;
    vector unsigned answer = QUAD(RESULT), next;
    if (counts[7] >> 28 != 4 || spu_extract(stream[1], 0) < 256)
        return;
    const vector unsigned first = {0x00010203, 0x04050607, 0x08090A0B, 0x0C0D0E0F};
    vector unsigned bytes = spu_add(first, spu_splats((at >> 3) * 0x01010101u));
    next = spu_shuffle(stream[2], stream[3], (vector unsigned char)bytes);
    next = spu_slqw(next, at & 7);
    if (spu_extract(next, 0) != spu_extract(answer, 1)) {   /* not what the program read there: better nothing */
        counts[24]++;
        return;
    }
    counts[25]++;
    answer = spu_insert(spu_extract(answer, 0) | THERE, answer, 0);
    answer = spu_insert(spu_extract(next, 1), answer, 2);
    QUAD(RESULT) = spu_insert(spu_extract(next, 2), answer, 3);
    QUAD(0x90) = QUAD(0x50);                                /* the position register; this place belongs to command 3 */
}

/* The line with the counter goes last. Without a new counter the lines that change seldom wait for a round with `all`. */
static int tell(int all)
{
    if (emptying) {                                         /* see take() */
        emptying = 0;
        if (spu_readch(MFC_RdAtomicStat) & MFC_PUTLLC_STATUS)
            do {
                get_line(start, 0);
                for (unsigned at = COMMAND; at <= CONTROL; at += CONTROL - COMMAND)
                    if (!start[at / 4 + 1])
                        *(volatile vector unsigned *)&start[at / 4] = spu_splats(~0u);
            } while (!put_line(start, 0));
    }
    int changed = 0;
    int done = spu_extract(QUAD(DONE), 0) != spu_extract(told[DONE / 16], 0);
    if (done)
        look_ahead();
    if (all || done)
        changed = tell_line(0x100, THIRD) | tell_line(0x300, LAST);
    changed |= tell_line(0x80, SECOND);
    return changed | tell_line(0, FIRST);
}

/* Takes the command and the control value in `start`, if they are there, and empties their places. The result of that transfer
 * comes while the decoder works. Nobody writes there before the answer, so tell() can still repeat it. */
static int take(void)
{
    int found = 0;
    for (unsigned at = COMMAND; at <= CONTROL; at += CONTROL - COMMAND) {
        volatile vector unsigned *place = (volatile vector unsigned *)&start[at / 4];
        if (start[at / 4 + 1])
            continue;
        QUAD(at) = *place;
        *place = spu_splats(~0u);
        found |= at;
    }
    if (found) {
        spu_mfcdma32(start, SHADOW, 128, 0, MFC_PUTLLC_CMD);
        emptying = 1;
    }
    return found;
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
        move(block, SOUND_SHADOW + CLOCK, 16, MFC_GET_CMD);
        wait_for(1u << TAG);
        alone = block[1];
    }
    unsigned entry = spu_readch(SPU_RdDec);
    if (left_at) {
        counts[5] += left_at - entry;
        waits_from = entry;
        left_at = 0;
    }
    unsigned round = counts[4]++;
    if (!(round & 255)) {                                   /* the other SPU can go at any time, see source/lend.S */
        move(block, SOUND_SHADOW + CLOCK, 16, MFC_GET_CMD);
        wait_for(1u << TAG);
        alone = block[1];
    }
    int work = tell(!(round & 15));
    running = 1;
    /* A new command usually comes soon. Looking for it here is quicker than one more round of the decoder's loop. */
    unsigned new = 0;
    int found = 0;
    for (unsigned look = 0; look < LOOKS && !found && !new; look++) {
        get_line(start, 0);
        found = take();
        if (!found && !(look & 3))
            new = signal(0);
    }
    if (found & COMMAND) {
        work = 1, counts[0]++;
        counts[7] = spu_extract(QUAD(COMMAND), 0);
        counts[8 + (counts[7] >> 28)]++;
    }
    if (found & CONTROL)
        work = 1, counts[1]++;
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
    if (!(round & 0x3FFF)) {
        move(counts, SHADOW + 0x54040, sizeof counts, MFC_PUT_CMD);
        wait_for(1u << TAG);
    }
    if (work) {
        worked = now;
        if (waits_from)
            counts[6] += waits_from - now;
        waits_from = 0;
        left_at = now;
    }
    if (alone || (worked - now < IDLE && since - now < SLICE))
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
