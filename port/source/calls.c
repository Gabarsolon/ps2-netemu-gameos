/* Answers the emulator's kernel and hypervisor calls. docs/CALLS.md lists them. */
#include <sys/lv2_syscall.h>
#include "emu.h"

static u32 site_of(const struct frame *f)
{
    u32 at = (u32)f->back + 12, word = U32(at);           /* the branch back to the instruction after the site */
    if (word == 0x4E800020u)
        return (u32)f->lr - 4;
    return at + (((s32)(word << 6)) >> 6 & ~3) - 4;
}

/* The emulator tells its two hardware threads apart. The one for the PS2's main CPU has its own stack area. */
static int on_main_cpu_thread(const struct frame *f)
{
    u64 at = PTR(f);
    return at >= port_state[3] && at < port_state[4];
}

static void unknown(const struct frame *f, const char *what, u32 number)
{
    LOG("%s %u at %x, called from %x: %x %x %x %x %x\n", what, (unsigned)number, (unsigned)site_of(f), (unsigned)f->lr,
        (unsigned)f->r[3], (unsigned)f->r[4], (unsigned)f->r[5], (unsigned)f->r[6], (unsigned)f->r[7]);
    leave("a call the port does not know");
}

/* --- SPUs: the emulator's hypervisor calls become raw SPU calls. Its SPU number is the raw SPU number. --- */
struct handler interrupt[INTERRUPTS];
static u32 spus;

static s32 raw_spu(u32 call, u64 spu, u64 class, u64 value) { lv2syscall3(call, spu, class, value); return (s32)p1; }

static void construct_spu(struct frame *f)
{
    u32 id = 99;
    s32 r;
    lv2syscall2(160, PTR(&id), 0);
    r = (s32)p1;
    LOG("  raw SPU %u: %x, id %u\n", (unsigned)spus, (unsigned)r, (unsigned)id);
    f->r[3] = 0;
    f->r[4] = f->r[7] = f->r[8] = 0;                        /* privileged areas: spuaddr.py sends them to a dummy */
    f->r[5] = SPU_LS(spus) + 0x40000;
    f->r[6] = SPU_LS(spus);
    f->r[9] = spus++;
}

static void hypervisor(struct frame *f, u32 number)
{
    u64 a = f->r[3], b = f->r[4], c = f->r[5], stat = 0;
    f->r[3] = 0;
    switch (number) {
    case 57: construct_spu(f); return;
    case 207: return;                                       /* give the SPU to this partition: done by 160 */
    case 78: f->r[4] = 0x100 + a * 4 + b; return;           /* outlet: SPU and class, only used by call 28 */
    case 28: return;                                        /* outlet to plug: see set_handler */
    case 61: raw_spu(151, a, b, c); return;
    case 66: raw_spu(154, a, b, c); return;
    case 67: raw_spu(155, a, b, PTR(&stat)); f->r[4] = stat; return;
    case 27: return;                                        /* the interrupt thread ends the interrupt */
    case 9: return;                                         /* give up the processor */
    case 91:                                                /* fixed values of the console: none */
        LOG("    value %x%08x %x%08x %x%08x\n", (unsigned)(b >> 32), (unsigned)b, (unsigned)(c >> 32), (unsigned)c,
            (unsigned)(f->r[6] >> 32), (unsigned)f->r[6]);
        f->r[3] = (u64)-6;
        f->r[4] = f->r[5] = 0;
        return;
    case 163:                                               /* read from a virtual serial port: nothing there */
        f->r[4] = 0;
        return;
    case 162:                                               /* write to one: port, address, size */
        LOG("    port %u takes %u bytes: %08x %08x %08x %08x\n", (unsigned)a, (unsigned)c, (unsigned)U32((u32)b),
            (unsigned)U32((u32)b + 4), (unsigned)U32((u32)b + 8), (unsigned)U32((u32)b + 12));
        f->r[4] = c;
        return;
    case 225:                                               /* a refusal is in the log; the set-up goes on without it */
        graphics_attribute((u32)b, c, f->r[6], f->r[7], f->r[8]);
        return;
    case 227: f->r[4] = 0; return;                          /* graphics interrupt status */
    case 228: return;                                       /* display attributes: GameOS has the display */
    default: f->r[3] = a; unknown(f, "hypervisor call", number);
    }
}

