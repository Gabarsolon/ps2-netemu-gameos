/* The gamepads. The emulator has its own USB and Bluetooth code for them; here GameOS has the devices, and this file fills
 * the records that the rest of the emulator reads (0xbb5d8, 0xbc838). The emulator's own version of this is 0xbc168. */
#include <io/pad.h>
#include <string.h>
#include <sys/thread.h>
#include "emu.h"

enum { RECORD = 0xF8, PADS = 7, CONNECTED = 0x6C9, COUNT = 0x6C8 };
/* A record: 0xff, 0x73 or with pressures 0x79, 0x5a, then what a PS2 gamepad answers: buttons (0 is pressed), sticks,
 * pressures. 0x1a: the PS button. 0xcc: 0x7f is free. 0xea, 0xeb: the small motor (0 or 1) and the big one (0 to 255). */
enum { PS_BUTTON = 0x1A, OWNER = 0xCC, MOTORS = 0xEA };
/* The object that points to the records. Its byte 8 tells whether the game wants pressures. */
#define OBJECT 0x2456608u

static u8 records[0x1000] __attribute__((aligned(128)));

static void neutral(u8 *to)
{
    static const u8 rest[9] = {0xFF, 0x73, 0x5A, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
    memcpy(to, rest, sizeof rest);
    memset(to + sizeof rest, 0, 12);
    to[PS_BUTTON] = 0;
}

static void fill(u8 *to, const u16 *button)
{
    u32 pressures = *(volatile u8 *)(OBJECT + 8) != 0;
    u8 now[21] = {0xFF, pressures ? 0x79 : 0x73, 0x5A, (u8)~button[2], (u8)~button[3]};
    for (u32 i = 0; i < 4; i++)
        now[5 + i] = (u8)button[4 + i];
    for (u32 i = 0; pressures && i < 12; i++)
        now[9 + i] = (u8)button[8 + i];
    memcpy(to, now, sizeof now);
    to[PS_BUTTON] = button[2] >> 8 & 1;
}

static void pad_thread(void *nothing)
{
    (void)nothing;
    static padInfo2 info;
    static padData data;
    u32 connected = 0, motors[PADS] = {0};
    s32 r = ioPadInit(PADS);
    LOG("  pads: %x\n", (unsigned)r);
    for (;; sleep_us(4000)) {
        if (ioPadGetInfo2(&info))
            continue;
        for (u32 n = 0; n < PADS; n++) {
            u8 *to = records + n * RECORD;
            u32 here = info.port_status[n] & 1;
            if (here != (connected >> n & 1)) {
                LOG("  pad %u %s\n", (unsigned)n, here ? "connected" : "gone");
                connected ^= 1u << n;
                neutral(to);
                if (here)
                    ioPadSetPortSetting(n, PAD_SETTINGS_PRESS_ON);
                /* The first one always counts as connected, or the emulator stops the game and asks for a pad. */
                records[CONNECTED] = (u8)(connected | 1);
                records[COUNT] = (u8)__builtin_popcount(connected | 1);
            }
            if (!here)
                continue;
            if (!ioPadGetData(n, &data) && data.len > 0)
                fill(to, data.button);
            u32 want = (u32)to[MOTORS] << 8 | to[MOTORS + 1];
            if (want != motors[n]) {
                padActParam motor = {.small_motor = (u8)(want >> 8), .large_motor = (u8)want};
                ioPadSetActDirect(n, &motor);
                motors[n] = want;
            }
        }
    }
}

void pads_start(void)
{
    for (u32 n = 0; n < PADS; n++) {
        neutral(records + n * RECORD);
        records[n * RECORD + OWNER] = 0x7F;
    }
    records[CONNECTED] = records[COUNT] = 1;
    U64(OBJECT) = U64(OBJECT + 0x10) = PTR(records);
    sys_ppu_thread_t id;
    sysThreadCreate(&id, pad_thread, NULL, 130, 0x4000, 0, (char *)"pads");
}
