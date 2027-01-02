/* The graphics chip. The emulator opens it through the hypervisor (0x1c2e4); here GameOS does that. */
#include <stdio.h>
#include <sys/lv2_syscall.h>
#include <sys/thread.h>
#include "emu.h"

/* What 0x1c2e4 stores for the rest of the emulator. */
#define GRAPHICS 0xB28A30u
enum { CONTEXT = 0x00, MEMORY = 0x50, VIDEO = 0x58, CONTROL = 0x60, DRIVER_INFO = 0x68, REPORTS = 0x70, REPORTS_SIZE = 0x78 };

static u32 handle, context;
static u64 video, control, driver_info, reports;

static s32 device_map(u64 *at, u64 *more) { lv2syscall3(675, PTR(at), PTR(more), 8); return (s32)p1; }
static s32 video_allocate(u32 size) { lv2syscall7(668, PTR(&handle), PTR(&video), size, 0x80000, 0x300000, 15, 8); return (s32)p1; }
#ifdef CONSOLE
/* 2: pages of 64 KiB, for the local stores. 8: handle 0x13378086, labels at 0xf03f000, which is 0x2f000 in the front end's
 * local store. The original's low bits are 0x2f; 4 (handles 0xfeed0003 and 4) and 1 are not known to be needed. */
#define CONTEXT_FLAGS 0x82A
#define context_open() with_small_pages(context_allocate)
#else
#define CONTEXT_FLAGS 0x820
#define context_open() context_allocate()
#endif
static s32 context_allocate(void)
{
    lv2syscall6(670, PTR(&context), PTR(&control), PTR(&driver_info), PTR(&reports), handle, CONTEXT_FLAGS);
    return (s32)p1;
}

/* The chip must have nothing left to do, or closing its context can freeze the console. */
static u64 device;
static void wait_idle(void)
{
    u32 still = 0, ms = 0;
    for (u32 old = 0; still < 200 && ms < 3000; ms += 10) {
        if (ms > 500)
            U32((u32)device + 0x30) = 1;    /* lets a flip through that waits for the kernel, see display_flip */
        u32 put = U32((u32)control + 0x40), get = U32((u32)control + 0x44);
        still = get == put && get == old ? still + 10 : 0;
        old = get;
        sleep_us(10000);
    }
    LOG("graphics %s after %u ms, put %x, get %x, ref %x\n", still < 200 ? "STILL BUSY" : "idle", (unsigned)ms,
        (unsigned)U32((u32)control + 0x40), (unsigned)U32((u32)control + 0x44), (unsigned)U32((u32)control + 0x48));
}

/* What the chip was given to see, so that it can be taken back before the memory goes. */
static struct { u32 io, size; } mapped[24];
static u32 maps;

static void take_back(void)
{
    u32 failed = 0;
    for (u32 i = 0; i < maps; i++) {
        lv2syscall3(673, context, mapped[i].io, mapped[i].size);
        if (p1)
            LOG("  graphics keeps %x: %x\n", (unsigned)mapped[i].io, (unsigned)p1);
        failed += p1 != 0;
    }
    LOG("graphics gives back %u of %u ranges\n", (unsigned)(maps - failed), (unsigned)maps);
    maps = 0;
}

s32 graphics_close(void)
{
    if (!context)
        return 0;
    wait_idle();
    take_back();
    lv2syscall1(671, context);
    return (s32)p1;
}

/* Must run while exactly one 256 MiB address range is meant for it: see map_memory. */
void graphics_open(void)
{
    u64 more = 0;
    s32 r = device_map(&device, &more);
    LOG("graphics device: %x at %x\n", (unsigned)r, (unsigned)device);
    r = video_allocate(0xF800000);
    LOG("video memory: %x at %x\n", (unsigned)r, (unsigned)video);
    if (r)
        leave("no video memory");
    r = context_open();
    LOG("graphics context: %x, control %x, driver %x, reports %x\n", (unsigned)r, (unsigned)control, (unsigned)driver_info,
        (unsigned)reports);
    if (r)
        leave("no graphics context");
}

/* The emulator builds the addresses of the control registers and reports with "oris rX,rX,high half", at 0x285890
 * with "addis", which takes the same half as long as the low half stays below 0x8000. */
