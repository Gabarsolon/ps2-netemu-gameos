/* Draws pages in main memory with the console's own fonts and copies them to the screen. */
#include <math.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <rsx/rsx.h>
#include <sysutil/video.h>
#include "screen.h"

enum { BUFFERS = 2, HOST = 0x100000 };
#define FONTS "/dev_flash/data/font/"
static const char *const font_file[] = {FONTS "SCE-PS3-RD-R-LATIN.TTF", FONTS "SCE-PS3-RD-R-LATIN2.TTF", FONTS "SCE-PS3-NR-R-JPN.TTF"};
enum { FACES = sizeof font_file / sizeof *font_file };

float canvas_width = 1280;
static u32 width, height, *page;
static float sx, sy;                            /* pixels per unit */
static FT_Library library;
static FT_Face face[FACES];
static u32 changed;                             /* how many buffers still show an older page */

static int page_open(u32 w, u32 h, int wide)
{
    width = w;
    height = h;
    canvas_width = wide ? 1280 : 960;
    sx = (float)w / canvas_width;
    sy = (float)h / 720;
    page = malloc((size_t)w * h * 4);
    if (!page || FT_Init_FreeType(&library))
        return -1;
    for (u32 i = 0; i < FACES; i++)
        if (FT_New_Face(library, font_file[i], 0, &face[i]))
            face[i] = NULL;
    return face[0] ? 0 : -1;
}

#ifdef GUI_TEST
/* For the PC: no screen, the pages go into files. */
int screen_open(void)
{
    int w = 1280, h = 720, wide = 1;
    FILE *f = fopen("/dev_hdd0/game/TESTHIM01/USRDIR/gui.size", "r");
    if (f) {
        fscanf(f, "%d %d %d", &w, &h, &wide);
        fclose(f);
    }
    return page_open((u32)w, (u32)h, wide);
}

void screen_show(void)
{
    static int number;
    char name[64];
    if (!changed)
        return;
    changed = 0;
    snprintf(name, sizeof name, "/dev_hdd0/tmp/gui_%ux%u_%02d.raw", (unsigned)width, (unsigned)height, number++);
    FILE *f = fopen(name, "w");
    if (f) {
        fwrite(page, 4, (size_t)width * height, f);
        fclose(f);
    }
}

void screen_again(void) {}
void screen_close(void) {}
#else
static gcmContextData *context;
static void *host;
static u32 *buffer[BUFFERS], back;

/* Without a screen there is only a file to say why. */
static void note(const char *how, const char *what, s32 a, s32 b)
{
    FILE *f = fopen("/dev_hdd0/tmp/menu.log", how);
    if (f) {
        fprintf(f, "%s: %x %x\n", what, (unsigned)a, (unsigned)b);
        fclose(f);
    }
}

static int fail(const char *what, s32 r)
{
    note("a", "no screen", r, 0);
    note("a", what, r, 0);
    return -1;
}

int screen_open(void)
{
    videoState state;
    videoResolution size;
    videoConfiguration set;
    s32 r;
    note("w", "the list starts", 0, 0);
    host = memalign(HOST, HOST);
    if (!host || (r = rsxInit(&context, 0x10000, HOST, host)) || !context)
        return fail("rsxInit", host ? r : -1);
    for (u32 i = 0; (r = videoGetState(0, 0, &state)) || state.state; i++) {        /* the output may still be busy */
        if (i == 300)
            return fail("videoGetState", r ? r : state.state);
        usleep(10000);
    }
    if ((r = videoGetResolution(state.displayMode.resolution, &size)))
        return fail("videoGetResolution", r);
    note("a", "TV: resolution, aspect", state.displayMode.resolution, state.displayMode.aspect);
    note("a", "TV: lines or fields, rates", state.displayMode.scanMode, state.displayMode.refreshRates);
    note("a", "picture", size.width, size.height);
    memset(&set, 0, sizeof set);
    set.resolution = state.displayMode.resolution;
    set.format = VIDEO_BUFFER_FORMAT_XRGB;
    set.pitch = size.width * 4;
    set.aspect = state.displayMode.aspect;
    if ((r = videoConfigure(0, &set, NULL, 0)) || (r = videoGetState(0, 0, &state)))
        return fail("videoConfigure", r);
    gcmSetFlipMode(GCM_FLIP_VSYNC);
    for (u32 i = 0; i < BUFFERS; i++) {
        u32 offset;
        buffer[i] = rsxMemalign(64, size.width * size.height * 4);
        if (!buffer[i] || rsxAddressToOffset(buffer[i], &offset) ||
            gcmSetDisplayBuffer(i, offset, size.width * 4, size.width, size.height))
            return fail("display buffer", (s32)i);
    }
    gcmResetFlipStatus();
    r = page_open(size.width, size.height, state.displayMode.aspect != VIDEO_ASPECT_4_3);
    note("a", "fonts", r, 0);
    return r ? fail("page", r) : 0;
}

