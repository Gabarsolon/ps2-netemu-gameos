/* The gamepads. The emulator has its own USB and Bluetooth code for them; here GameOS has the devices, and this file fills
 * the records that the rest of the emulator reads (0xbb5d8, 0xbc838). The emulator's own version of this is 0xbc168. */
#include <io/pad.h>
#include <string.h>
#include <sys/thread.h>
#include <sysutil/sysutil.h>
#include "emu.h"

enum { RECORD = 0xF8, PADS = 7, CONNECTED = 0x6C9, COUNT = 0x6C8 };
/* A record: 0xff, 0x73 or with pressures 0x79, 0x5a, then what a PS2 gamepad answers: buttons (0 is pressed), sticks,
 * pressures. 0x1a: the PS button. 0xcc: 0x7f is free. 0xea, 0xeb: the small motor (0 or 1) and the big one (0 to 255). */
enum { PS_BUTTON = 0x1A, OWNER = 0xCC, MOTORS = 0xEA };
/* The emulator's own menu reads the buttons of the first gamepad from here, 0 is pressed. */
#define MENU_BUTTONS U32(U64(0x74B708) + 0x2B0)
/* The object that points to the records. Its byte 8 tells whether the game wants pressures. */
#define OBJECT 0x2456608u

static u8 records[0x1000] __attribute__((aligned(128)));

static void neutral(u8 *to)
{
    static const u8 rest[9] = {0xFF, 0x73, 0x5A, 0xFF, 0xFF, 0x80, 0x80, 0x80, 0x80};
    memcpy(to, rest, sizeof rest);
    memset(to + sizeof rest, 0, 12);
    if (to == records)
        MENU_BUTTONS = 0xFFFF;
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
    /* The emulator's own menu. GameOS takes all gamepads away once it has seen the PS button, so L3 and R3 do it here. */
    to[PS_BUTTON] = (button[2] & 6) == 6;
    if (to == records)
        MENU_BUTTONS = (u32)now[4] << 8 | now[3];
}

/* Which player a gamepad is. The first one to press a button becomes player 1, whatever number GameOS gave it: webMAN's
 * virtual gamepad stays connected after its use and would keep the first place. */
static s32 player[PADS];

static u32 players(void)
{
    u32 used = 0;
    for (u32 n = 0; n < PADS; n++)
        if (player[n] >= 0)
            used |= 1u << player[n];
    return used;
}

/* The first one always counts as connected, or the emulator stops the game and asks for a pad. */
static void tell_players(void)
{
    u32 used = players() | 1;
    records[CONNECTED] = (u8)used;
    records[COUNT] = (u8)__builtin_popcount(used);
}

/* The original (0xbcb98) swaps the records and then sets the lights of both gamepads through its own USB code, which waits for
 * ever here. The pad's thread does the change, so that nothing is filled in between. */
static volatile u32 swap_wanted;                /* 0x10000 | from << 8 | to */

void pads_swap(u32 from, u32 to)
{
    LOG("  player %u becomes player %u\n", (unsigned)from + 1, (unsigned)to + 1);
    if (from < PADS && to < PADS)
        swap_wanted = 0x10000 | from << 8 | to;
}

static void swap_players(void)
{
    s32 from = swap_wanted >> 8 & 0xFF, to = swap_wanted & 0xFF;
    swap_wanted = 0;
    for (u32 n = 0; n < PADS; n++)
        player[n] = player[n] == from ? to : player[n] == to ? from : player[n];
    neutral(records + from * RECORD);
    neutral(records + to * RECORD);
    tell_players();
}

volatile u32 quit_wanted;                       /* main.c ends the run */
static volatile u32 menu_open;

