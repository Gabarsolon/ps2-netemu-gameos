/* What the XMB starts: a list with the disc drive and the images on the hard disk. The choice goes into port.disc, then this
 * program starts the port. (The XMB refuses to start the port itself with 80010006, the reason is not known. Another process can.) */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <unistd.h>
#include <io/pad.h>
#include <sys/process.h>
#include <sys/systime.h>
#include <sys/thread.h>
#include <ppu-lv2.h>
#include <sysutil/sysutil.h>
#include "screen.h"
#include "../source/webman.h"

SYS_PROCESS_PARAM(1001, 0x40000);

#define FOLDER "/dev_hdd0/game/TESTHIM01/USRDIR/"
#define PORT FOLDER "PORT.SELF"
#define CHOICE FOLDER "port.disc"
#define OLD_MENU FOLDER "port.menu"             /* the port makes this file when it leaves GameOS's menu open */
#define DISK "/dev_hdd0"
#define IMAGES "/PS2ISO"
#define DRIVE "drive"                           /* instead of a path: the disc drive */

enum { MOST = 500, ROWS = 10, ROW = 46, LEFT = 90, TOP = 148 };
enum { WHITE = 0xFFF4F7FF, DIM = 0xFF8FA0C4, FAINT = 0xFF5B6C94, BAR = 0x3C7FB2FF, EDGE = 0xFF7FB2FF, WARN = 0xFFFFC27A };
enum { PS2_DVD = 0xFF61, PS2_CD = 0xFF60 };

static struct image { char file[256], serial[16]; u64 size; u8 looked; } image[MOST];
static u32 images, chosen, first, disc_type;    /* chosen: 0 is the drive, then the images */
static int port_missing, leave;

static int by_name(const void *a, const void *b)
{
    return strcasecmp(((const struct image *)a)->file, ((const struct image *)b)->file);
}

/* GameOS's own calls: stat() of the SDK fails for files above 4 GB. */
static s64 size_of(const char *path)
{
    sysFSStat s;
    return sysLv2FsStat(path, &s) || (s.st_mode & 0170000) == 0040000 ? -1 : (s64)s.st_size;
}

static void find_images(void)
{
    DIR *folder = opendir(DISK IMAGES);
    struct dirent *e;
    while (folder && images < MOST && (e = readdir(folder))) {
        size_t n = strlen(e->d_name);
        char path[300];
        if (n < 5 || n >= sizeof image->file || e->d_name[0] == '.' || strcasecmp(e->d_name + n - 4, ".iso"))
            continue;
        snprintf(path, sizeof path, DISK IMAGES "/%s", e->d_name);
        s64 size = size_of(path);
        if (size < 0)
            continue;
        strcpy(image[images].file, e->d_name);
        image[images++].size = (u64)size;
    }
    if (folder)
        closedir(folder);
    qsort(image, images, sizeof *image, by_name);
}

static int sector(s32 file, u32 number, char *to)
{
    u64 at = 0, got = 0;
    return !sysLv2FsLSeek64(file, (s64)number * 2048, 0, &at) && !sysLv2FsRead(file, to, 2048, &got) && got == 2048;
}

static u32 little(const char *p) { return (u8)p[0] | (u32)(u8)p[1] << 8 | (u32)(u8)p[2] << 16 | (u32)(u8)p[3] << 24; }

