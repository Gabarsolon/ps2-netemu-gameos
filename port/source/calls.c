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
    case 8:                                                 /* page table entries: everything is mapped already */
        r[3] = 0;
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
