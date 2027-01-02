/* Test help: where the time goes. The command "p" (see end_of_trial) writes one report into the log and the game goes on.
 *
 * SPUs: about a thousand times a second each raw SPU is stopped for a moment, its position is noted, and it goes on. The
 * programs wait in short loops of their own, so a position says whether an SPU works or waits. Main CPU: the kernel's record of a
 * thread has its state, and its position from the last time it had to give way. Two threads of the lowest priority then use all
 * the time that nobody else wants. */
#include <stdio.h>
#include <string.h>
#include <sys/thread.h>
#include "emu.h"

enum { TICKS = 4000, SPU_STEP = 64, PLACES = 0x40000 / SPU_STEP, TOP = 22, CPU_STEP = 256 };
static u16 hits[RAW_SPUS + 1][PLACES];
static u32 asleep[RAW_SPUS + 1], cpu_at[2][TICKS];
static volatile u32 spinning;
static u64 idle[2];
static u32 states[2][16];

static u64 ticks(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t; }

static void spin(void *arg)
{
    u64 *mine = arg, last = ticks();
    while (spinning) {
        u64 t = ticks();
        if (t - last < 240)                                 /* 3 us; more means that another thread ran */
            *mine += t - last;
        last = t;
    }
    sysThreadExit(0);
}

static u32 spu_count, left_alone, longest[RAW_SPUS + 1], place[RAW_SPUS + 1];                   /* where each one was in the last sample, 0: stopped */
static void spu_places(void)
{
    for (u32 n = 0; n < spu_count; n++) {
        u32 ps = SPU_LS(n) + 0x40000, left = 2000;
        place[n] = 0;
        if (left_alone >> n & 1)
            continue;
        if (!(U32(ps + 0x4024) & 1)) {
            asleep[n]++;
            continue;
        }
        u64 from = ticks();
        U32(ps + 0x401C) = 0;
        __asm__ volatile("eieio");
        while (U32(ps + 0x4024) & 1 && --left)
            ;
        place[n] = U32(ps + 0x4034) & 0x3FFFC;
        hits[n][place[n] / SPU_STEP]++;
        if (!(U32(ps + 0x4024) & 0x16))                     /* it has not stopped by itself in the meantime */
            U32(ps + 0x401C) = 1;
        __asm__ volatile("eieio");
        if (ticks() - from > longest[n])
            longest[n] = (u32)(ticks() - from);
    }
}

/* Who works at the same moment: a letter for each that does, "." when it waits in its own loop for something to do. Main CPU:
 * C works, s polls the DMA registers (0x1231e0 to 0x1233ff, from its last stop, so a little old), "." sleeps. D DMA. V VU1, t waits
 * for data or for room. F front end, b waits for the back ends, t for copies. 1 and 2 back ends. G the graphics chip. */
#define IN(n, from, to) (place[n] - (from) < (to) - (from))
#define KINDS 160
static struct { char who[9]; u32 count; } together[KINDS];
#define LETTER(n, c) (left_alone >> (n) & 1 ? '?' : (c))
static void note_together(int awake, u32 cpu)
{
    char who[9] = {0};
    u32 i;
    who[0] = !awake ? '.' : cpu - 0x1231E0 < 0x220 ? 's' : 'C';
    who[1] = LETTER(3, IN(3, 0x12800, 0x12940) ? '.' : 'D');
    who[2] = LETTER(2, IN(2, 0x82C0, 0x8340) ? '.' : IN(2, 0x8BC0, 0x8C40) ? 't' : 'V');
    who[3] = LETTER(4, IN(4, 0x15B00, 0x15D00) ? '.' : IN(4, 0x8800, 0x8880) ? 'b' : IN(4, 0x4200, 0x4300) ? 't' : 'F');
    who[4] = LETTER(1, IN(1, 0xBE00, 0xBEC0) ? '.' : '1');
    who[5] = spu_count <= SPARE_SPU ? ' ' : LETTER(SPARE_SPU, IN(SPARE_SPU, 0xBE00, 0xBEC0) ? '.' : '2');
    who[6] = graphics_busy() ? 'G' : '.';
    for (i = 0; i < KINDS - 1 && together[i].count; i++)
        if (!memcmp(together[i].who, who, 8))
            break;
    memcpy(together[i].who, who, 8);
    together[i].count++;
}

static void tell_together(void)
{
    for (u32 top = 0; top < 36; top++) {
        u32 best = 0;
        for (u32 i = 1; i < KINDS; i++)
            if (together[i].count > together[best].count)
                best = i;
        if (together[best].count < TICKS / 250)
            break;
        LOG("PROFILE together %s %u\n", together[best].who, (unsigned)(together[best].count * 1000 / TICKS));
        together[best].count = 0;
    }
}