/* The game's number, SLES-12345, from BOOT2 = cdrom0:\SLES_123.45;1 in SYSTEM.CNF. */
static void look_into(struct image *m)
{
    char path[300], data[2049];
    m->looked = 1;
    strcpy(m->serial, "?");
    snprintf(path, sizeof path, DISK IMAGES "/%s", m->file);
    s32 f;
    if (sysLv2FsOpen(path, SYS_O_RDONLY, &f, 0, NULL, 0))
        return;
    if (sector(f, 16, data) && !memcmp(data + 1, "CD001", 5)) {
        u32 folder = little(data + 156 + 2), at = 0;
        if (sector(f, folder, data))
            for (u32 p = 0; p < 2048 - 48 && data[p]; p += (u8)data[p])
                if (!strncasecmp(data + p + 33, "SYSTEM.CNF", 10))
                    at = little(data + p + 2);
        data[2048] = 0;
        if (at && sector(f, at, data)) {
            char *s = strstr(data, "BOOT2"), *end = s ? strchr(s, ';') : NULL;
            if (end) {
                *end = 0;
                for (char *c = s; *c; c++)
                    if (*c == '\\' || *c == ':')
                        s = c + 1;
                u32 n = 0;
                for (; *s && n < 14; s++)
                    if (*s != '.')
                        m->serial[n++] = *s == '_' ? '-' : *s;
                m->serial[n] = 0;
            }
        }
    }
    sysLv2FsClose(f);
}

static void read_choice(void)
{
    char line[300] = "";
    FILE *f = fopen(CHOICE, "r");
    if (!f)
        return;
    fgets(line, sizeof line, f);
    fclose(f);
    line[strcspn(line, "\r\n")] = 0;
    for (u32 i = 0; i < images; i++)
        if (!strncmp(line, IMAGES "/", strlen(IMAGES) + 1) && !strcmp(line + strlen(IMAGES) + 1, image[i].file))
            chosen = i + 1;
}

static int write_choice(void)
{
    FILE *f = fopen(CHOICE, "w");
    if (!f)
        return -1;
    int r = chosen ? fprintf(f, IMAGES "/%s\n", image[chosen - 1].file) : fprintf(f, DRIVE "\n");
    return fclose(f) || r < 0 ? -1 : 0;
}

/* Cobra and HEN know which disc is in the drive. */
static u32 ask_disc_type(void)
{
#ifdef GUI_TEST
    return PS2_DVD;
#else
    u32 real = 0, used = 0, other = 0;
    lv2syscall4(8, 0x7020, (u64)(uintptr_t)&real, (u64)(uintptr_t)&used, (u64)(uintptr_t)&other);
    return used;
#endif
}

static void name_of(const struct image *m, char *to)
{
    strcpy(to, m->file);
    to[strlen(to) - 4] = 0;
}

static void draw(int enter_is_circle, const char *starting)
{
    float right = canvas_width - LEFT;
    char line[300];
    screen_clear(0xFF101C3C, 0xFF05070F);
    text(LEFT, 92, 40, WHITE, 600, "PS2 in GameOS");
    if (starting) {
        text(LEFT, 360, 28, WHITE, right - LEFT, starting);
        text(LEFT, 400, 20, DIM, right - LEFT, "Starting. The screen stays black for some seconds.");
        return;
    }
    box(LEFT, 118, right - LEFT, 1, 0, 0x50FFFFFF);
    if (port_missing) {
        text(LEFT, 220, 26, WARN, right - LEFT, "PORT.SELF is missing.");
        text(LEFT, 262, 20, DIM, right - LEFT, "Make it on a PC with tools/build.py and copy it to");
        text(LEFT, 290, 20, DIM, right - LEFT, FOLDER);
    }
    for (u32 i = first; !port_missing && i <= images && i < first + ROWS; i++) {
        float y = (float)(TOP + (i - first) * ROW), base = y + 31;
        u32 colour = i == chosen ? WHITE : DIM;
        if (i == chosen) {
            box(LEFT - 16, y + 2, right - LEFT + 32, ROW - 4, 8, BAR);
            box(LEFT - 16, y + 10, 4, ROW - 20, 2, EDGE);
        }
        if (!i) {
            const char *state = disc_type == PS2_DVD ? "PS2 DVD" : disc_type == PS2_CD ? "PS2 CD: does not work yet" : "no PS2 disc";
            text(LEFT, base, 24, colour, 400, "Disc drive");
            text(right - text_width(19, state), base, 19, disc_type == PS2_DVD ? colour : FAINT, 400, state);
            continue;
        }
        const struct image *m = &image[i - 1];
        float numbers = canvas_width > 1000 ? 230 : 130;
        name_of(m, line);
        text(LEFT, base, 24, colour, right - LEFT - numbers - 20, line);
        text(right - numbers, base, 19, i == chosen ? WHITE : FAINT, 128, m->serial);
        if (canvas_width > 1000) {
            snprintf(line, sizeof line, "%u.%u GB", (unsigned)(m->size / 1000000000), (unsigned)(m->size / 100000000 % 10));
            text(right - text_width(19, line), base, 19, i == chosen ? WHITE : FAINT, 100, line);
        }
    }
    if (!images && !port_missing)
        text(LEFT, TOP + ROW + 31, 20, FAINT, right - LEFT, "Images of your PS2 discs go into " DISK IMAGES);
    if (images + 1 > ROWS && !port_missing) {   /* where in the list this is */
        float all = ROWS * ROW, part = all * ROWS / (float)(images + 1);
        box(right + 26, TOP, 4, all, 2, 0x28FFFFFF);
        box(right + 26, TOP + (all - part) * (float)first / (float)(images + 1 - ROWS), 4, part, 2, 0x90FFFFFF);
    }
    float x = LEFT + 9;
    for (u32 i = port_missing; i < 2; i++) {
        if ((i == 1) != enter_is_circle)
            ring(x, 651, 8, 2.4f, DIM);
        else
            cross(x, 651, 9, 2.4f, DIM);
        x += 20;
        x += text(x, 658, 20, DIM, 300, i ? "Back to the XMB" : "Start") + 44;
    }
}

