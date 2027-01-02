/* Two programs run as SPU threads, because a process can have five raw SPUs and they are taken: the one that plays the PS2's
 * sound and puts its pictures together (spu_spu2, role 1), and the video decoder (spu_ipu, role 6). They share the sixth SPU:
 * each gives it up when it has nothing to do. Nobody can reach the local store of such a thread, so the others use a block of
 * memory instead, and glue code in the SPU programs carries the data over: tools/spuglue.py. */
#include <string.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/spu.h>
#include <sys/thread.h>

#include "emu.h"
#include "spu_glue.h"

#define PROGRAM 0x1C1E500u                  /* where tools/spudma.py puts it, and its size there */
#define PROGRAM_SIZE 0x39F00u
#define LOADED 0x3B800u                     /* with the glue */
#define ENTRY 0x5200u
#define SIGNAL (SPU_SHADOW + 0x5400C)
#define RECORDS 25                          /* places with the upper half of the audio chip's address */

#define EMU_TOC 0x751280u                   /* the emulator's r2 */
#define VIDEO (SPU_SHADOW + 0x100000)
#define VIDEO_PROGRAM 0x1C90480u
#define VIDEO_SIZE 0x3AC80u
#define VIDEO_ENTRY 0x31868u

static struct program { const char *name; sys_spu_group_t group; sys_spu_thread_t thread; volatile u32 ended; }
    sound = {"ps2 sound and picture", 0, 0, 0}, video = {"ps2 video decoder", 0, 0, 0};

static void insert(u32 local_store, u32 to, const u32 *code, u32 size, const struct glue_place *place, u32 places)
{
    for (u32 i = 0; i < size / 4; i++)
        U32(local_store + to + i * 4) = code[i];
    for (u32 i = 0; i < places; i++) {
        if (U32(local_store + place[i].at) != place[i].old) {
            LOG("%x has %08x\n", (unsigned)(local_store + place[i].at), (unsigned)U32(local_store + place[i].at));
            leave("the glue is for a different SPU program");
        }
        U32(local_store + place[i].at) = place[i].new;
    }
}
#define INSERT(at, to, name) insert(at, to, glue_##name, sizeof glue_##name, glue_##name##_places, \
                                    sizeof glue_##name##_places / sizeof *glue_##name##_places)

/* Adds bits to the signal register in the shadow, like the real one does. */
void sound_signal(u32 bits)
{
    __sync_fetch_and_or((volatile u32 *)(uintptr_t)SIGNAL, bits);
}

static void wait_for_end(void *which)
{
    struct program *p = which;
    u32 cause = 0, status = 0;
    s32 r = sysSpuThreadGroupJoin(p->group, &cause, &status);
    p->ended = 1;
    LOG("SPU thread \"%s\" ended: %x, cause %x, status %x\n", p->name, (unsigned)r, (unsigned)cause, (unsigned)status);
    sysThreadExit(0);
}

/* Starts an SPU thread with a copy of its shadow. */
static void start(struct program *p, u32 shadow, u32 size, u32 entry)
{
    /* The SDK's sysSpuSegment lacks the padding: the kernel reads the address 16 bytes in. */
    static struct { u32 type, to, size, padding, from, padding2; } segment;
    static sysSpuImage image;
    sysSpuThreadGroupAttribute group_attribute;
    sysSpuThreadAttribute attribute;
    sysSpuThreadArgument argument;
    sys_ppu_thread_t thread;
    s32 a, b, c;

    segment.type = SPU_SEGMENT_TYPE_COPY;
    segment.to = 0;
    segment.size = size;
    segment.from = shadow;
    image.type = SPU_IMAGE_TYPE_USER;
    image.entryPoint = entry;
    image.segments = PTR(&segment);
    image.segmentCount = 1;
    memset(&group_attribute, 0, sizeof group_attribute);
    group_attribute.nsize = strlen(p->name) + 1;
    group_attribute.name = p->name;
    memset(&attribute, 0, sizeof attribute);
    attribute.nsize = strlen(p->name) + 1;
    attribute.name = p->name;
    memset(&argument, 0, sizeof argument);
    a = sysSpuThreadGroupCreate(&p->group, 1, 16, &group_attribute);
    b = sysSpuThreadInitialize(&p->thread, p->group, 0, &image, &attribute, &argument);
    sysSpuThreadSetConfiguration(p->thread, SPU_SIGNAL1_OR | SPU_SIGNAL2_OR);   /* bits add up */
    c = sysSpuThreadGroupStart(p->group);
    LOG("SPU thread \"%s\": %x %x %x\n", p->name, (unsigned)a, (unsigned)b, (unsigned)c);
    if (a || b || c)
        leave("no SPU for the sound or the video decoder");
    sysThreadCreate(&thread, wait_for_end, p, 500, 0x4000, 0, (char *)"SPU thread end");
}

