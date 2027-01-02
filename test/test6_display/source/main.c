/* Which set-up of the graphics chip lets a picture reach the TV? Colour bars with four of them, one after the other. */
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
#include <sys/thread.h>
#include <sysutil/video.h>
#include <sysutil/sysutil.h>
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
}

static u32 handle, context;
static gcmContextData *gcm;
static u64 video, control, info, reports;

static s32 attribute(u32 what, u64 a, u64 b, u64 c, u64 d)
{
    lv2syscall6(674, context, what, a, b, c, d);
    return (s32)p1;
}
static s32 device_map(u64 *at, u64 *more) { lv2syscall3(675, (u32)(uintptr_t)at, (u32)(uintptr_t)more, 8); return (s32)p1; }
static s32 allocate(u32 size)
{
    lv2syscall7(668, (u32)(uintptr_t)&handle, (u32)(uintptr_t)&video, size, 0x80000, 0x300000, 15, 8);
    return (s32)p1;
}
static s32 open_context(u32 flags)
{
    lv2syscall6(670, (u32)(uintptr_t)&context, (u32)(uintptr_t)&control, (u32)(uintptr_t)&info, (u32)(uintptr_t)&reports, handle, flags);
    return (s32)p1;
}
static s32 close_context(void) { lv2syscall1(671, context); return (s32)p1; }
static s32 release(void) { lv2syscall1(669, handle); return (s32)p1; }

static void configure(void)
{
    videoState state;
    videoConfiguration config;
    videoResolution size;
    memset(&config, 0, sizeof config);
    s32 r = videoGetState(0, 0, &state);
    videoGetResolution(state.displayMode.resolution, &size);
    config.resolution = state.displayMode.resolution;
    config.format = VIDEO_BUFFER_FORMAT_XRGB;
    config.aspect = state.displayMode.aspect;
    config.pitch = size.width * 4;
    s32 c = videoConfigure(0, &config, NULL, 0);
    LOG("  TV: %x, resolution %x, %ux%u: %x\n", (unsigned)r, state.displayMode.resolution, size.width, size.height, (unsigned)c);
}

static void bars(u32 at)
{
    static const u32 bar[8] = {0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF, 0x202020};
    for (u32 y = 0; y < 1080; y++)
        for (u32 x = 0; x < 1920; x++)
            *(volatile u32 *)(uintptr_t)(at + y * 7680 + x * 4) = bar[x / 240];
}

/* What the library does and the plain set-up does not. */
enum { FLIP_STATUS = 0x10000, BUFFER = 0x20000, WAIT_MODE = 0x40000, BY_NUMBER = 0x80000 };
static void extras(u32 which)
{
    if (which & FLIP_STATUS)
        LOG("  10a: %x\n", (unsigned)attribute(0x10A, 0, 0, 0x80000000u, 0));
    if (which & BUFFER)
        LOG("  104: %x\n", (unsigned)attribute(0x104, 0, (u64)1920 << 32 | 1080, (u64)7680 << 32 | 0x1000000, 0));
    for (u32 head = 0; (which & WAIT_MODE) && head < 2; head++) {
        lv2syscall5(677, 2, head, 0, 0, 0);
        LOG("  2: %x\n", (unsigned)p1);
    }
}

static void show(u32 offset, int by_library)
{
    for (u32 i = 0; i < 400; i++) {
        if (by_library) {
            if (i % 2 == 0) {
                gcmSetFlip(gcm, 0);
                rsxFlushBuffer(gcm);
            }
        } else
            for (u32 head = 0; head < 2; head++)
                attribute(0x102, head, offset, 0, 0);
        cellSysutilCheckCallback();
        usleep(10000);
    }
}

int main(void)
{
    u64 device = 0, more = 0;
    if (sysLv2FsOpen("/dev_hdd0/tmp/port.log", SYS_O_WRONLY | SYS_O_CREAT, &out, 0666, NULL, 0))
        return 1;
    static const u32 flags[] = {0};         /* context flags; 0: Sony's library opens the chip */
    for (u32 step = 0; step < sizeof flags / sizeof *flags; step++) {
        if (flags[step]) {
            s32 r = device_map(&device, &more);
            s32 a = allocate(flags[step] & 0x100000 ? 0xF900000 : 0xF800000), c = open_context(flags[step] & 0xFFFF);
            LOG("flags %x: %x %x %x, memory %x\n", (unsigned)flags[step], (unsigned)r, (unsigned)a, (unsigned)c, (unsigned)video);
            LOG("  context %x\n", (unsigned)context);
            configure();
            extras(flags[step]);
            for (u32 head = 0; head < 2; head++)
                attribute(0x101, head, 2, 0, 0);
            bars((u32)video + 0x1000000);
            LOG("colour bars %u\n", (unsigned)step);
            show(flags[step] & BY_NUMBER ? 0x80000000u : 0x1000000, 0);
            LOG("  closing: %x", (unsigned)close_context());
            LOG(" %x\n", (unsigned)release());
        } else {
            void *host = memalign(1 << 20, 1 << 20);
            s32 r = gcmInitBody(&gcm, 0x80000, 1 << 20, host);
            gcmConfiguration c;
            gcmGetConfiguration(&c);
            LOG("library: %x, memory %x\n", (unsigned)r, (unsigned)(uintptr_t)c.localAddress);
            context = 0x55555554;
            configure();
            bars((u32)(uintptr_t)c.localAddress + 0x1000000);
            LOG("colour bars %u, flip by our call\n", (unsigned)step);
            show(0x1000000, 0);
            LOG("  mode %x\n", (unsigned)attribute(0x101, 1, 2, 0, 0));
            show(0x1000000, 0);
            gcmSetFlipMode(GCM_FLIP_VSYNC);
            LOG("  flip mode by the library\n");
            show(0x1000000, 0);
            gcmSetDisplayBuffer(0, 0x1000000, 7680, 1920, 1080);
            LOG("  buffer by the library\n");
            show(0x1000000, 0);
            LOG("  flip by the library\n");
            show(0, 1);
        }
    }
    LOG("cleaned up\n");
    sysLv2FsClose(out);
    return 0;
}