enum { UP = 1, DOWN = 2, PAGE_UP = 4, PAGE_DOWN = 8, CROSS = 16, CIRCLE = 32 };

#ifdef GUI_TEST
/* For the PC: the letters of a file are the buttons, one page each. */
static u32 buttons(void)
{
    static FILE *f;
    static int held;
    if (!f && !(f = fopen("/dev_hdd0/game/TESTHIM01/USRDIR/gui.keys", "r"))) {
        leave = 1;
        return 0;
    }
    for (u32 i = first ? first : 1; i <= images && i < first + ROWS; i++)
        if (!image[i - 1].looked)
            return 0;
    held = !held;
    if (!held)
        return 0;
    switch (fgetc(f)) {
    case 'u': return UP;
    case 'd': return DOWN;
    case 'l': return PAGE_UP;
    case 'r': return PAGE_DOWN;
    case 'x': return CROSS;
    case 'o': return CIRCLE;
    default: leave = 1; return 0;
    }
}
#else
static u32 buttons(void)
{
    static u32 down[MAX_PADS];
    static padData data;
    padInfo2 info;
    u32 all = 0;
    if (ioPadGetInfo2(&info) || info.info & 1)  /* the XMB's own menu is open */
        return 0;
    for (u32 n = 0; n < 7; n++) {
        if (!(info.port_status[n] & 1)) {
            down[n] = 0;
            continue;
        }
        if (!ioPadGetData(n, &data) && data.len > 0) {
            u32 a = data.button[2], b = data.button[3], y = data.button[7] & 255;
            down[n] = (a & 0x10 || y < 48 ? UP : 0) | (a & 0x40 || y > 208 ? DOWN : 0) | (a & 0x80 || b & 4 ? PAGE_UP : 0) |
                      (a & 0x20 || b & 8 ? PAGE_DOWN : 0) | (b & 0x40 ? CROSS : 0) | (b & 0x20 ? CIRCLE : 0);
        }
        all |= down[n];
    }
    return all;
}
#endif

static int system_menu;                         /* GameOS's own menu is open */
static u32 closed;                              /* how often it has closed */

static void event(u64 status, u64 unused, void *nothing)
{
    (void)unused;
    (void)nothing;
    if (status == SYSUTIL_MENU_OPEN || status == SYSUTIL_MENU_CLOSE)
        system_menu = status == SYSUTIL_MENU_OPEN;
    closed += status == SYSUTIL_MENU_CLOSE;
    if (status == SYSUTIL_EXIT_GAME)
        leave = 1;
}