/* `start` is the emulator's own start function for this program, 0x1ff18. It fills in addresses and waits for a message;
 * tools/kcalls.py takes out the start itself. The values end up in the shadow, and the thread starts with a copy of it. */
void sound_start(void)
{
    u32 records = 0;
    memset((void *)(uintptr_t)SPU_SHADOW, 0, 0x60000);
    memcpy((void *)(uintptr_t)SPU_SHADOW, (void *)(uintptr_t)PROGRAM, PROGRAM_SIZE);
    INSERT(SPU_SHADOW, GLUE_SOUND, sound);
    INSERT(SPU_LS(0), GLUE_IOP, iop);
    /* The program hands its buffers to the audio chip through records at 0xa0020210. Here audio.c reads them, in the shadow
     * (ilhu rt,0xa002 becomes ilhu rt,0x7f04). The chip marks a record while it plays the buffer, with the bits 0x07000000;
     * here the program's own record says so from the start, and audio.c clears it. */
    for (u32 a = SPU_SHADOW + 0x9000; a < SPU_SHADOW + 0xA500; a += 4)
        if (U32(a) >> 7 == 0x41500100u >> 7) {
            U32(a) = 0x413F8200u | (U32(a) & 127);
            records++;
        }
    if (records != RECORDS || U32(SPU_SHADOW + 0x1ABA0) != 1)
        leave("the sound program's records are not where they should be");
    U32(SPU_SHADOW + 0x1ABA0) = SOUND_READY;
    U32(SPU_SHADOW + 0x44014) = 1;                          /* the message that the start function waits for */
    U32(SPU_SHADOW + 0x44004) = 0x1234;
    U32(SPU_SHADOW + 0x54080 + 4) = (u32)seventh_spu;       /* CLOCK in spu/common.h: the decoder has an SPU of its own */
    emu(0x1FF18, 0, 0, 0, 0);
    start(&sound, SPU_SHADOW, LOADED, ENTRY);
}

/* Tells the sound program that the audio chip is done with a buffer. Its main loop (0x8ec) reads signal register 2 for this,
 * which GameOS can write for an SPU thread. One bit per buffer (0x9ad0) says that it is free, 0x80000 asks for the next, and 8 says that the
 * chip has run dry: then the program hands over two again (0xa080). `buffers` has one bit for each. */
void sound_played(u32 buffers, int dry)
{
    static u32 told;
    s32 r = sysSpuThreadWriteSignal(sound.thread, 1, buffers << 28 | (dry ? 8 : 0x80000));
    if (r || !told++)
        LOG("  sound buffer played: %x\n", (unsigned)r);
}

/* Does what the emulator's 0x1fc38 does for the video decoder, without its handling of a real SPU. */
void video_start(void)
{
    u32 counter = (u32)U64(EMU_TOC - 29136);                /* what the main CPU has asked for and waits for */
    memset((void *)(uintptr_t)VIDEO, 0, 0x60000);
    memcpy((void *)(uintptr_t)VIDEO, (void *)(uintptr_t)VIDEO_PROGRAM, VIDEO_SIZE);
    INSERT(VIDEO, GLUE_VIDEO, video);
    U32(0xB5B838) = VIDEO;
    U32(0xB5B848) = VIDEO;
    LOG("video decoder: counter at %x, %x; its memory %llx\n", (unsigned)counter, (unsigned)U32(counter),
        (unsigned long long)U64(0xB5B840));
    U32(counter) = 1;                                       /* the decoder counts its own start as the first */
    U32(counter + 8) = U32(counter + 12) = 0x30000;
    emu(0x12B2DC, 3, VIDEO + 0x180, 0, 0);
    emu(0x12B2DC, 4, VIDEO + 0x200, 0, 0);
    emu(0x12B2EC, 8, VIDEO + 0x280, 0, 0);
    for (u32 i = 0; i < 16; i += 4)                         /* no command, no control value */
        U32(VIDEO + 0x10 + i) = U32(VIDEO + 0x40 + i) = ~0u;
    start(&video, VIDEO, 0x3E000, VIDEO_ENTRY);
}

