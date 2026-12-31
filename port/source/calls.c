/* Answers the emulator's kernel and hypervisor calls. docs/CALLS.md lists them. */
#include "emu.h"

static u32 site_of(const struct frame *f)
{
    u32 at = (u32)f->back + 12, word = U32(at);           /* the branch back to the instruction after the site */
    if (word == 0x4E800020u)
        return (u32)f->lr - 4;
    return at + (((s32)(word << 6)) >> 6 & ~3) - 4;
}

static void unknown(const struct frame *f, const char *what, u32 number)
{
    LOG("%s %u at %x, called from %x: %x %x %x %x %x\n", what, (unsigned)number, (unsigned)site_of(f), (unsigned)f->lr,
        (unsigned)f->r[3], (unsigned)f->r[4], (unsigned)f->r[5], (unsigned)f->r[6], (unsigned)f->r[7]);
    leave("a call the port does not know");
}

static void hypervisor(struct frame *f, u32 number)
{
    unknown(f, "hypervisor call", number);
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
    if (word < 0x4000)
        unknown(f, "low function", word);
    switch (word >> 1 & 0x3FF) {
    case 83:                                               /* mfmsr: interrupts on, address translation on */
        f->r[target] = 0x8000000000008030ULL;
        return;
    default:
        unknown(f, "instruction", word);
    }
}
