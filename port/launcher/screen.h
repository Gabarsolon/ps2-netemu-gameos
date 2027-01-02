/* The launcher's screen. All positions are on a canvas that is 720 units high and as wide as the TV's shape makes it. */
#include <ppu-types.h>

extern float canvas_width;
int screen_open(void);                          /* 0 when it worked */
void screen_close(void);
void screen_show(void);
void screen_again(void);        /* the next pictures are filled again, although the page is the same */                         /* waits for the picture change; call it in every round */
void screen_clear(u32 top, u32 bottom);         /* a colour run from top to bottom; starts a new page */
/* Writes UTF-8 text with its base line at y. Cuts it with "..." at `most` units. Returns its width. Colours are 0xAARRGGBB. */
float text(float x, float y, float size, u32 colour, float most, const char *s);
float text_width(float size, const char *s);
void box(float x, float y, float w, float h, float radius, u32 colour);
void ring(float x, float y, float radius, float thick, u32 colour);
void cross(float x, float y, float radius, float thick, u32 colour);