/* What the main CPU has read ahead (ipu.S) goes to the decoder before the emulator's slow path touches its registers. */
void video_flush(void)
{
    extern volatile u32 ipu_ahead[32];
    volatile u32 *record = (volatile u32 *)(uintptr_t)(u32)U64(EMU_TOC - 29136);    /* number of the last message, state */
    u32 bits = ipu_ahead[4];
    if (!bits)
        return;
    while (*(volatile u32 *)(uintptr_t)(VIDEO + 0x70) != record[0])
        ;
    ipu_ahead[4] = 0;
    record[1] = record[8] = 0;
    U64(VIDEO + 0x10) = (u64)(4u << 28 | bits) << 32;
    record[0]++;
    while (*(volatile u32 *)(uintptr_t)(VIDEO + 0x70) != record[0])
        ;
}

/* Test help for the end of a run: the programs' local stores go to /dev_hdd0/tmp/port_spu5.bin and port_spu6.bin. */
static void save(struct program *p, const char *path)
{
    static u64 part[0x800];
    s32 file, r = 0;
    u64 done;
    if (p->ended || sysLv2FsOpen(path, SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0))
        return;
    for (u32 a = 0; a < 0x40000; a += sizeof part) {
        for (u32 i = 0; i < sizeof part / 8 && !r; i++)
            r = sysSpuThreadReadLocalStorage(p->thread, a + i * 8, &part[i], 8);
        sysLv2FsWrite(file, part, sizeof part, &done);
    }
    sysLv2FsClose(file);
    LOG("  the local store of \"%s\" is saved: %x\n", p->name, (unsigned)r);
}

void video_state(void)
{
    const volatile u32 *c = (const volatile u32 *)(uintptr_t)(VIDEO + 0x54040);
    LOG("  video decoder: %s, %u commands, %u control, %u signals, %u pauses, %u rounds; done %x\n", video.ended ? "ended" : "there",
        (unsigned)c[0], (unsigned)c[1], (unsigned)c[2], (unsigned)c[3], (unsigned)c[4], (unsigned)U32(VIDEO + 0x70));
    LOG("  decoder kinds: %u %u %u %u %u %u %u %u %u %u, last %x, at work %u ms, waited %u ms, ahead %u not %u\n", (unsigned)c[8], (unsigned)c[9],
        (unsigned)c[10], (unsigned)c[11], (unsigned)c[12], (unsigned)c[13], (unsigned)c[14], (unsigned)c[15], (unsigned)c[16],
        (unsigned)c[17], (unsigned)c[7], (unsigned)(c[5] / 79800), (unsigned)(c[6] / 79800),
        (unsigned)c[25], (unsigned)c[24]);
}

void sound_state(void)
{
    LOG("sound SPU thread: %s, signals waiting %x\n", sound.ended ? "ended" : "there", (unsigned)U32(SIGNAL));
    save(&sound, "/dev_hdd0/tmp/port_spu5.bin");
    save(&video, "/dev_hdd0/tmp/port_spu6.bin");
}

static void stop(struct program *p)
{
    if (!p->thread)
        return;
    s32 a = p->ended ? 0 : sysSpuThreadGroupTerminate(p->group, 0);
    for (u32 i = 0; i < 100 && !p->ended; i++)              /* wait_for_end */
        sleep_us(1000);
    s32 b = sysSpuThreadGroupDestroy(p->group);
    LOG("SPU thread \"%s\" stops: %x %x\n", p->name, (unsigned)a, (unsigned)b);
}

void sound_stop(void)
{
    stop(&video);
    stop(&sound);
}