static void xmb_event(u64 status, u64 value, void *unused)
{
    (void)value, (void)unused;
    LOG("  XMB event %x\n", (unsigned)status);
    /* The PS button. GameOS opens its own menu, but that never reaches the screen, keeps the gamepads, and does not react to
     * another press of the PS button or to circle (measured). So the PS button ends the run. */
    if (status == SYSUTIL_EXIT_GAME || status == SYSUTIL_MENU_OPEN)
        quit_wanted = 1;
    if (status == SYSUTIL_MENU_OPEN || status == SYSUTIL_MENU_CLOSE)
        menu_open = status == SYSUTIL_MENU_OPEN;
}

/* A thread of its own: in the gamepad thread these calls stopped the buttons. */
static void xmb_thread(void *nothing)
{
    (void)nothing;
    LOG("  XMB events: %x\n", (unsigned)cellSysutilRegisterCallback(SYSUTIL_EVENT_SLOT0, (CellSysutilCallback)xmb_event, NULL));
    s32 before = 1;
    for (;; sleep_us(50000)) {
        s32 r = cellSysutilCheckCallback();
        if (r != before)
            LOG("  XMB check: %x\n", (unsigned)r);
        before = r;
    }
}

static void pad_thread(void *nothing)
{
    (void)nothing;
    static padInfo2 info;
    static padData data;
    u32 connected = 0, motors[PADS] = {0};
    u64 held = 0;
    s32 r = ioPadInit(PADS);
    LOG("  pads: %x\n", (unsigned)r);
    for (;; sleep_us(4000)) {
        if (swap_wanted)
            swap_players();
        if (ioPadGetInfo2(&info))
            continue;
        static u32 system_before = 2;           /* test help */
        if (info.info != system_before)
            LOG("  pads: info %x\n", (unsigned)info.info);
        system_before = info.info;
        for (u32 n = 0; n < PADS; n++) {
            u32 here = info.port_status[n] & 1;
            if (here != (connected >> n & 1)) {
                LOG("  pad %u %s\n", (unsigned)n, here ? "connected" : "gone");
                connected ^= 1u << n;
                if (here)
                    ioPadSetPortSetting(n, PAD_SETTINGS_PRESS_ON);
                else if (player[n] >= 0) {
                    neutral(records + player[n] * RECORD);
                    player[n] = -1;
                    tell_players();
                }
            }
            if (!here)
                continue;
            if (player[n] < 0) {
                if (menu_open || ioPadGetData(n, &data) || data.len <= 0 || !(data.button[2] | data.button[3]))
                    continue;
                player[n] = __builtin_ctz(~players());
                motors[n] = 0;
                tell_players();
                LOG("  pad %u is player %d\n", (unsigned)n, (int)player[n] + 1);
                fill(records + player[n] * RECORD, data.button);
                continue;
            }
            u8 *to = records + player[n] * RECORD;
            if (menu_open)
                neutral(to);                    /* the buttons belong to the XMB */
            else if (!ioPadGetData(n, &data) && data.len > 0) {
                static u32 before;              /* test help */
                u32 buttons = (u32)data.button[2] << 16 | data.button[3];
                if (buttons != before)
                    LOG("  pad %u: buttons %x, length %d\n", (unsigned)n, (unsigned)buttons, (int)data.len);
                before = buttons;
                fill(to, data.button);
                /* Select, Start, L1 and R1 for one second: back to the XMB. */
                if (!player[n] && (data.button[2] & 9) == 9 && (data.button[3] & 0xC) == 0xC)
                    held = held ? held : __builtin_ppc_get_timebase();
                else if (!player[n])
                    held = 0;
            }
            if (!player[n] && held && __builtin_ppc_get_timebase() - held > 79800000)
                quit_wanted = 1;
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
        player[n] = -1;
        neutral(records + n * RECORD);
        records[n * RECORD + OWNER] = 0x7F;
    }
    records[CONNECTED] = records[COUNT] = 1;
    U64(OBJECT) = U64(OBJECT + 0x10) = PTR(records);
    sys_ppu_thread_t id;
    sysThreadCreate(&id, pad_thread, NULL, 130, 0x4000, 0, (char *)"pads");
    sysThreadCreate(&id, xmb_thread, NULL, 1000, 0x10000, 0, (char *)"XMB events");
}
