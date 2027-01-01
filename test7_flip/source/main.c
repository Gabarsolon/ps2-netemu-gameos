/* Which flip commands reach the TV? Every way gets its own colour for 2.5 seconds. Sony's library opens the chip, and the
 * risky ways come last. */
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <ppu-types.h>
#include <rsx/gcm_sys.h>
#include <rsx/rsx.h>
#include <sys/file.h>
#include <sys/lv2_syscall.h>
#include <sys/process.h>
#include <sysutil/sysutil.h>
#include <sysutil/video.h>
#include <unistd.h>

SYS_PROCESS_PARAM(1001, 0x10000);

static s32 out;
static void LOG(const char *format, ...)
{
    char line[256];
    u64 done;
    va_list list;
    va_start(list, format);
    int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    sysLv2FsWrite(out, line, n, &done);
    sysLv2FsFsync(out);
}

static gcmContextData *gcm;
static u32 handle, context;
static u64 video, control, info, reports, device, more;
static u32 memory;
#define CONTEXT 0x55555554u             /* the library's context, number 1 */
enum { FIRST = 0x1000000, NEXT = 0x800000 };

static s32 attribute(u32 what, u64 a, u64 b, u64 c, u64 d)
{
    lv2syscall6(674, CONTEXT, what, a, b, c, d);
    return (s32)p1;
}

static void set_mode(u32 resolution, u32 width, u32 height)
{
    videoConfiguration config;
    memset(&config, 0, sizeof config);
    config.resolution = resolution;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.aspect = VIDEO_ASPECT_AUTO;
    config.pitch = width * 4;
    LOG("mode %ux%u: %x\n", (unsigned)width, (unsigned)height, (unsigned)videoConfigure(0, &config, NULL, 0));
    for (u32 i = 0; i < 2; i++)
        LOG("  buffer %u: %x\n", (unsigned)i, (unsigned)gcmSetDisplayBuffer(i, FIRST + i * NEXT, width * 4, width, height));
    gcmSetFlipMode(GCM_FLIP_VSYNC);
    sleep(2);
}

static void fill(u32 colour)
{
    for (u32 i = 0; i < 2; i++)
        for (u32 n = 0; n < 1920 * 1080; n++)
            ((volatile u32 *)(uintptr_t)(memory + FIRST + i * NEXT))[n] = colour;
}

static void commands(const u32 *word, u32 count)
{
    u32 *to = (u32 *)gcm->current;
    for (u32 i = 0; i < count; i++)
        to[i] = word[i];
    gcm->current = to + count;
    rsxFlushBuffer(gcm);
}
#define SEND(...) do { const u32 w[] = {__VA_ARGS__}; commands(w, sizeof w / 4); } while (0)

enum way { LIBRARY, LAST_QUEUED, NUMBER, CPU, RESTORE_BEFORE, RESTORE_AFTER, NO_RESTORE, EXACT, EXACT_MARK, WAYS };
static const char *const name[WAYS] = {"the library", "queue and flip, 0xf", "queue and flip, number", "two system calls",
                                       "as the library, label context restored before the flip", "the same, restored after it",
                                       "as the library, not restored", "the library's words without its call and mark", "the same with its mark"};

static void flip(enum way way, u32 i)
{
    switch (way) {
    case LIBRARY: gcmSetFlip(gcm, i); rsxFlushBuffer(gcm); break;
    case LAST_QUEUED: SEND(0x4E944, i, 0x4E924, 0x8000010F); break;
    case NUMBER: SEND(0x4E944, i, 0x4E924, 0x80000100 | i); break;
    case CPU: attribute(0x103, 1, i, 0, 0); usleep(17000); attribute(0x102, 1, 0x8000010F, 0, 0); break;
    case RESTORE_BEFORE: SEND(0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1,
                              0x40064, 0x10, 0x4006C, 0xFFFFFFFF, 0x40060, 0x66616661, 0x4E924, 0x8000010F); break;
    case RESTORE_AFTER: SEND(0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1,
                             0x40064, 0x10, 0x4006C, 0xFFFFFFFF, 0x4E924, 0x8000010F, 0x40060, 0x66616661); break;
    case NO_RESTORE: SEND(0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1,
                          0x40064, 0x10, 0x4006C, 0xFFFFFFFF, 0x4E924, 0x8000010F); break;
    case EXACT: SEND(0x4E000, 0xCAFEBABE, 0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1,
                     0x40060, 0x66616661, 0x4E924, 0x80000100 | i); break;
    case EXACT_MARK: SEND(0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1,
                     0x40060, 0x66616661, 0x40064, 0x10, 0x4006C, 0xFFFFFFFF, 0x4E924, 0x80000100 | i); break;
    }
}

static void labels(void)
{
    volatile u32 *d = (u32 *)(uintptr_t)device, *i = (u32 *)(uintptr_t)info;
    if (!device || !info)
        return;
    LOG("  labels %08x %08x %08x %08x %08x %08x\n", (unsigned)d[0], (unsigned)d[4], (unsigned)d[8], (unsigned)d[12], (unsigned)d[16], (unsigned)d[20]);
    for (u32 head = 0; head < 2; head++) {
        volatile u32 *h = i + (0x10C0 + head * 0x40) / 4;
        LOG("  head %u: %08x %08x %08x %08x | %08x %08x %08x %08x | %08x %08x %08x %08x\n", (unsigned)head, (unsigned)h[0], (unsigned)h[1], (unsigned)h[2],
            (unsigned)h[3], (unsigned)h[4], (unsigned)h[5], (unsigned)h[6], (unsigned)h[7], (unsigned)h[8], (unsigned)h[9], (unsigned)h[10], (unsigned)h[11]);
    }
}