void screen_again(void) { changed = BUFFERS; }

/* The screen changes in every round, even to the same page: GameOS draws its own menu only on top of a running program. */
void screen_show(void)
{
    if (changed) {
        memcpy(buffer[back], page, (size_t)width * height * 4);
        changed--;
    }
    gcmResetFlipStatus();
    if (gcmSetFlip(context, back))
        return;
    rsxFlushBuffer(context);
    gcmSetWaitFlip(context);
    for (u32 i = 0; i < 500 && gcmGetFlipStatus(); i++)
        usleep(200);
    static u32 pictures;
    if (++pictures == 1 || pictures == 300)
        note("a", "pictures shown, last one still waits", (s32)pictures, (s32)gcmGetFlipStatus());
    back = (back + 1) % BUFFERS;
}

void screen_close(void)
{
    note("a", "the list ends", 0, 0);
    gcmSetWaitFlip(context);
    rsxFinish(context, 1);
}
#endif

static void mix(s32 x, s32 y, u32 colour, u32 part)     /* part: 0 to 255 of the colour's own alpha */
{
    if (x < 0 || y < 0 || x >= (s32)width || y >= (s32)height)
        return;
    u32 *to = page + (size_t)y * width + x, old = *to, a = part * (colour >> 24) / 255, r = 0;
    for (u32 i = 0; i < 24; i += 8)
        r |= (((old >> i & 255) * (255 - a) + (colour >> i & 255) * a + 127) / 255) << i;
    *to = r;
}

void screen_clear(u32 top, u32 bottom)
{
    static u32 *kept, colours[2];               /* the last empty page */
    size_t size = (size_t)width * height * 4;
    changed = BUFFERS;
    if (kept && colours[0] == top && colours[1] == bottom) {
        memcpy(page, kept, size);
        return;
    }
    for (u32 y = 0; y < height; y++) {
        for (u32 x = 0; x < 4; x++) {           /* a 4 by 4 pattern hides the steps of the run */
            static const u8 order[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
            u32 c = 0;
            for (u32 i = 0; i < 24; i += 8) {
                u32 a = top >> i & 255, b = bottom >> i & 255;
                c |= (((a * (height - y) + b * y) * 16 / height + order[y & 3][x]) >> 4) << i;
            }
            page[(size_t)y * width + x] = c;
        }
        for (u32 x = 4; x < width; x++)
            page[(size_t)y * width + x] = page[(size_t)y * width + (x & 3)];
    }
    if (!kept)
        kept = malloc(size);
    if (kept)
        memcpy(kept, page, size);
    colours[0] = top;
    colours[1] = bottom;
}

static u32 next_character(const char **s)
{
    const u8 *p = (const u8 *)*s;
    u32 c = *p++, more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more)
        c &= 0x3F >> more;
    for (; more && (*p & 0xC0) == 0x80; more--)
        c = c << 6 | (*p++ & 0x3F);
    *s = (const char *)p;
    return c;
}

/* Every character in every size is rendered only once. */
struct glyph { u32 c, size; s32 left, top; u32 w, h; float far; u8 *bits; };        /* far: to the next character, in pixels */
enum { GLYPHS = 1021 };

static const struct glyph *glyph_of(u32 c, float size)
{
    static struct glyph known[GLYPHS], none;
    static u32 count;
    u32 wanted = (u32)(size * 64), at = (c * 31 + wanted) % GLYPHS;
    for (; known[at].size; at = (at + 1) % GLYPHS)
        if (known[at].c == c && known[at].size == wanted)
            return &known[at];
    if (count > GLYPHS * 3 / 4) {
        for (u32 i = 0; i < GLYPHS; i++)
            free(known[i].bits);
        memset(known, 0, sizeof known);
        count = 0;
    }
    for (u32 i = 0; i < FACES; i++) {
        u32 index = face[i] ? FT_Get_Char_Index(face[i], c) : 0;
        if (!index && (i + 1 < FACES || !face[i]))
            continue;
        FT_Set_Char_Size(face[i], (FT_F26Dot6)(size * sx * 64), (FT_F26Dot6)(size * sy * 64), 72, 72);
        if (FT_Load_Glyph(face[i], index, FT_LOAD_NO_HINTING | FT_LOAD_RENDER))
            break;
        FT_GlyphSlot slot = face[i]->glyph;
        struct glyph g = {c, wanted, slot->bitmap_left, slot->bitmap_top, slot->bitmap.width, slot->bitmap.rows,
                          (float)slot->linearHoriAdvance / 65536, malloc((size_t)slot->bitmap.width * slot->bitmap.rows + 1)};
        if (!g.bits)
            break;
        for (u32 row = 0; row < g.h; row++)
            memcpy(g.bits + row * g.w, slot->bitmap.buffer + (s32)row * slot->bitmap.pitch, g.w);
        known[at] = g;
        count++;
        return &known[at];
    }
    return &none;
}

