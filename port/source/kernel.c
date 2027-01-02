/* What GameOS has no call for. Needs LV2 4.93 CEX with Cobra: call 6 reads and 7 writes kernel memory, 10 calls the
 * hypervisor. test5_rawspu6 shows that both parts work on the console. Not compiled for RPCS3, which has none of it. */
#ifdef CONSOLE
#include <sys/lv2_syscall.h>
#include "emu.h"

#define KERNEL 0x8000000000000000ULL
#define FLAGS (KERNEL + 0xEBD88)            /* call 670: rlwinm r27,r4,0,20,27 ; mr r28,r3 */
#define FLAGS_OLD 0x549B05367C7C1B78ULL
#define FLAGS_NEW 0x549B053E7C7C1B78ULL     /* rlwinm r27,r4,0,20,31: lets the flag for 64 KiB pages through */
#define RAW_TABLE (KERNEL + 0x349010)

#define LINE_RECORDS (KERNEL + 0x34FBB0 - 32376)  /* -> the records of the two hardware threads */
static u64 peek(u64 a) { lv2syscall1(6, a); return p1; }

/* HEN's call 7 leaves the area alone that the hypervisor checks, without an error. Its call 8 has a write without that limit
 * (0x7003), for a change that is taken back right away (read in HEN's source, not tried). */
static void poke(u64 a, u64 v)
{
    u64 hen;
    { lv2syscall2(7, a, v); }
    if (peek(a) == v)
        return;
    { lv2syscall1(8, 0x1337); hen = p1; }
    if (hen == 0x1337) { lv2syscall3(8, 0x7003, a, v); }
}

/* Runs 128 KiB of code, so that no old kernel instruction stays in the instruction cache. */
__attribute__((noinline)) static void fill_instruction_cache(void) { __asm__ volatile(".rept 32768\n nop\n .endr"); }

/* Runs open() while call 670 accepts the page size flag. The kernel is as before when this returns. */
s32 with_small_pages(s32 (*open)(void))
{
    if (peek(FLAGS) != FLAGS_OLD)
        leave("not the kernel this was made for");
    LOG("  kernel: let the page size flag through\n");
    sleep_us(3000000);                      /* test help: time to read the log before a freeze */
    poke(FLAGS, FLAGS_NEW);
    fill_instruction_cache();
    s32 r = open();
    poke(FLAGS, FLAGS_OLD);
    fill_instruction_cache();
    LOG("  kernel: %s\n", peek(FLAGS) == FLAGS_OLD ? "as before" : "NOT RESTORED");
    return r;
}

/* The seventh SPU. The kernel counts 6 normal ones and 1 extra, and gives out the extra one only to a program that wants 7 normal
 * ones and no raw ones (read: 0x4ade0, 0x38328). So the port asks for 7 normal ones, counts the extra one as normal and then asks
 * for 7 with 5 raw ones. At the end it goes back, or GameOS would miss it. Words of the record: normal, extra, in use, raw. */
#define SPU_RECORD (KERNEL + 0x3490A8)
#define SIX_AND_ONE 0x0000000600000001ULL
#define SEVEN 0x0000000700000000ULL
int seventh_spu;                            /* the port has it */

static s32 want_spus(u32 all, u32 raw) { lv2syscall2(169, all, raw); return (s32)p1; }

static void log_spus(u64 record, const char *when, s32 r)
{
    LOG("  SPUs %s: %x; %llx %llx %llx\n", when, (unsigned)r, (unsigned long long)peek(record), (unsigned long long)peek(record + 8),
        (unsigned long long)peek(record + 16));
}

void take_spus(u32 raw)
{
    u64 record = peek(SPU_RECORD), counts = record >> 60 == 8 ? peek(record) : 0;
    s32 r = -1;
    if (counts == SIX_AND_ONE || counts == SEVEN) {
        log_spus(record, "before", 0);
        r = want_spus(7, 0);
        log_spus(record, "7 normal", r);
        if (!r) {
            poke(record, SEVEN);
            r = want_spus(7, raw);
            log_spus(record, "7 with raw", r);
            if (r) {
                poke(record, SIX_AND_ONE);
                log_spus(record, "back", want_spus(6, 0));
            }
        }
    }
    seventh_spu = !r;
    if (r)
        LOG("  6 SPUs: %x\n", (unsigned)want_spus(6, raw));
}