static void show(enum way way, u32 colour)
{
    gcmControlRegister volatile *control = gcmGetControlRegister();
    fill(0);
    usleep(300000);
    fill(colour);
    LOG("%06x: %s\n", (unsigned)colour, name[way]);
    for (u32 i = 0; i < 62; i++) {
        flip(way, i & 1);
        cellSysutilCheckCallback();
        usleep(40000);
    }
    LOG("  put %x, get %x\n", (unsigned)control->put, (unsigned)control->get);
    labels();
}

/* The same without the library, as the port opens the chip. */
static s32 raw(u32 what, u64 a, u64 b, u64 c, u64 d) { lv2syscall6(674, context, what, a, b, c, d); return (s32)p1; }
static s32 other(u32 what, u64 a, u64 b) { lv2syscall5(677, what, a, b, 0, 0); return (s32)p1; }
#define P(x) ((u32)(uintptr_t)&(x))

static u32 *ring, at;
#define QUEUE(...) do { const u32 w[] = {__VA_ARGS__}; for (u32 i = 0; i < sizeof w / 4; i++) ring[at / 4 + i] = w[i]; at += sizeof w; \
                        __sync_synchronize(); ((volatile u32 *)(uintptr_t)control)[0x10] = at; } while (0)

static void queue_state(const char *when)
{
    volatile u32 *c = (u32 *)(uintptr_t)control;
    LOG("  %s: put %x, get %x, ref %x\n", when, (unsigned)c[0x10], (unsigned)c[0x11], (unsigned)c[0x12]);
    labels();
}

static void show_queue(const char *what, u32 colour, int mark)
{
    fill(0);
    usleep(300000);
    fill(colour);
    LOG("%06x: %s\n", (unsigned)colour, what);
    for (u32 n = 0; n < 40; n++) {
        u32 i = n & 1;
        QUEUE(0x4E944, i, 0x40060, 0x56616661, 0x40064, 0x30, 0x4006C, 0, 0x40064, 0x30, 0x40068, 1, 0x40060, 0x66616661);
        if (mark)
            QUEUE(0x40064, 0x10, 0x4006C, 0xFFFFFFFF);
        QUEUE(0x4E924, 0x80000100 | i);
        cellSysutilCheckCallback();
        if (n < 3) {
            usleep(1000);
            queue_state("1 ms later");
        }
        usleep(50000);
        if (n < 3)
            queue_state("51 ms later");
    }
}

static void without_library(u32 flags, u32 colour)
{
    static char text[64];
    { lv2syscall3(675, P(device), P(more), 8); }
    { lv2syscall7(668, P(handle), P(video), 0xF800000, 0x80000, 0x300000, 15, 8); LOG("memory %x\n", (unsigned)p1); }
    { lv2syscall6(670, P(context), P(control), P(info), P(reports), handle, flags); LOG("context %x: %x\n", (unsigned)p1, (unsigned)context); }
    if (!context)
        return;
    memory = (u32)video;
    memset(ring, 0, 1 << 20);
    { lv2syscall5(672, context, 0, P(*ring), 1 << 20, 0xE000000000000800ull); LOG("  map %x\n", (unsigned)p1); }
    at = 0x1000;
    LOG("  queue %x\n", (unsigned)raw(1, at, at, 0, 0));
    QUEUE(0x40000, 0x31337000, 0x4E000, 0xCAFEBABE, 0x40060, 0x66616661, 0x40050, 0x1234);
    videoConfiguration config;
    memset(&config, 0, sizeof config);
    config.resolution = VIDEO_RESOLUTION_720;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.aspect = VIDEO_ASPECT_AUTO;
    config.pitch = 5120;
    videoConfigure(0, &config, NULL, 0);
    for (u32 head = 0; head < 2; head++)
        raw(0x101, head, 2, 0, 0);
    for (u32 i = 0; i < 2; i++)
        raw(0x104, i, (u64)1280 << 32 | 720, (u64)5120 << 32 | (FIRST + i * NEXT), 0);
    sleep(1);
    queue_state("start");
    snprintf(text, sizeof text, "flags %x", (unsigned)flags);
    show_queue(text, colour, 0);
    show_queue(text, colour >> 1 & 0x7F7F7F, 1);
    { lv2syscall3(673, context, 0, 1 << 20); }
    { lv2syscall1(671, context); LOG("closed: %x\n", (unsigned)p1); }
    { lv2syscall1(669, handle); LOG("freed: %x\n", (unsigned)p1); }
    context = 0;
}

int main(void)
{
    if (sysLv2FsOpen("/dev_hdd0/tmp/port.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0))
        return 1;
    LOG("port starts at %llx\n", (unsigned long long)__builtin_ppc_get_timebase());
    ring = memalign(1 << 20, 1 << 20);
    (void)set_mode;
    (void)show;
    without_library(0x200, 0xFF0000);
    without_library(0x820, 0x00FF00);
    LOG("port stopped\ncleaned up\n");
    return 0;
}