static void set_high_half(u32 at, u64 address)
{
    U32(at) = (U32(at) & 0xFFFF0000u) | (u32)(address >> 16 & 0xFFFF);
    __asm__ volatile("dcbst 0,%0; sync; icbi 0,%0; isync" : : "b"(at));
}

u32 context_number(void)
{
    return context;
}

u32 graphics_control(void)
{
    return (u32)control;
}

u32 graphics_driver_page(void)
{
    return (u32)driver_info;
}

void graphics_connect(void)
{
    static const u32 uses_control[] = {0x1B500, 0x1B5F0, 0x1BEE4, 0x1BEE8, 0x285884, 0x285F78}, uses_reports[] = {0x1157BC, 0x285890};
    for (u32 i = 0; i < sizeof uses_control / 4; i++)
        set_high_half(uses_control[i], control);
    for (u32 i = 0; i < sizeof uses_reports / 4; i++)
        set_high_half(uses_reports[i], reports);
    U32(GRAPHICS + CONTEXT) = context;
    U32(GRAPHICS + MEMORY) = handle;
    U64(GRAPHICS + VIDEO) = video;
    U64(GRAPHICS + CONTROL) = control;
    U64(GRAPHICS + DRIVER_INFO) = driver_info;
    U64(GRAPHICS + REPORTS) = reports;
    U64(GRAPHICS + REPORTS_SIZE) = 0x10000;
    LOG("  graphics driver version %x\n", (unsigned)U32((u32)driver_info));
}

/* LV1 225 and LV2 674 have the same operations. */
static s32 attribute(u32 what, u64 a, u64 b, u64 c, u64 d) { lv2syscall6(674, context, what, a, b, c, d); return (s32)p1; }
s32 graphics_attribute(u32 what, u64 a, u64 b, u64 c, u64 d)
{
    s32 r = attribute(what, a, b, c, d);
    LOG("    graphics attribute %x(%x %x%08x %x%08x %x): %x\n", (unsigned)what, (unsigned)a, (unsigned)(b >> 32), (unsigned)b,
        (unsigned)(c >> 32), (unsigned)c, (unsigned)d, (unsigned)r);
    return r;
}

static s32 map(u32 io, u32 address, u32 size, u64 flags) { lv2syscall5(672, context, io, address, size, flags); return (s32)p1; }
s32 graphics_map_once(u32 io, u32 address, u32 size)
{
    s32 r = map(io, address, size, 0xE000000000000800ull);
    if (r)
        LOG("  graphics cannot see %x: %x\n", (unsigned)address, (unsigned)r);
    return r;
}
void graphics_unmap_once(u32 io, u32 size) { lv2syscall3(673, context, io, size); }
s32 graphics_map(u32 io, u32 address, u32 size, u64 flags)
{
    s32 r;
#ifdef CONSOLE
    if (address >= SPU_LS(0) && address < SPU_LS(SPARE_SPU + 1))
        r = map_local_store(context, io, address, size, flags);
    else
#endif
        r = map(io, address, size, flags);
    if (!r && maps < sizeof mapped / sizeof *mapped)
        mapped[maps].io = io, mapped[maps++].size = size;
    LOG("    graphics sees %x (%x bytes) at %x: %x\n", (unsigned)address, (unsigned)size, (unsigned)io, (unsigned)r);
    return r;
}

int graphics_busy(void) { return U32((u32)control + 0x40) != U32((u32)control + 0x44); }

/* Says now and then what the graphics chip is at, for as long as something waits for it. */
static void watch(void *unused)
{
    (void)unused;
    for (u32 n = 0; n < 15; n++) {
        char line[200];
        s32 used;
        sleep_us(3000000);
        u32 put = U32((u32)control + 0x40), get = U32((u32)control + 0x44);
        used = snprintf(line, sizeof line, "    [graphics: put %x, get %x, ref %x", (unsigned)put, (unsigned)get, (unsigned)U32((u32)control + 0x48));
        for (u32 i = 0; get >= 0x4000000 && get < 0x5700000 && i < 8; i++)
            used += snprintf(line + used, sizeof line - used, " %08x", (unsigned)U32(get + 0xB0000000u + i * 4));
        LOG("%s]\n", line);
    }
    sysThreadExit(0);
}

void graphics_watch(void)
{
    sys_ppu_thread_t id;
    sysThreadCreate(&id, watch, NULL, 100, 0x4000, 0, (char *)"graphics watch");
}
