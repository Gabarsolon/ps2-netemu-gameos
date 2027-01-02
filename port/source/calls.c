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

void unknown(const struct frame *f, const char *what, u32 number)
{
    LOG("%s %u at %x, called from %x: %x %x %x %x %x\n", what, (unsigned)number, (unsigned)site_of(f), (unsigned)f->lr,
        (unsigned)f->r[3], (unsigned)f->r[4], (unsigned)f->r[5], (unsigned)f->r[6], (unsigned)f->r[7]);
#ifdef CONSOLE
    log_drive();
#endif
    leave("a call the port does not know");
}

/* --- SPUs: the emulator's hypervisor calls become raw SPU calls. Its SPU number is the raw SPU number. --- */
struct handler interrupt[INTERRUPTS];
u32 spus;                                                   /* raw SPUs created so far */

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
    case 61: interrupt_mask((u32)a, (u32)b, c); return;
    case 66: raw_spu(153, a, b, c); return;
    case 67:
        raw_spu(154, a, b, PTR(&stat));
        f->r[4] = stat;
        if (!a && b == 2)
            note_status((u32)stat);                         /* test help */
        return;
    case 164: return;                                       /* set a parameter of a virtual serial port */
    case 165: f->r[4] = 1; return;                          /* read one: the size that raises an interrupt */
    case 166: f->r[4] = 0; return;                          /* interrupt of the virtual serial ports: never comes */
    case 27: return;                                        /* the interrupt thread ends the interrupt */
    case 9: give_up(f); return;                             /* give up the processor until something happens */
    case 91:                                                /* fixed values of the console: none */
        LOG("    value %x%08x %x%08x %x%08x\n", (unsigned)(b >> 32), (unsigned)b, (unsigned)(c >> 32), (unsigned)c,
            (unsigned)(f->r[6] >> 32), (unsigned)f->r[6]);
        f->r[3] = (u64)-6;
        f->r[4] = f->r[5] = 0;
        return;
    case 162:                                               /* read from a virtual serial port: nothing there */
        f->r[4] = 0;
        return;
    case 163:                                               /* write to one: port, address, size */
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
u32 memory(u32 size)
{
    u32 at = 0;
    lv2syscall3(348, (size + 0xFFFF) & ~0xFFFFu, 0x200, PTR(&at));
    if ((s32)p1 || !at)
        leave("no memory");
    return at;
}

static u32 spu_address(u32 shifted)
{
    return shifted < RAW_SPUS << 20 ? 0xE0000000u + shifted : SPU_SHADOW + (shifted - (RAW_SPUS << 20));
}

/* A record that tells an SPU program which byte of the shared page to change. The SPUs see that page at 0xd0000000. */
#define SHARED_PAGE 0x757000
static void spu_record(u32 at, u32 first, u32 address)
{
    if (address - SHARED_PAGE > 0x17F)
        leave("record for an address outside of the shared page");
    for (u32 i = 0; i < 0x80; i += 4)
        if (i < 0x10 || i >= 0x50)
            U32(at + i) = 0x87654321;
        else
            U32(at + i) = i < 0x30 ? 0xFFFFFFFFu : 0;
    U32(at) = first;
    U32(at + 0x10) = 1;
    U32(at + 0x14) = 0xD0000000u | (address - SHARED_PAGE);
    U32(at + 0x18) = 8;
    U32(at + 0x1C) = 0xD0000000u;
}