static void tell_cpu(const char *name, u32 *at)
{
    char line[230];
    int end = 0;
    u32 working = 0;
    for (u32 i = 0; i < TICKS; i++)
        working += at[i] != 0;
    /* state 1 and 2: waits for a hardware thread, and its registers are in the kernel; 3: runs on the other one; 4: sleeps */
    LOG("PROFILE %s: works or waits for its turn %u of 1000. Where it was when it waited:\n", name, (unsigned)(working * 1000 / TICKS));
    for (u32 top = 0; top < TOP; top++) {
        u32 best = 0, count = 0;
        for (u32 i = 0; i < TICKS; i += 7) {
            u32 place = at[i] / CPU_STEP, c = 0;
            if (at[i] < 2)
                continue;
            for (u32 k = 0; k < TICKS; k++)
                c += at[k] / CPU_STEP == place;
            if (c > count)
                count = c, best = place;
        }
        if (!count || count < TICKS / 200)
            break;
        end += snprintf(line + end, sizeof line - end, " %x:%u", (unsigned)(best * CPU_STEP), (unsigned)(count * 1000 / TICKS));
        for (u32 i = 0; i < TICKS; i++)
            if (at[i] / CPU_STEP == best)
                at[i] = 1;                                  /* counted */
        if (end > 180 || top == TOP - 1) {
            LOG("PROFILE  %s\n", line);
            end = 0;
        }
    }
    if (end)
        LOG("PROFILE  %s\n", line);
}

/* leave: digits of the SPUs that it must not stop */
void profile(const char *leave)
{
    sys_ppu_thread_t id;
    u64 from = ticks(), unused;
    u32 last_at[2] = {0, 0};
    spu_count = RAW_SPUS;
#ifdef CONSOLE
    spu_count += (u32)second_back_end_runs();      /* it must not go while this looks at it: no video in these 5 seconds */
#endif
    for (left_alone = 0; *leave >= '0' && *leave <= '5'; leave++)
        left_alone |= 1u << (*leave - '0');
    memset(longest, 0, sizeof longest);
    memset(hits, 0, sizeof hits);
    memset(asleep, 0, sizeof asleep);
    memset(together, 0, sizeof together);
    memset(states, 0, sizeof states);
    for (u32 i = 0; i < TICKS; i++) {
        spu_places();
        for (u32 k = 0; k < 2; k++) {
            u32 thread = k ? tasks_thread() : main_cpu_thread();
            u32 state = (u32)(thread_word(thread, 7) >> 32);
            cpu_at[k][i] = state == 3 ? 1 : state == 1 || state == 2 || state == 8 ? (u32)thread_word(thread, 55) | 1 : 0;
            if (cpu_at[k][i] > 1)
                last_at[k] = cpu_at[k][i];
            states[k][state & 15]++;
            if (!k)
                note_together(cpu_at[0][i] != 0, last_at[0]);
        }
        sleep_us(700 + i * 37 % 400);
    }
    LOG("PROFILE %u ms\n", (unsigned)((ticks() - from) / 79800));
    for (u32 n = 0; n < spu_count; n++) {
        char line[230];
        int end = 0;
        LOG("PROFILE SPU %u: stopped %u of 1000, the profiler held it for %u ns at most\n", (unsigned)n, (unsigned)(asleep[n] * 1000 / TICKS),
            (unsigned)((u64)longest[n] * 1000 / 80));
        for (u32 top = 0; top < TOP; top++) {
            u32 best = 0;
            for (u32 p = 1; p < PLACES; p++)
                if (hits[n][p] > hits[n][best])
                    best = p;
            if (hits[n][best] < TICKS / 200)
                break;
            end += snprintf(line + end, sizeof line - end, " %x:%u", (unsigned)(best * SPU_STEP), (unsigned)(hits[n][best] * 1000 / TICKS));
            hits[n][best] = 0;
            if (end > 180) {
                LOG("PROFILE  %s\n", line);
                end = 0;
            }
        }
        if (end)
            LOG("PROFILE  %s\n", line);
    }
    for (u32 k = 0; k < 2; k++)
        LOG("PROFILE %s: states 0 to 8: %u %u %u %u %u %u %u %u %u\n", k ? "tasks" : "main CPU", (unsigned)states[k][0], (unsigned)states[k][1],
            (unsigned)states[k][2], (unsigned)states[k][3], (unsigned)states[k][4], (unsigned)states[k][5], (unsigned)states[k][6],
            (unsigned)states[k][7], (unsigned)states[k][8]);
    tell_together();
    tell_cpu("main CPU", cpu_at[0]);
    tell_cpu("tasks", cpu_at[1]);
    idle[0] = idle[1] = 0;
    spinning = 1;
    from = ticks();
    sys_ppu_thread_t other;
    sysThreadCreate(&id, spin, &idle[0], 3070, 0x4000, THREAD_JOINABLE, (char *)"idle 1");
    sysThreadCreate(&other, spin, &idle[1], 3070, 0x4000, THREAD_JOINABLE, (char *)"idle 2");
    sleep_us(1000000);
    spinning = 0;
    from = ticks() - from;
    sysThreadJoin(id, &unused);
    sysThreadJoin(other, &unused);
    LOG("PROFILE main processor: free %u and %u of 1000\n", (unsigned)(idle[0] * 1000 / from), (unsigned)(idle[1] * 1000 / from));
}
