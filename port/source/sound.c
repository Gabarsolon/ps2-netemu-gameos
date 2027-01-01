/* The program that plays the PS2's sound and puts its pictures together (spu_spu2, role 1). A process can have five raw
 * SPUs, and they are taken, so this one runs as an SPU thread. Nobody can reach the local store of such a thread, so the
 * others use a block of memory instead, and glue code in the two SPU programs carries the data over: tools/spuglue.py. */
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

static sys_spu_group_t group;
static sys_spu_thread_t sound;
static volatile u32 ended;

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

static void wait_for_end(void *unused)
{
    u32 cause = 0, status = 0;
    (void)unused;
    s32 r = sysSpuThreadGroupJoin(group, &cause, &status);
    ended = 1;
    LOG("the sound SPU thread ended: %x, cause %x, status %x\n", (unsigned)r, (unsigned)cause, (unsigned)status);
    sysThreadExit(0);
}

/* `start` is the emulator's own start function for this program, 0x1ff18. It fills in addresses and waits for a message;
 * tools/kcalls.py takes out the start itself. The values end up in the shadow, and the thread starts with a copy of it. */
void sound_start(void)
{
    /* The SDK's sysSpuSegment lacks the padding: the kernel reads the address 16 bytes in. */
    static struct { u32 type, to, size, padding, from, padding2; } segment;
    static sysSpuImage image;
    static const char name[] = "ps2 sound and picture";
    sysSpuThreadGroupAttribute group_attribute;
    sysSpuThreadAttribute attribute;
    sysSpuThreadArgument argument;
    sys_ppu_thread_t thread;
    s32 a, b, c;

    memset((void *)(uintptr_t)SPU_SHADOW, 0, 0x60000);
    memcpy((void *)(uintptr_t)SPU_SHADOW, (void *)(uintptr_t)PROGRAM, PROGRAM_SIZE);
    INSERT(SPU_SHADOW, GLUE_SOUND, sound);
    INSERT(SPU_LS(0), GLUE_IOP, iop);
    U32(SPU_SHADOW + 0x44014) = 1;                          /* the message that the start function waits for */
    U32(SPU_SHADOW + 0x44004) = 0x1234;
    emu(0x1FF18, 0, 0, 0, 0);

    segment.type = SPU_SEGMENT_TYPE_COPY;
    segment.to = 0;
    segment.size = LOADED;
    segment.from = SPU_SHADOW;
    image.type = SPU_IMAGE_TYPE_USER;
    image.entryPoint = ENTRY;
    image.segments = PTR(&segment);
    image.segmentCount = 1;
    memset(&group_attribute, 0, sizeof group_attribute);
    group_attribute.nsize = sizeof name;
    group_attribute.name = name;
    memset(&attribute, 0, sizeof attribute);
    attribute.nsize = sizeof name;
    attribute.name = name;
    memset(&argument, 0, sizeof argument);
    a = sysSpuThreadGroupCreate(&group, 1, 16, &group_attribute);
    b = sysSpuThreadInitialize(&sound, group, 0, &image, &attribute, &argument);
    c = sysSpuThreadGroupStart(group);
    LOG("sound SPU thread: %x %x %x, signals %x\n", (unsigned)a, (unsigned)b, (unsigned)c, (unsigned)U32(SIGNAL));
    if (a || b || c)
        leave("no SPU for the sound and the picture");
    sysThreadCreate(&thread, wait_for_end, NULL, 500, 0x4000, 0, (char *)"sound end");
}

/* Test help for the end of a run: the program's local store goes to /dev_hdd0/tmp/port_spu5.bin. */
void sound_state(void)
{
    static u64 part[0x800];
    s32 file, r = 0;
    u64 done;
    LOG("sound SPU thread: %s, signals waiting %x\n", ended ? "ended" : "there", (unsigned)U32(SIGNAL));
    if (ended || sysLv2FsOpen("/dev_hdd0/tmp/port_spu5.bin", SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0))
        return;
    for (u32 a = 0; a < 0x40000; a += sizeof part) {
        for (u32 i = 0; i < sizeof part / 8 && !r; i++)
            r = sysSpuThreadReadLocalStorage(sound, a + i * 8, &part[i], 8);
        sysLv2FsWrite(file, part, sizeof part, &done);
    }
    sysLv2FsClose(file);
    LOG("  its local store is saved: %x\n", (unsigned)r);
}

void sound_stop(void)
{
    if (sound && !ended)
        LOG("sound SPU thread stops: %x\n", (unsigned)sysSpuThreadGroupTerminate(group, 0));
}