volatile u32 clearing;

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
    case 29:                                                /* the emulator ends: 2 Quit Game, 3 Reset Game, above 0x80 an error */
        LOG("the emulator ends with %u\n", (unsigned)r[3]);
        end_run(r[3] == 3 ? AGAIN : r[3] == 1 ? XMB : MENU, "the emulator ends");
    case 30:                                                /* its menu gives a gamepad another number: from, to */
        pads_swap((u32)r[3], (u32)r[4]);
        r[3] = 0;
        return;
    case 31:                                                /* its menu turns a gamepad off, which only GameOS can do */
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
        for (u32 at = (u32)r[3]; at < (u32)r[3] + 0x40000; at += 4) {
            clearing = at;                                  /* sometimes one of these never returns; see main.c */
            *(volatile u32 *)(uintptr_t)at = 0;
        }
        clearing = 0;
        return;
    case 12:                                                /* message to the display (0) or system manager (2) */
        LOG("    message to %u: %08x %08x %08x\n", (unsigned)r[3], (unsigned)U32((u32)r[4]), (unsigned)U32((u32)r[4] + 4),
            (unsigned)U32((u32)r[4] + 8));
        if (r[3] == 0 && U32((u32)r[4] + 4) == 0x04000001)
            display_mode_changed();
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
    case 14:                                                /* path of the disc image, and that it is not encrypted */
        r[4] = PTR(disc_image);
        r[5] = 0;
        LOG("  disc image %s\n", disc_image);
        return;
    case 15:                                                /* its menu of images; the name only has to exist */
        r[3] = PTR("IMAGE");
        return;
    case 16:                                                /* the decryption device, for Sony's own image files */
        r[3] = 1;
        return;
    case 17:                                                /* number, record, address in the shared page, table */
        spu_record((u32)r[4], 8, (u32)(r[5] + r[3]));
        U32((u32)r[6] + 4 * (u32)r[3]) = (u32)r[4];
        return;
    case 18:                                                /* address in the shared page, record */
        spu_record((u32)r[4], 0x10, (u32)r[3]);
        return;
    case 13: {                                              /* memory: name, size, where to put both addresses */
        u32 at = memory((u32)r[4]);
        LOG("  memory \"%s\", %x bytes at %x\n", (char *)(uintptr_t)r[3], (unsigned)r[4], (unsigned)at);
        U64((u32)r[5]) = at;
        U64((u32)r[6]) = at;
        return;
    }
    case 26:                                                /* graphics commands for a flip: where to, picture */
        r[3] = display_flip((u32)r[3], (u32)r[4]);
        return;
    case 24: case 25: {                                     /* signals to the SPU whose address is in 0xb53000 */
        u32 to = (u32)r[number == 24 ? 9 : 11] + 0x400C, bits = number == 24 ? 1 : 0x800;
        static u32 shown;
        if (!shown++)
            LOG("    picture signals go to %x\n", (unsigned)to);
        if (to == SPU_SHADOW + 0x5400C)
            sound_signal(bits);
        else
            U32(to) = bits;
        return;
    }
    case 23: {                                              /* message in an SPU's interrupt mailbox: address of the SPU in r29 */
        u32 message = 0;
        s32 e = raw_spu(163, ((u32)r[29] - SPU_LS(0)) >> 20, PTR(&message), 0);
        if (e)
            LOG("interrupt mailbox of %x: %x\n", (unsigned)r[29], (unsigned)e);
        static u32 messages;
        note_message(message);                              /* test help */
        if (messages++ < 60)
            LOG("    message %x from %x, rest %llx\n", (unsigned)message, (unsigned)r[29], (unsigned long long)r[4]);
        r[0] = message;
        return;
    }
#ifdef CONSOLE
    case 22: second_back_end_in(); return;                  /* no video for a while: see backends.c */
    case 28: r[3] = back_ends(); return;
#else
    case 22: return;
    case 28: r[3] = emu(0x285B58, 0, 0, 0, 0); return;
#endif
    case 19: r[4] = spu_address((u32)r[11]); return;        /* local store; the value is the number << 20 */
    case 20: r[11] = spu_address((u32)r[9]) + 0x40000; return; /* its registers */
    case 21: r[6] = spu_address((u32)r[9]); return;
    case 11:                                                /* the address of the next SPU */
        r[4] = r[4] == 0xE0400000u ? SPU_SHADOW : r[4] + 0x100000;
        return;
    default:
        if (!file_call(f, number))
            unknown(f, "old kernel function", number);
    }
}

static void dispatch(struct frame *f)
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
    if (word < 0x4000) {
        if (!file_call(f, word))
            unknown(f, "low function", word);
        return;
    }
    switch (word >> 1 & 0x3FF) {
    case 83:                                               /* mfmsr */
        f->r[target] = msr_of(f);
        return;
    case 146: case 178:                                    /* mtmsr, mtmsrd */
        set_msr(f, f->r[target]);
        return;
    case 339: {                                            /* mfspr */
        u32 number = (word >> 16 & 31) | (word >> 6 & 0x3E0);
        if (number == 136) {                               /* which hardware thread runs this */
            f->r[target] = 0x80000000u | (u32)on_main_cpu_thread(f) << 30;
            return;
        }
        if (number == 22) {
            f->r[target] = decrementer(on_main_cpu_thread(f));
            return;
        }
        unknown(f, "register read", word);
    }
    case 467:                                              /* mtspr */
        if (((word >> 16 & 31) | (word >> 6 & 0x3E0)) == 22) {
            set_decrementer(on_main_cpu_thread(f), f->r[target]);
            return;
        }
        unknown(f, "register write", word);
    default:
        unknown(f, "instruction", word);
    }
}

struct trap_note last_trap[2];

/* Called by port_trap. The stub, not port_trap, saves and restores r0, in a place of its own. */
volatile u32 shutting_down;
void port_dispatch(struct frame *f)
{
    while (shutting_down)                                   /* the SPUs are about to go: nobody may touch them any more */
        sleep_us(1000000);
    f->r[0] = f->r0;
    struct trap_note *note = &last_trap[on_main_cpu_thread(f) != 0];        /* test help */
    note->lr = (u32)f->lr;
    note->r11 = (u32)f->r[11];
    note->count++;
    note->inside++;
    dispatch(f);
    note->inside--;
    f->r0 = f->r[0];
}