/* --- functions of the old kernel (REPLACED in tools/kcalls.py) --- */
static void replaced(struct frame *f, u32 number)
{
    u64 *r = f->r;
    switch (number) {
    case 5:                                                 /* memory from the pool: name, size, alignment, result */
        LOG("  memory \"%s\", %x bytes\n", (char *)(uintptr_t)r[3], (unsigned)r[4]);
        U64((u32)r[6]) = 0;
        return;
    case 6:                                                 /* handler for an interrupt plug */
        if (r[3] >= INTERRUPTS)
            leave("interrupt number");
        interrupt[r[3]].code = (u32)U64((u32)r[4]);
        LOG("  interrupt %x goes to %x\n", (unsigned)r[3], (unsigned)interrupt[r[3]].code);
        return;
    case 1: case 4:
        return;
    case 2:                                                 /* memory for the graphics chip */
        r[3] = (u64)graphics_map((u32)r[4], (u32)r[5], (u32)r[6], r[7]);
        return;
    case 8:                                                 /* page table entries: everything is mapped already */
        r[3] = 0;
        return;
    case 10:                                                /* clears an SPU; GameOS has just created it, so its */
        if (r[3] >= 0xE0500000u)                            /* registers need nothing */
            return;
        for (u32 at = (u32)r[3]; at < (u32)r[3] + 0x40000; at += 4)
            *(volatile u32 *)(uintptr_t)at = 0;
        return;
    case 12:                                                /* message to the display (0) or system manager (2) */
        LOG("    message to %u: %08x %08x %08x\n", (unsigned)r[3], (unsigned)U32((u32)r[4]), (unsigned)U32((u32)r[4] + 4),
            (unsigned)U32((u32)r[4] + 8));
        if (r[3] == 0)
            U32(0x949E70) = 0xFFFFFFFFu;        /* the message it waits for has arrived */
        else {
            *(volatile uint8_t *)(uintptr_t)(u32)r[4] = 0;
            /* It first expects an answer of type 0xb, then the launch settings, type 0xa. 0x11c894 reads those:
             * their size is at +0x12, and no settings means its own defaults. */
            static int answers;
            *(volatile uint16_t *)(uintptr_t)(0xB46100 + 0x3188) = answers++ ? 0xA : 0xB;
            *(volatile uint16_t *)(uintptr_t)(0xB46100 + 0x3192) = 0;
        }
        r[3] = 0;
        return;
    case 11:                                                /* the address of the next SPU */
        r[4] = r[4] == 0xE0400000u ? SPU_SHADOW : r[4] + 0x100000;
        return;
    default:
        unknown(f, "old kernel function", number);
    }
}

static void kernel(struct frame *f, u32 number)
{
    switch (number) {
    case 0x10:
        LOG("the emulator gives up at %x, code %x\n", (unsigned)f->lr - 4, (unsigned)f->r[3]);
        leave("error in the emulator");
    case 0x1002:                                            /* after a graphics tile is set; its kernel has no such call */
        return;
    default:
        unknown(f, "kernel call", number);
    }
}

void port_dispatch(struct frame *f)
{
    u32 word = U32((u32)f->back + 16), target = word >> 21 & 31;
    if (word == 0x44000002u || word == 0x44000022u) {
        u32 number = (u32)f->r[11];
        if (number & 0x80000000u)
            hypervisor(f, number & 0x7FFFFFFFu);
        else
            kernel(f, number);
        return;
    }
    if (word < 0x100) {
        replaced(f, word);
        return;
    }
    if (word < 0x4000)
        unknown(f, "low function", word);
    switch (word >> 1 & 0x3FF) {
    case 83:                                               /* mfmsr: interrupts on, address translation on */
        f->r[target] = 0x8000000000008030ULL;
        return;
    case 339:                                              /* mfspr */
        if ((word >> 11 & 0x3FF) == (136 >> 5 | (136 & 31) << 5)) {
            f->r[target] = 0x80000000u | (u32)on_main_cpu_thread(f) << 30;  /* which hardware thread runs this */
            return;
        }
        unknown(f, "register read", word);
    default:
        unknown(f, "instruction", word);
    }
}