/* Draws one character, or only measures it with colour 0. Returns how far it goes, in pixels. */
static float character(float x, float y, float size, u32 colour, u32 c)
{
    const struct glyph *g = glyph_of(c, size);
    s32 left = (s32)lroundf(x) + g->left, top = (s32)lroundf(y) - g->top;
    for (u32 row = 0; colour && row < g->h; row++)
        for (u32 column = 0; column < g->w; column++)
            if (g->bits[row * g->w + column])
                mix(left + (s32)column, top + (s32)row, colour, g->bits[row * g->w + column]);
    return g->far;
}

float text_width(float size, const char *s)
{
    float w = 0;
    while (*s)
        w += character(0, 0, size, 0, next_character(&s));
    return w / sx;
}

float text(float x, float y, float size, u32 colour, float most, const char *s)
{
    float at = x * sx, end = (x + most) * sx;
    int cut = text_width(size, s) > most;
    if (cut)
        end -= text_width(size, "...") * sx;
    while (*s) {
        u32 c = next_character(&s);
        if (cut && at + character(0, 0, size, 0, c) > end) {
            for (u32 i = 0; i < 3; i++)
                at += character(at, y * sy, size, colour, '.');
            break;
        }
        at += character(at, y * sy, size, colour, c);
    }
    return at / sx - x;
}

/* Paints where distance() is below 0, with soft edges. The distance is in units. */
static void paint(float x, float y, float w, float h, u32 colour, float (*distance)(float, float, const float *), const float *more)
{
    for (s32 py = (s32)((y - 1) * sy); py <= (s32)((y + h + 1) * sy); py++)
        for (s32 px = (s32)((x - 1) * sx); px <= (s32)((x + w + 1) * sx); px++) {
            float part = .5f - distance(((float)px + .5f) / sx, ((float)py + .5f) / sy, more) * sy;
            if (part > 0)
                mix(px, py, colour, part >= 1 ? 255 : (u32)(part * 255));
        }
}

static float box_distance(float x, float y, const float *m)     /* middle, half the size, radius */
{
    float dx = fabsf(x - m[0]) - m[2] + m[4], dy = fabsf(y - m[1]) - m[3] + m[4];
    float out = sqrtf((dx > 0 ? dx * dx : 0) + (dy > 0 ? dy * dy : 0)), in = dx > dy ? dx : dy;
    return out + (in < 0 ? in : 0) - m[4];
}

void box(float x, float y, float w, float h, float radius, u32 colour)
{
    paint(x, y, w, h, colour, box_distance, (const float[]){x + w / 2, y + h / 2, w / 2, h / 2, radius});
}

static float ring_distance(float x, float y, const float *m)
{
    return fabsf(sqrtf((x - m[0]) * (x - m[0]) + (y - m[1]) * (y - m[1])) - m[2]) - m[3] / 2;
}

void ring(float x, float y, float radius, float thick, u32 colour)
{
    float r = radius + thick;
    paint(x - r, y - r, 2 * r, 2 * r, colour, ring_distance, (const float[]){x, y, radius, thick});
}

static float cross_distance(float x, float y, const float *m)
{
    float dx = fabsf(x - m[0]), dy = fabsf(y - m[1]), along = (dx + dy) / 2;
    if (along > m[2])
        along = m[2];
    return sqrtf((dx - along) * (dx - along) + (dy - along) * (dy - along)) - m[3] / 2;
}

void cross(float x, float y, float radius, float thick, u32 colour)
{
    float r = radius + thick;
    paint(x - r, y - r, 2 * r, 2 * r, colour, cross_distance, (const float[]){x, y, radius * .75f, thick});
}
