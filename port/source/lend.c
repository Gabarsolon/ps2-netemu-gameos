/* Puts the code of lend.S into the kernel of 4.93 CEX. It only changes memory: a restart of the console removes it. */
#include <ppu-lv2.h>
#include "lend.h"

#define KERNEL 0x8000000000000000ULL
#define TOC (KERNEL + 0x34FBB0)
#define HOOK (KERNEL + 0x349D8)
#define HOOK_OLD 0xF821FF517C0802A6ULL      /* stdu r1,-176(r1) ; mflr r0 */
#define REMOVE (KERNEL + 0x38310)
#define REMOVE_OLD 0x4BFFDA047C892378ULL    /* b 0x35d14 ; the next function: mr r9,r4 */
#define CALL 422                            /* a system call that the kernel does not have */
#define CALL_ENTRY (KERNEL + 0x363BE0 + 8 * CALL)
#define CALL_NONE (KERNEL + 0x33EBF0)       /* the descriptor of all calls that it does not have */
#define ALLOCATE (KERNEL + 0x30DAC8)        /* descriptor of the kernel's allocate(size, 7, 0), 0x64824 */
#define ALLOCATE_CODE (KERNEL + 0x64824)

extern const u8 lend_code[], lend_hook[], lend_return[], lend_remove[], lend_end[];
extern const u8 lend_change_code[] __asm__("lend_change_entry");

static u64 block;

static u64 peek(u64 a) { lv2syscall1(6, a); return p1; }
static void poke(u64 a, u64 v) { lv2syscall2(7, a, v); }
static u64 allocate(u64 size) { lv2syscall3(CALL, size, 7, 0); return p1; }
static s32 change(u32 take) { lv2syscall1(CALL, take); return (s32)p1; }

__attribute__((noinline)) static void fill_instruction_cache(void) { __asm__ volatile(".rept 32768\n nop\n .endr"); }

static u32 branch(u64 from, u64 to) { return 0x48000000u | ((u32)(to - from) & 0x3FFFFFCu); }
static int reaches(u64 from, u64 to) { s64 d = (s64)(to - from); return d > -0x2000000 && d < 0x2000000; }

int lend_install(void)
{
    u64 old = peek(HOOK), head = *(const u64 *)lend_code;
    u32 size = (u32)(lend_end - lend_code), hook = (u32)(lend_hook - lend_code), back = (u32)(lend_return - lend_code);
    if (peek(CALL_ENTRY) != CALL_NONE && peek(CALL_ENTRY) >> 32 != KERNEL >> 32)
        return -1;
    if (old != HOOK_OLD) {                                  /* from an earlier run */
        if (old >> 58 != 18 || (u32)old != (u32)HOOK_OLD)
            return -2;
        block = HOOK + (s64)(s32)((u32)(old >> 32) << 6) / 64 - hook;
        if (peek(block) == head) {
            poke(CALL_ENTRY, block + 24);
            return 0;
        }
        if (peek(block) >> 8 != head >> 8)
            return -3;                                      /* not ours. Another version of ours is replaced below */
    } else if (peek(REMOVE) != REMOVE_OLD)
        return -4;
    if (peek(ALLOCATE) != ALLOCATE_CODE || peek(ALLOCATE + 8) != TOC)
        return -4;
    poke(CALL_ENTRY, ALLOCATE);
    block = allocate(size + 128);
    poke(CALL_ENTRY, CALL_NONE);
    block = (block + 127) & ~127ULL;
    if (block >> 32 != KERNEL >> 32 || !reaches(HOOK, block) || !reaches(HOOK, block + size))
        return -5;
    for (u32 i = 0; i < size; i += 8) {
        u64 v = *(const u64 *)(lend_code + i);
        if (i == 24)
            v = block + (u32)(lend_change_code - lend_code);
        if (i == 32)
            v = TOC;
        if ((back & ~7u) == i) {
            u64 b = branch(block + back, HOOK + 4);
            v = back & 4 ? (v & ~0xFFFFFFFFULL) | b : (v & 0xFFFFFFFFULL) | b << 32;
        }
        poke(block + i, v);
    }
    fill_instruction_cache();
    poke(CALL_ENTRY, block + 24);
    poke(REMOVE, (u64)branch(REMOVE, block + (u32)(lend_remove - lend_code)) << 32 | (u32)REMOVE_OLD);
    poke(HOOK, (u64)branch(HOOK, block + hook) << 32 | (u32)HOOK_OLD);      /* one write: the next job comes through here */
    fill_instruction_cache();
    return 0;
}

void lend_remove_call(void)
{
    if (block)
        poke(CALL_ENTRY, CALL_NONE);
}

s32 lend_change(u32 take) { return block ? change(take) : -1; }
u64 lend_count(void) { return block ? peek(block + 16) : 0; }
u64 lend_word(u32 n) { return block ? peek(block + 8 * n) : 0; }
