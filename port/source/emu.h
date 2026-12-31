/* Shared by the parts of the port. */
#ifndef EMU_H
#define EMU_H
#include <ppu-types.h>
#include <stdint.h>

#define PTR(p) ((u64)(uintptr_t)(p))
#define U64(a) (*(volatile u64 *)(uintptr_t)(a))
#define U32(a) (*(volatile u32 *)(uintptr_t)(a))
#define U8(a) (*(volatile u8 *)(uintptr_t)(a))

/* Where tools/ps2window.py and tools/spudma.py expect the PS2's memory. */
#define EE_BASE 0x40000000u
#define IOP_BASE 0x80000000u
#define SPU2_BASE 0xA0000000u
#define SOUND_BASE 0xA0400000u
#define GS_BASE 0xB4000000u
#define SPU_LS(n) (0xE0000000u + (n) * 0x100000u)

/* Registers of the emulator at a redirected instruction. trap.S fills it and loads it again afterwards. */
struct frame {
    u64 link_area[0x100 / 8];
    u64 r0, lr, ctr;       /* 0x100 */
    u64 r[32];             /* 0x118: r[n], r[0] and r[1] are unused */
    u64 cr, xer, back;     /* 0x218; back is in the stub, 12 bytes before the original instruction */
};
_Static_assert(__builtin_offsetof(struct frame, cr) == 0x218, "trap.S and struct frame differ");

void LOG(const char *format, ...);
void leave(const char *why) __attribute__((noreturn));
u64 emu(u32 code, u64 a, u64 b, u64 c, u64 d);
#endif