#ifndef GUI_TEST
/* Not in the main thread: GameOS only closes its menu while the program goes on showing pictures. */
static void press_ps_button(void *nothing)
{
    (void)nothing;
    webman_page("/pad.ps3?psbtn");
    sysThreadExit(0);
}
#endif

int main(void)
{
    s32 enter = 1;
    if (screen_open())
        return 1;
    cellSysutilRegisterCallback(SYSUTIL_EVENT_SLOT0, (CellSysutilCallback)event, NULL);
    sysUtilGetSystemParamInt(SYSUTIL_SYSTEMPARAM_ID_ENTER_BUTTON_ASSIGN, &enter);
    int enter_is_circle = enter == 0;
    ioPadInit(7);
    int old_menu = !sysLv2FsUnlink(OLD_MENU);
    port_missing = size_of(PORT) < 0;
    find_images();
    read_choice();
    disc_type = ask_disc_type();

    u32 before = ~0u, again = 0, new_page = 1;  /* again: pictures until a held button counts once more */
    for (u32 round = 0; !leave; round++) {
        cellSysutilCheckCallback();
#ifndef GUI_TEST
        /* The PS button opens GameOS's own menu during a game, too. There nobody sees it, but it stays and would cover the list.
         * Only the same button closes it. */
        if (old_menu && !closed && round % 240 == 60 && round < 3600) {
            sys_ppu_thread_t thread;
            sysThreadCreate(&thread, press_ps_button, NULL, 1500, 0x4000, 0, (char *)"PS button");
        }
#endif
        /* GameOS draws its menu into the pictures of this program and leaves them like that. */
        if (system_menu || old_menu || closed) {
            static u32 more = 30;
            screen_again();
            if (closed && !system_menu && !--more)
                old_menu = closed = 0, more = 30;
        }
        u32 now = buttons(), hit = now & ~before, last = images, old = chosen;
        if (now & 15 && now == before && !--again) {
            hit = now & 15;
            again = 4;
        } else if (now != before) {
            again = 24;
        }
        before = now;
        if (hit & UP)
            chosen = chosen ? chosen - 1 : now == hit && again == 24 ? last : 0;
        if (hit & DOWN)
            chosen = chosen < last ? chosen + 1 : again == 24 ? 0 : last;
        if (hit & PAGE_UP)
            chosen = chosen > ROWS ? chosen - ROWS : 0;
        if (hit & PAGE_DOWN)
            chosen = chosen + ROWS < last ? chosen + ROWS : last;
        new_page |= chosen != old;
        if (round % 60 == 59) {
            u32 type = ask_disc_type();
            new_page |= type != disc_type;
            disc_type = type;
        }
        if (hit & (enter_is_circle ? CROSS : CIRCLE))
            break;
        if (hit & (enter_is_circle ? CIRCLE : CROSS) && !port_missing && (chosen || disc_type == PS2_DVD) && !write_choice()) {
            char name[256] = "Disc drive";
            if (chosen)
                name_of(&image[chosen - 1], name);
            draw(enter_is_circle, name);
            screen_show();
            screen_show();
            ioPadEnd();
            screen_close();
#ifndef GUI_TEST
            sysProcessExitSpawn2(PORT, NULL, NULL, 0, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_64K);
#endif
            return 1;
        }
        if (chosen < first)
            first = chosen;
        if (chosen >= first + ROWS)
            first = chosen - ROWS + 1;
        if (!hit)                               /* one file in each round without a button */
            for (u32 i = first ? first : 1; i <= images && i < first + ROWS; i++)
                if (!image[i - 1].looked) {
                    look_into(&image[i - 1]);
                    new_page = 1;
                    break;
                }
        if (new_page)
            draw(enter_is_circle, NULL);
        new_page = 0;
        screen_show();
    }
    ioPadEnd();
    screen_close();
    return 0;
}
