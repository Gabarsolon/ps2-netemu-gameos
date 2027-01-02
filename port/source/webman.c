/* webMAN runs inside the XMB and can do what a program may not. The SDK's network library is not needed for one short request. */
#include <stdio.h>
#include <stdint.h>
#include <ppu-lv2.h>
#include "webman.h"

#define PTR(p) ((uint64_t)(uintptr_t)(p))

int webman_page(const char *page)
{
    char request[96], answer[512];
    uint32_t length = (uint32_t)snprintf(request, sizeof request, "GET %s HTTP/1.0\r\n\r\n", page);
    struct { uint8_t length, family; uint16_t port; uint32_t address; uint8_t zero[8]; } to = {16, 2, 80, 0x7F000001, {0}};
    struct { int64_t seconds, us; } limit = {4, 0};
    int s, r;
    { lv2syscall3(713, 2, 1, 0); s = (int)p1; }
    if (s < 0)
        return s;
    { lv2syscall5(711, s, 0xFFFF, 0x1006, PTR(&limit), sizeof limit); }    /* time limit for answers */
    { lv2syscall3(702, s, PTR(&to), sizeof to); r = (int)p1; }
    if (r >= 0) {
        { lv2syscall6(710, s, PTR(request), length, 0, 0, 0); r = (int)p1; }
        for (int n = r; n > 0;) {                           /* the call is done when the page ends */
            lv2syscall6(707, s, PTR(answer), sizeof answer, 0, 0, 0);
            n = (int)p1;
        }
    }
    { lv2syscall1(714, s); }
    return r;
}