/* After the SPU threads are gone: takes SPU 6 out of the scheduler. The number of raw SPUs stays as it is, like after every run
 * with 6. */
void give_spus_back(void)
{
    u64 record = peek(SPU_RECORD);
    if (!seventh_spu)
        return;
    log_spus(record, "at the end", 0);
    poke(record, SIX_AND_ONE);
    s32 r = want_spus(6, (u32)peek(record + 8));
    if (r)
        poke(record, SEVEN);
    log_spus(record, "6 again", r);
    seventh_spu = 0;
}

/* Shows part of the local store of a raw SPU to the graphics chip. */
s32 map_local_store(u32 context, u32 io, u32 address, u32 size, u64 flags)
{
    u32 n = (address - SPU_LS(0)) >> 20, offset = address & 0xFFFFF;
    u64 table = peek(RAW_TABLE), raw, spu, real;
    if (n >= RAW_SPUS || offset + size > 0x40000 || table >> 28 != KERNEL >> 28)
        return -1;
    raw = peek(table + 0x21D8 + 8 * n);
    if (raw >> 60 != 8 || raw & 7)
        return -1;
    spu = peek(raw);
    if (spu >> 60 != 8 || spu & 7)
        return -1;
    real = peek(spu + 0x58);
    if (!real || real & 0x3FFFF)
        return -1;
    lv2syscall8(10, context, io, real + offset, size, flags, 0, 0, 221);
    return (s32)p1;
}
#endif

/* Test help: copies the kernel's object of a thread, which it does not clear when the thread ends. At 152: the registers
 * of the thread, as call 58 gives them. */
#define THREAD_TABLE (KERNEL + 0x37DE28)
#define THREAD_SIZE 1536
int thread_object(u32 thread, u64 *to)
{
    u64 table = peek(THREAD_TABLE), object;
    if (table >> 60 != 8 || (object = peek(table + 24)) >> 60 != 8)
        return -1;
    object += (thread & 0xFFFF) * THREAD_SIZE;
    for (u32 i = 0; i < THREAD_SIZE / 8; i++)
        to[i] = peek(object + 8 * i);
    return 0;
}

/* Hypervisor call 97 sets a bit of the main processor (HID1, 0x00080000 << 32): vector instructions then count like an SPU
 * and the PS2. A result that is too large becomes 0x7fffffff, and there is no infinity and no NaN. The emulator turns this on
 * at its start (0x18f08) and its generated code relies on it. It is one setting for all of GameOS, so it goes off at the end. */
void vector_mode(int like_ps2)
{
    lv2syscall8(10, like_ps2 != 0, 0, 0, 0, 0, 0, 0, 97);
    LOG("vector mode %d: %llx\n", like_ps2, (unsigned long long)p1);
}

/* The process that can take the gamepads away from the others: the XMB. First word behind the lock of the kernel's gamepad
 * manager, as call 511 sets it. */
#define PAD_MANAGER (KERNEL + 0x34B708)
u32 gamepad_master(void)
{
    u64 at = peek(PAD_MANAGER);
    if (at >> 60 != 8 || (at = peek(at)) >> 60 != 8)
        return 0;
    return (u32)(peek(at + 8) >> 32);
}

/* True when the next interrupt line gets a dead number: the lowest free one, still marked as in service since a program that ended
 * inside its handler (see interrupt_entry in sched.c). Reads the record of hardware thread 0: numbers given out at 224, in
 * service at 288, 256 bits each. */
int next_line_is_dead(void)
{
    u64 record = peek(LINE_RECORDS);
    if (record >> 32 != KERNEL >> 32)
        return 0;
    for (u32 i = 0; i < 4; i++) {
        u64 free = ~peek(record + 224 + 8 * i);
        if (free)
            return (peek(record + 288 + 8 * i) >> (63 - __builtin_clzll(free))) & 1;
    }
    return 0;
}
