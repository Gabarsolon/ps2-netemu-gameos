/* The sound. The sound program fills four buffers of 0x1000 bytes in turn and leaves a record for each at RECORD, meant for
 * the audio chip (sound.c). Here GameOS plays them. A buffer holds 4 parts of 0x400 bytes, each starting with 64 samples for
 * the left side and 64 for the right, 16 bits. That is 256 samples at 48 kHz, as much as one block of GameOS. */
#include <audio/audio.h>
#include <string.h>
#include <sys/thread.h>
#include "emu.h"

#define RECORD(n) (SPU_SHADOW + 0x40210 + (n) * 32)    /* SOUND_READY, then the page of the buffer << 12 | 2 */
enum { BUFFERS = 0x88400000, BLOCKS = 8, SAMPLES = 256, AHEAD = 3 };

static volatile u32 opened;
static u32 port;

/* The audio library closes the port, so that the XMB gets the sound back. */
void audio_stop(void)
{
    if (!opened)
        return;
    opened = 0;
    s32 a = audioPortStop(port), b = audioPortClose(port), c = audioQuit();
    LOG("audio: %x %x %x\n", (unsigned)a, (unsigned)b, (unsigned)c);
}

static void audio_thread(void *nothing)
{
    (void)nothing;
    u32 filled = 0, played = 0, silent = 0, loud = 0, next = 0, of[BLOCKS] = {0};
    audioPortParam param = {.numChannels = AUDIO_PORT_2CH, .numBlocks = BLOCKS};
    audioPortConfig config;
    s32 a = audioInit(), b = audioPortOpen(&param, &port), c = audioGetPortConfig(port, &config), d = audioPortStart(port);
    LOG("  audio: %x %x %x %x, blocks at %x\n", (unsigned)a, (unsigned)b, (unsigned)c, (unsigned)d, (unsigned)config.audioDataStart);
    if (a || b || c || d)
        return;
    opened = 1;
    f32 *block = (f32 *)(uintptr_t)config.audioDataStart;
    volatile u64 *position = (volatile u64 *)(uintptr_t)config.readIndex;
    u32 reading = (u32)*position % BLOCKS, writing = (reading + AHEAD) % BLOCKS;
    for (u32 round = 1;; round++) {
        sleep_us(1000);
        if (!opened)
            sysThreadExit(0);
        for (u32 now = (u32)*position % BLOCKS; reading != now; reading = (reading + 1) % BLOCKS) {
            memset(block + reading * SAMPLES * 2, 0, SAMPLES * 2 * sizeof(f32));    /* or it would be heard again */
            silent += !(filled >> reading & 1);
            filled &= ~(1u << reading);
            if (of[reading]) {                              /* played: the sound program may fill that buffer again */
                U32(RECORD(of[reading] - 1)) = 0;
                u32 buffer = of[reading] - 1, others = 0;
                of[reading] = 0;
                for (u32 i = 0; i < BLOCKS; i++)
                    others += of[i] != 0;
                sound_played(buffer, !others);              /* what the interrupt of the audio chip leads to */
            }
            if ((reading + 1) % BLOCKS == writing)          /* the emulator is late: leave it some room again */
                writing = (writing + AHEAD) % BLOCKS;
        }
        while (U32(RECORD(next)) == SOUND_READY && (writing + 1) % BLOCKS != reading) {
            f32 *to = block + writing * SAMPLES * 2;
            u32 buffer = U32(RECORD(next) + 4) >> 12 & 7;   /* 4: silence */
            const s16 *from = (const s16 *)(uintptr_t)(BUFFERS + buffer * 0x1000);
            for (u32 part = 0; part < 4 && buffer < 4; part++, from += 0x200)
                for (u32 i = 0; i < 64; i++) {
                    *to++ = from[i] * (1.0f / 32768);
                    *to++ = from[i + 64] * (1.0f / 32768);
                    loud += from[i] > 500;
                }
            U32(RECORD(next)) = SOUND_TAKEN;
            of[writing] = next + 1;
            next = (next + 1) & 3;
            filled |= 1u << writing;
            writing = (writing + 1) % BLOCKS;
            played++;
        }
        if (round % 4000 == 0)
            LOG("  audio: %u blocks, %u silent, %u loud samples\n", (unsigned)played, (unsigned)silent, (unsigned)loud), video_state();
    }
}

void audio_start(void)
{
    sys_ppu_thread_t id;
    sysThreadCreate(&id, audio_thread, NULL, 120, 0x4000, 0, (char *)"audio");
}
