/* Stands in for the program of the PS2's sound processor, which has no SPU yet. There is no sound, but the I/O processor
 * gets its answers, so PS2 software does not wait forever.
 *
 * What the two share, all in the local store of the I/O program (read in both programs):
 * - 0x25080: for each 16-bit sound register the last value the PS2 wrote, with a count of the writes above it.
 * - 0x27100: the same from the sound side. The PS2 reads this one as soon as the counts agree.
 * - 0x260a0: ring of 1024 writes, half the register's offset above the value. Head at 0x26080, tail at 0x26090. */
#include <ppu-lv2.h>
#include <sys/systime.h>
#include <sys/thread.h>

#include "emu.h"

#define IOP (SPU_LS(0))
#define CHANNEL_4 (IOP + 0x2AFE0)           /* device side of the two sound transfers: valid, address, size */
#define CHANNEL_7 (IOP + 0x2B010)
#define ROOM 0x10000
#define BLOCK 0x400                         /* 256 samples of two channels */
#define BLOCK_TICKS (79800000 / 48000 * 256)

static uint16_t registers[0x800 / 2];

static void offer(u32 record, u32 buffer, u32 size)
{
    U32(record + 4) = buffer;
    U32(record + 8) = size;
    __asm__ volatile("eieio");
    U32(record) = 0xFFFFFFFFu;
}

/* What the PS2 reads from a register, whatever it wrote. */
static void show(u32 address, u32 value)
{
    U32(IOP + 0x27100 + address * 2) = (U32(IOP + 0x25080 + address * 2) & 0xFFFF0000u) | value;
}

static void sound_thread(void *arg)
{
    u32 buffer = (u32)PTR(arg), tail = 0, writes = 0, blocks[2] = {0, 0};
    u64 next[2] = {0, 0}, t;
    for (;;) {
        sysUsleep(200);
        if (shutting_down)
            continue;
        u32 head = U32(IOP + 0x26080) & 1023;
        while (tail != head) {
            u32 entry = U32(IOP + 0x260A0 + tail * 4), at = (entry >> 16 << 1 & 0xFFFF) * 2;
            if (at < 0x1000) {
                registers[at / 4] = (uint16_t)entry;
                U32(IOP + 0x27100 + at) = U32(IOP + 0x25080 + at);
            }
            if (writes++ < 40)
                LOG("    sound register %x = %04x\n", (unsigned)at / 2, (unsigned)(entry & 0xFFFF));
            tail = (tail + 1) & 1023;
        }
        U32(IOP + 0x26090) = tail;
        for (u32 core = 0; core < 0x800; core += 0x400) {
            show(core + 0x344, 0x80);               /* no transfer is running */
            show(core + 0x340, 0xFFFF);             /* all voices have reached their end */
            show(core + 0x342, 0x00FF);
        }
        __asm__ volatile("mftb %0" : "=r"(t));
        for (u32 core = 0; core < 2; core++) {
            u32 record = core ? CHANNEL_7 : CHANNEL_4;
            if (U32(record))
                continue;
            if (registers[(0x1B0 + core * 0x400) / 2] & 3) {        /* streaming: one block in the time it plays */
                if (t < next[core])
                    continue;
                next[core] = t + BLOCK_TICKS;
                offer(record, buffer, BLOCK);
            } else
                offer(record, buffer, ROOM);
            if (blocks[core]++ < 10)
                LOG("    sound transfer %u offered\n", (unsigned)core);
        }
    }
}

void sound_stand_in(u32 buffer)
{
    sys_ppu_thread_t thread;
    sysThreadCreate(&thread, sound_thread, (void *)(uintptr_t)buffer, 400, 0x4000, 0, (char *)"no sound");
}
