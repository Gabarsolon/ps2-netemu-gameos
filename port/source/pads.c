/* The gamepads. The emulator has its own USB and Bluetooth code for them; here GameOS has the devices, and this file fills
 * the records that the rest of the emulator reads (0xbb5d8, 0xbc838). The emulator's own version of this is 0xbc168. */
#include <io/pad.h>
#include <stdio.h>
#include <string.h>
#include <sys/lv2_syscall.h>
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
volatile u32 system_menu;                       /* GameOS's own menu is open behind the game */

static void xmb_event(u64 status, u64 value, void *unused)
{
    (void)value, (void)unused;
    LOG("  XMB event %x\n", (unsigned)status);
    if (status == SYSUTIL_EXIT_GAME)
        quit_wanted = 1;
    if (status == SYSUTIL_MENU_OPEN || status == SYSUTIL_MENU_CLOSE)
        system_menu = menu_open = status == SYSUTIL_MENU_OPEN;
}

/* A thread of its own: in the gamepad thread these calls stopped the buttons. */
/* The PS button opens the emulator's menu. ioPadGetData does not show this button of a real gamepad, so the port reads the
 * kernel's own report (call 502 with 0x82): the same 16 bit values, with the PS button as 0x100 in the third one. A report is new
 * only once, no matter who reads it, so nothing else here may ask for the data. */
enum { PS_BIT = 0x100, REPORT = 0x80 };
static volatile s32 report_handle[PADS];        /* 0: not open yet, -1: no reports */
static volatile u32 reports_end;
static u64 menu_until;                          /* the emulator sees its PS button as pressed until then */
static u32 menu_player;
static volatile u32 intercepted;                /* GameOS keeps the gamepads for its own menu */

/* The buttons of a gamepad as ioPadGetData gives them. False when there is nothing new. */
static int read_pad(u32 n, u16 *button)
{
    if (reports_end)
        return 0;
    if (!report_handle[n]) {
        u32 handle = 0;
        { lv2syscall3(500, 1, n, PTR(&handle)); report_handle[n] = (s32)p1 ? -1 : (s32)handle; }
        LOG("  pad %u: report %x\n", (unsigned)n, (unsigned)report_handle[n]);
    }
    if (report_handle[n] > 0) {
        lv2syscall4(502, report_handle[n], 0x82, PTR(button), REPORT);
        return (s32)p1 >= 16;
    }
    static padData data;
    if (ioPadGetData(n, &data) || data.len <= 0)
        return 0;
    memcpy(button, data.button, REPORT);
    return 1;
}

/* The kernel has room for 64 open gamepads in all. */
void pads_stop(void)
{
    reports_end = 1;
    sleep_us(20000);
    for (u32 n = 0; n < PADS; n++)
        if (report_handle[n] > 0) { lv2syscall1(501, report_handle[n]); }
}

/* GameOS opens its own menu, too, and keeps the gamepads for it, but that menu never reaches the screen and does not close again
 * (measured). The reports go on. The rest, such as the motors, comes back with call 509, which only the XMB may make, so webMAN
 * makes it. */
static void ps_button_thread(void *nothing)
{
    (void)nothing;
    char page[48];
    for (;; sleep_us(20000)) {
        if (!menu_open)
            continue;
        menu_open = 0;
        snprintf(page, sizeof page, "/syscall.ps3?509|0x%x", (unsigned)gamepad_master());
        for (u32 i = 0; i < 300 && intercepted; i++) {
            if (i % 100 == 10)
                ask_webman(page);
            sleep_us(10000);
        }
        LOG("  PS button: gamepads %s\n", intercepted ? "do not come back" : "are back");
    }
}

/* For the end of a run: GameOS's menu would lie over the next program. The same button closes it. */
void close_system_menu(void)
{
    for (u32 tries = 0; system_menu && tries < 3; tries++) {
        ask_webman("/pad.ps3?psbtn");
        for (u32 ms = 0; system_menu && ms < 1500; ms += 10)
            sleep_us(10000);
    }
}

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
    static u16 button[REPORT / 2];
    u32 connected = 0, ps_down = 0, motors[PADS] = {0};
    u64 held = 0;
    s32 r = ioPadInit(PADS);
    LOG("  pads: %x\n", (unsigned)r);
    for (;; sleep_us(4000)) {
        if (swap_wanted)
            swap_players();
        if (ioPadGetInfo2(&info))
            continue;
        intercepted = info.info & 1;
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
            int news = read_pad(n, button);
            if (player[n] < 0) {
                if (!news || !(button[2] | button[3]))
                    continue;
                player[n] = __builtin_ctz(~players());
                motors[n] = 0;
                tell_players();
                LOG("  pad %u is player %d\n", (unsigned)n, (int)player[n] + 1);
            }
            u8 *to = records + player[n] * RECORD;
            if (news) {
                static u32 before;              /* test help */
                u32 buttons = (u32)button[2] << 16 | button[3];
                if (buttons != before)
                    LOG("  pad %u: buttons %x\n", (unsigned)n, (unsigned)buttons);
                before = buttons;
                fill(to, button);
                if (button[2] & PS_BIT)
                    ps_down |= 1u << n;
                else if (ps_down >> n & 1) {    /* GameOS reacts when it is released, too */
                    ps_down &= ~(1u << n);
                    menu_player = (u32)player[n];
                    menu_until = __builtin_ppc_get_timebase() + 79800000 / 5;
                }
                /* Select, Start, L1 and R1 for one second: back to the list of games. */
                if (!player[n] && (button[2] & 9) == 9 && (button[3] & 0xC) == 0xC)
                    held = held ? held : __builtin_ppc_get_timebase();
                else if (!player[n])
                    held = 0;
            }
            if (!player[n] && held && __builtin_ppc_get_timebase() - held > 79800000)
                quit_wanted = 2;
            u32 want = (u32)to[MOTORS] << 8 | to[MOTORS + 1];
            if (want != motors[n]) {
                padActParam motor = {.small_motor = (u8)(want >> 8), .large_motor = (u8)want};
                ioPadSetActDirect(n, &motor);
                motors[n] = want;
            }
        }
        static u32 pressed;
        if (__builtin_ppc_get_timebase() < menu_until)
            pressed = records[menu_player * RECORD + PS_BUTTON] = 1;
        else if (pressed)
            pressed = records[menu_player * RECORD + PS_BUTTON] = 0;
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
    sysThreadCreate(&id, ps_button_thread, NULL, 1000, 0x4000, 0, (char *)"PS button");
    sysThreadCreate(&id, xmb_thread, NULL, 1000, 0x10000, 0, (char *)"XMB events");
}
