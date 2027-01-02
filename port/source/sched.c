/* What the emulator's own kernel did: eight tasks on one thread, the PS2's main CPU on another, interrupts and a timer.
 *
 * Tasks. Each waits for a set of event bits. Whenever events were sent, the last task in the table that has one it waits
 * for continues. Only one task runs at a time and the switch happens inside a kernel call, as in the original; there an
 * interrupt could also cause one, here the task that was running first reaches its next call.
 * Interrupts. Every SPU interrupt has its own GameOS thread. "Interrupts off" is a lock that those threads take too. */
#include <sys/lv2_syscall.h>
#include <sys/mutex.h>
#include <sys/sem.h>
#include <sys/thread.h>
#include <sys/interrupt.h>
#include <ppu-asm.h>
#include <sys/file.h>
#include <string.h>
#include <sys/event_queue.h>
#include "emu.h"

extern void task_switch(u64 *save_sp, u64 new_sp);
extern u64 emu_call(u32 code, const u64 *args);
extern void emu_leave(u64 sp) __attribute__((noreturn));

#define MSR 0x8000000000000030ULL
#define MSR_EE 0x8000ULL
#define TOP (1ULL << 63)

/* --- contexts: who is executing. Known by the stack, because the emulator changes every register. --- */
#define STACK 0x10000
#define CPU_STACK 0x40000
enum { TASKS = 8, HANDLERS = 16, FAULT_HANDLER = HANDLERS - 1, TASK_TIMER = HANDLERS - 2, LOST = HANDLERS - 3 };
struct context {
    int ee;                     /* interrupts on */
    int depth;                  /* inside an interrupt handler */
    u64 leave_sp;               /* what kernel call 1 goes back to */
};
static struct context boot = {.ee = 1}, cpu = {.ee = 1}, in_handler[HANDLERS];
static u8 task_stack[TASKS][STACK] __attribute__((aligned(128)));
static u8 handler_stack[HANDLERS][STACK] __attribute__((aligned(128)));
static u8 cpu_stack[CPU_STACK] __attribute__((aligned(128)));
static u32 handlers;

static struct task {
    const char *name;
    u32 entry;
    u64 wait, arrived, result, sp;
    int blocked;
    struct context context;
} task[TASKS] = {                                           /* entries: see 0x18500..0x18a00 */
    {"SYS", 0x11DB84, 0, 0, 0, 0, 0, {1, 0, 0}},
    {"VRC", 0x123B70, 1ULL << 44, 0, 0, 0, 0, {1, 0, 0}},
    {"MECHA", 0x135600, 1ULL << 44, 0, 0, 0, 0, {1, 0, 0}},
    {"HDD", 0x12C110, 0, 0, 0, 0, 0, {1, 0, 0}},
    {"UI", 0x262A58, 0, 0, 0, 0, 0, {1, 0, 0}},
    /* BL2LNK 0xba9ec, BL2MAIN 0xba284 and USB 0xbad80 drive the USB controllers and Bluetooth, which GameOS has. */
    {"BL2LNK", 0, TOP, 0, 0, 0, 1, {1, 0, 0}},
    {"BL2MAIN", 0, TOP, 0, 0, 0, 1, {1, 0, 0}},
    {"USB", 0, TOP, 0, 0, 0, 1, {1, 0, 0}},
};
static struct task *current;
static u64 pending, scheduler_sp;
static sys_mutex_t interrupts_off[2];                       /* one for each hardware thread of the original */
static sys_sem_t work;

static int inside(const void *p, const void *area, u32 size) { return PTR(p) - PTR(area) < size; }

static struct context *context_of(const void *sp, int *thread)
{
    *thread = 0;
    if (inside(sp, cpu_stack, sizeof cpu_stack) ||           /* 0x800000: stack of the handlers for hardware registers */
        inside(sp, (void *)0x800000, 0x10000)) {
        *thread = 1;
        return &cpu;
    }
    if (inside(sp, handler_stack, sizeof handler_stack)) {
        u32 n = (u32)((PTR(sp) - PTR(handler_stack)) / STACK);
        *thread = n == 0 || n == FAULT_HANDLER;             /* handler 0 is the main CPU's timer */
        return &in_handler[n];
    }
    return current ? &current->context : &boot;
}

static void set_ee(struct context *c, int thread, int on)
{
    if (c->ee == on || c->depth) {
        c->ee = on;                                         /* a handler holds the lock until it ends */
        return;
    }
    c->ee = on;
    if (on)
        sysMutexUnlock(interrupts_off[thread]);
    else
        sysMutexLock(interrupts_off[thread], 0);
}

int on_main_cpu_thread(const struct frame *f)
{
    int thread;
    context_of(f, &thread);
    return thread;
}

u64 msr_of(const struct frame *f)
{
    int thread;
    return MSR | (context_of(f, &thread)->ee ? MSR_EE : 0);
}

void set_msr(const struct frame *f, u64 value)
{
    int thread;
    struct context *c = context_of(f, &thread);
    set_ee(c, thread, (value & MSR_EE) != 0);
}

/* --- tasks --- */
static void send(u64 bits)
{
    __sync_fetch_and_or(&pending, bits);
    lv2syscall2(94, work, 1);                               /* post */
}

static s32 wait_for_work(void) { lv2syscall2(92, work, 1000); return (s32)p1; }

/* Every task gets every event, whoever looks first. */
static u64 hand_out(void)
{
    u64 bits = __sync_fetch_and_and(&pending, 0);
    for (u32 i = 0; i < TASKS; i++)
        task[i].arrived |= bits;
    return bits;
}

static u32 compiles, for_others;                            /* test help: VU1 code to translate; seen first by another task */
void log_events(void)
{
    LOG("    [VU1 programs: %u translated, %u of them asked for while another task took events]\n", (unsigned)compiles, (unsigned)for_others);
}

static struct task *next_task(void)
{
    struct task *best = NULL;
    hand_out();
    for (u32 i = 0; i < TASKS; i++) {
        struct task *t = &task[i];
        if (!t->blocked && ((t->arrived & t->wait) || !t->wait))
            best = t;
    }
    if (!best)
        return NULL;
    best->result = 0;
    if (best->wait) {
        best->arrived &= ~TOP;
        best->result = best->arrived & best->wait;
        best->arrived &= ~best->wait;
        best->wait = 0;
    }
    return best;
}

__attribute__((used, noinline)) void task_body(void)
{
    u64 args[9] = {0};
    LOG("task %s starts\n", current->name);
    emu_call(current->entry, args);
    LOG("task %s has ended\n", current->name);
    current->wait = TOP;
    current->blocked = 1;
    task_switch(&current->sp, scheduler_sp);
    leave("a finished task continued");
}

/* Gives the other tasks a chance; returns when this one continues. */
static u64 reschedule(int waits)
{
    struct task *self = current;
    struct task *next = next_task();
    if (!waits && (next == self || !next))
        return 0;
    while (!next) {
        wait_for_work();
        next = next_task();
    }
    if (next != self) {
        int off = !self->context.ee;
        if (off)
            sysMutexUnlock(interrupts_off[0]);
        current = next;
        task_switch(&self->sp, next->sp);
        if (off)
            sysMutexLock(interrupts_off[0], 0);
    }
    return self->result;
}

/* The original's disk driver waited for this event, too, and let the other tasks run. */
#define DISC_EVENT 0x40000000ULL
void disc_arrived(void) { send(DISC_EVENT); }
void wait_for_disc(void)
{
    if (!current) {                                         /* set-up: no tasks yet */
        sleep_us(500);
        return;
    }
    current->wait = DISC_EVENT;
    reschedule(1);
}

/* --- kernel calls --- */
#define DEADLINE U64(0x933F80 + 0x1B0)
#define STOPPED_AT U64(0x933F80 + 0x1B8)
#define STOPS U32(0x933F80 + 0x1C0)
static u64 clock_offset;
static u64 now(void) { u64 t; __asm__ volatile("mftb %0" : "=r"(t)); return t + clock_offset; }

/* Each of the two hardware threads had its own. 0: the tasks, for the 16 software timers. 1: the PS2's main CPU. */
static volatile u64 alarms[2];
#define alarm_at alarms[1]
u64 decrementer(int main_cpu) { return (main_cpu ? DEADLINE : alarms[0]) - now(); }
void set_decrementer(int main_cpu, u64 value) { alarms[main_cpu != 0] = now() + (u64)(s64)(s32)value; }

/* The first task is the idle loop. In the original an interrupt ends its pause, and another task may be next. */
void give_up(const struct frame *f)
{
    int thread;
    struct context *c = context_of(f, &thread);
    if (thread || c->depth || !current) {
        sysThreadYield();
        return;
    }
    if (!pending)
        wait_for_work();
    if (c->ee)
        reschedule(0);
}

static u32 running[HANDLERS];
static volatile u32 fault_step;
static void log_registers(const u64 *r);

void kernel(struct frame *f, u32 number)
{
    int thread;
    struct context *c = context_of(f, &thread);
    u64 *r = f->r, bits;
    switch (number) {
    case 0:                                                 /* interrupt depth, task and state */
        r[3] = (u64)c->depth << 56 | (u64)thread << 30 | (c->depth ? 0 : 0x4000) | (c->ee ? MSR_EE : 0);    /* 0x4000: user mode */
        if (!thread && current)
            r[3] |= (u64)(current - task) << 48;
        return;
    case 1:                                                 /* end of an interrupt handler */
        if (!c->depth)
            leave("interrupt return outside of a handler");
        emu_leave(c->leave_sp);
    case 3: case 4: return;                                 /* they patch two words of the old kernel itself */
    case 5:
        r[3] = msr_of(f);
        set_ee(c, thread, 0);
        return;
    case 6:
        set_ee(c, thread, (r[3] & MSR_EE) != 0);
        return;
    case 7:                                                 /* wait */
        if (!current || c->depth)
            leave("wait outside of a task");
        current->wait = r[3] & ~TOP;
        r[3] = reschedule(1);
        return;
    case 8:                                                 /* send */
        bits = r[3] & ~(3ULL << 62);
        send(bits);
        if (bits & 8)
            compiles++;
        if (!c->depth && !thread && current && current->context.ee)
            reschedule(0);
        return;
    case 9:                                                 /* take without waiting */
        bits = r[3] & ~(3ULL << 62);
        if (!current)
            leave("event call outside of a task");
        if (hand_out() & 8)
            for_others++;
        r[3] = current->arrived & bits;
        current->arrived &= ~bits;
        return;
    case 0xC:                                               /* the main CPU's clock */
        r[15] = now();
        return;
    case 0xE:                                               /* stop its timer */
        if (!STOPS)
            STOPPED_AT = now();
        r[3] = STOPPED_AT;
        STOPS++;
        return;
    case 0xF:                                               /* start it, perhaps with an earlier deadline in r3 */
        if (r[3] && (s64)DEADLINE > (s64)r[3])
            DEADLINE = r[3];
        if (--STOPS == 0)
            alarm_at = DEADLINE;
        return;
    case 0x10:
        LOG("the emulator gives up at %x, code %x\n", (unsigned)f->lr - 4, (unsigned)f->r[3]);
        LOG("  stack %x, deadline %llx, time %llx, alarm %llx, stored fault %x at %x\n", (unsigned)PTR(r), (unsigned long long)DEADLINE,
            (unsigned long long)now(), (unsigned long long)alarm_at, (unsigned)fault_step, (unsigned)running[FAULT_HANDLER]);
        log_registers(f->r);
        LOG("  interrupts %u, r16 %x, r28 %x, r29 %x, r30 %x, r31 %x, callers", (unsigned)c->ee, (unsigned)f->r[16],
            (unsigned)f->r[28], (unsigned)f->r[29], (unsigned)f->r[30], (unsigned)f->r[31]);
        for (u32 sp = (u32)r[1], i = 0; i < 8 && sp && !(sp & 15); i++) {
            LOG(" %x", (unsigned)U64(sp + 16));
            sp = (u32)U64(sp) > sp ? (u32)U64(sp) : 0;
        }
        LOG("\n");
        leave("error in the emulator");
    case 0x1002:                                            /* after a graphics tile is set; its kernel has no such call */
        return;
    default:
        unknown(f, "kernel call", number);
    }
}

/* --- interrupts --- */
static void run_handler(u32 n, u32 plug)
{
    u64 args[9] = {plug};
    struct context *c = &in_handler[n];
    c->depth = 1;
    c->ee = 0;
    args[8] = PTR(&c->leave_sp);
    emu_call(interrupt[plug].code, args);
    c->depth = 0;
}

/* Runs the emulator's handler on a stack that context_of knows. */
struct start { u32 number, plug; };
static struct start starts[HANDLERS];
static u64 native_sp[HANDLERS];
static u32 running[HANDLERS];

__attribute__((used, noinline)) void on_handler_stack(void)
{
    int thread;
    u32 n = (u32)((PTR(__builtin_frame_address(0)) - PTR(handler_stack)) / STACK);
    (void)thread;
    run_handler(n, starts[n].plug);
    u64 unused;
    task_switch(&unused, native_sp[n]);
}

/* A stack on which task_switch "returns" into code. */
static u64 new_stack(u8 *stack, u32 size, void (*code)(void))
{
    u64 top = (PTR(stack) + size - 0x100) & ~127ULL, sp = top - 0x2A0;
    for (u64 a = sp; a < top + 0x80; a += 8)
        U64((u32)a) = 0;
    U64((u32)top + 16) = U32((u32)PTR(code));               /* descriptor: 32-bit code address */
    return sp;
}

#define REQUESTS 100
static struct request { u32 op, address, value, pc, at, status, left, message; } request[REQUESTS];
u32 requests;
/* What the handler read as the reason of the interrupt. */
void note_status(u32 status) { request[(requests - 1) % REQUESTS].status = status; }
void note_message(u32 message) { request[(requests - 1) % REQUESTS].message = message; }

static void handle(u32 stack, u32 n)
{
    u32 plug = starts[n].plug;
    u32 at = SPU_LS(plug - 1);
    int tell = plug - 1 < RAW_SPUS && running[n] < (plug == 1 ? 10 : 300);      /* test help: what the SPU program asks for */
    if (tell)
        LOG("  SPU %u stops: %x at %x, %08x %08x %08x %08x\n", (unsigned)plug - 1, (unsigned)U32(at + 0x44024),
            (unsigned)U32(at + 0x44034), (unsigned)U32(at + 0x2C090), (unsigned)U32(at + 0x2C094), (unsigned)U32(at + 0x2C098),
            (unsigned)U32(at + 0x2C09C));
    if (!(plug - 1)) {                                      /* test help: the last ones, for the end of the run */
        struct request *q = &request[requests++ % REQUESTS];
        q->op = U32(at + 0x2C090);
        q->at = (u32)now();
        q->status = 0x99;
        q->message = 0;
        q->address = U32(at + 0x2C094);
        q->value = U32(at + 0x2C098);
        q->pc = U32(at + 0x2C09C);
    }
    running[n]++;
    starts[stack].plug = plug;
    task_switch(&native_sp[stack], new_stack(handler_stack[stack], STACK, on_handler_stack));
    if (!(plug - 1))
        request[(requests - 1) % REQUESTS].left = (u32)now();
}

/* An interrupt is off from its start until sysInterruptThreadEOI. GameOS keeps that mark for the number of the line, not for the
 * process: a handler that never gets to its end leaves the line dead for every later process too, until the console restarts
 * (kernel 4.93: bits at 288 of the record of a hardware thread, connecting in 0x82ec does not clear them). So clean_up() waits for
 * finish_interrupts(). The end also gives the new mask to the hypervisor only on hardware thread 0 (0x7e94), so an interrupt
 * thread does not wait for anything: when the emulator has its interrupts off for longer than a moment, a normal thread does
 * the work. */
static u32 hardware_thread(void) { u32 ctrl; __asm__ volatile("mfspr %0,136" : "=r"(ctrl)); return __builtin_clz(ctrl); }
static volatile u32 late[HANDLERS], lates, moved, in_service;
static sys_sem_t late_work;

static void interrupt_entry(void *arg)
{
    u32 n = (u32)PTR(arg);
    s32 busy;
    __sync_fetch_and_add(&in_service, 1);
    for (u32 tries = 0; (busy = sysMutexTryLock(interrupts_off[0])) && tries < 20; tries++)
        for (volatile u32 i = 0; i < 20; i++)
            ;
    if (busy) {
        late[n] = 1;
        lates++;
        sysSemPost(late_work, 1);
    } else {
        handle(n, n);
        sysMutexUnlock(interrupts_off[0]);
    }
    moved += hardware_thread() != 0;
    __sync_fetch_and_sub(&in_service, 1);
    sysInterruptThreadEOI();
}

/* For the end of the process, with all masks closed: waits until no interrupt thread is at work. */
void finish_interrupts(void)
{
    u32 quiet = 0, ms = 0;
    for (; quiet < 10 && ms < 500; ms++) {
        sleep_us(1000);
        quiet = in_service ? 0 : quiet + 1;
    }
    LOG("interrupts end after %u ms, %u still at work\n", (unsigned)ms, (unsigned)in_service);
}

static void late_thread(void *unused)
{
    (void)unused;
    for (;;) {
        sysSemWait(late_work, 0);
        for (u32 n = 1; n < handlers; n++)
            if (__sync_lock_test_and_set(&late[n], 0)) {
                sysMutexLock(interrupts_off[0], 0);
                handle(LOST, n);
                sysMutexUnlock(interrupts_off[0]);
            }
    }
}

static s32 create_tag(u32 spu, u32 class, sys_interrupt_tag_t *tag) { lv2syscall4(150, spu, class, 0, PTR(tag)); return (s32)p1; }

static sys_ppu_thread_t handler_thread[HANDLERS], tasks_id;
/* All masks stay closed until every line is connected. */
static u64 mask_wanted[RAW_SPUS][3];
static int connected;
void interrupt_mask(u32 spu, u32 class, u64 mask)
{
    if (spu < RAW_SPUS && class < 3)
        mask_wanted[spu][class] = mask;
    if (connected) {
        lv2syscall3(151, spu, class, mask);
    }
}

static void connect_line(u32 spu, u32 class)
{
    static char name[] = "SPU interrupt";
    u32 plug = class ? spu + 1 : spu + 0x48, n = handlers++;
    sys_ppu_thread_t thread;
    sys_interrupt_tag_t tag;
    sys_interrupt_thread_handle_t handle;
    s32 a, b, c;
    starts[n].number = n;
    starts[n].plug = plug;
    a = create_tag(spu, class, &tag);
    b = sysThreadCreate(&thread, interrupt_entry, (void *)(uintptr_t)n, 100, 0x4000, THREAD_INTERRUPT, name);
    while (hardware_thread())                               /* see interrupt_entry */
        sleep_us(30);
    c = sysInterruptThreadEstablish(&handle, tag, thread, n);
    handler_thread[n] = thread;
    if (a || b || c || hardware_thread())
        LOG("interrupt %x: %x %x %x on %u\n", (unsigned)plug, (unsigned)a, (unsigned)b, (unsigned)c, (unsigned)hardware_thread());
}

/* A dead number goes to an error line: these never raise an interrupt in a good run. */
static void connect_interrupts(void)
{
    u32 errors = 0;
    for (u32 spu = 0; spu < RAW_SPUS; spu++) {
        for (; errors < RAW_SPUS && next_line_is_dead(); errors++) {
            LOG("interrupt line: dead number\n");
            connect_line(errors, 0);
        }
        connect_line(spu, 2);
    }
    for (; errors < RAW_SPUS; errors++)
        connect_line(errors, 0);
    connected = 1;
    for (u32 spu = 0; spu < RAW_SPUS; spu++)
        for (u32 class = 0; class < 3; class++)
            interrupt_mask(spu, class, mask_wanted[spu][class]);
}

/* Raw SPU, class 2: 152 reads the mask, 154 the status. */
static u64 interrupt_state(u32 call, u32 spu) { u64 value = 0; lv2syscall3(call, spu, 2, PTR(&value)); return value; }

/* The SPU may have stopped before its interrupt was connected, and a line may still get lost (see interrupt_entry). The status
 * stays set then, and the SPU waits. Called every 2 ms. */
void handle_lost_interrupts(void)
{
    static u32 seen[HANDLERS], waits[HANDLERS], lost;
    for (u32 n = 1; n < handlers; n++) {
        u32 spu = starts[n].plug - 1;
        if (spu >= RAW_SPUS)
            continue;
        if (running[n] != seen[n] || late[n] || in_handler[n].depth || !(interrupt_state(154, spu) & interrupt_state(152, spu))) {
            seen[n] = running[n];
            waits[n] = 0;
        } else if (++waits[n] == 2) {
            waits[n] = 0;
            if (lost++ < 50)
                LOG("lost interrupt of SPU %u, its number %u, %u late, %u moved\n", (unsigned)spu, (unsigned)running[n], (unsigned)lates, (unsigned)moved);
            late[n] = 1;
            sysSemPost(late_work, 1);
        }
    }
}

/* --- the timers --- */
__attribute__((used, noinline)) void timer_stack(void)
{
    u64 args[9] = {0}, unused;
    struct context *c = &in_handler[0];
    for (;;) {
        args[8] = PTR(&c->leave_sp);
        emu_call(0x4C49C, args);
        task_switch(&unused, native_sp[0]);
    }
}

__attribute__((used, noinline)) void task_timer_stack(void)
{
    u64 args[9] = {0}, unused;
    for (;;) {
        args[8] = PTR(&in_handler[TASK_TIMER].leave_sp);
        emu_call(0x4C378, args);
        task_switch(&unused, native_sp[TASK_TIMER]);
    }
}

static void timer_thread(void *arg)
{
    u32 cpu_timer = (u32)PTR(arg), n = cpu_timer ? 0 : TASK_TIMER;
    for (;;) {
        while (shutting_down)
            sleep_us(1000000);
        s64 left = (s64)(alarms[cpu_timer] - now());
        if (left > 0 || (cpu_timer && STOPS)) {
            u64 us = left > 0 ? (u64)left / 80 : 20;
            lv2syscall1(141, us > 200 ? 200 : us < 20 ? 20 : us);
            continue;
        }
        sysMutexLock(interrupts_off[cpu_timer], 0);
        if (!(cpu_timer && STOPS) && (s64)(alarms[cpu_timer] - now()) <= 0) {
            alarms[cpu_timer] = now() + 0x7FFFFFFF;
            in_handler[n].depth = 1;
            running[n]++;
            task_switch(&native_sp[n], new_stack(handler_stack[n], STACK, cpu_timer ? timer_stack : task_timer_stack));
            in_handler[n].depth = 0;
        }
        sysMutexUnlock(interrupts_off[cpu_timer]);
    }
}

static sys_ppu_thread_t cpu_id;
static u64 cpu_native_sp;
u32 main_cpu_thread(void) { return (u32)cpu_id; }
u32 tasks_thread(void) { return (u32)tasks_id; }
__attribute__((used, noinline)) void cpu_body(void)
{
    u64 args[9] = {0}, unused;
    LOG("main CPU thread starts\n");
    emu_call(0x4289C, args);
    emu_call(0x1F354, args);
    LOG("main CPU thread runs\n");
    emu_call(0x11D9E4, args);
    LOG("main CPU thread has ended\n");
    task_switch(&unused, cpu_native_sp);
}

static void cpu_thread(void *arg)
{
    (void)arg;
    port_state[2] = port_state[1];
    sysThreadGetId(&cpu_id);
    task_switch(&cpu_native_sp, new_stack(cpu_stack, CPU_STACK, cpu_body));
    sysThreadExit(0);
}

/* Generated code finds out that an address is a hardware register by a memory fault. The emulator's function at 0x2efcc then
 * replaces the instruction by a call to a handler, and the thread repeats it. */
#define FAULT_PARK_US 300                                   /* see fault_thread */
static struct { u32 pc; u64 address; } fault;
static volatile u32 fault_step;                             /* test help: how far fault_thread got */
__attribute__((used, noinline)) void fault_stack(void)
{
    struct context *c = &in_handler[FAULT_HANDLER];
    u64 args[9] = {fault.pc, fault.address}, unused;
    args[8] = PTR(&c->leave_sp);
    emu_call(0x2EFCC, args);
    task_switch(&unused, native_sp[FAULT_HANDLER]);
}

static s32 fault_context(u32 thread, void *to) { lv2syscall2(58, thread, PTR(to)); return (s32)p1; }
static s32 resume(u32 thread) { lv2syscall1(57, thread); return (s32)p1; }

static void log_registers(const u64 *r)
{
    for (u32 i = 0; i < 32; i += 8)
        LOG("  r%u: %llx %llx %llx %llx %llx %llx %llx %llx\n", (unsigned)i, (unsigned long long)r[i], (unsigned long long)r[i + 1],
            (unsigned long long)r[i + 2], (unsigned long long)r[i + 3], (unsigned long long)r[i + 4], (unsigned long long)r[i + 5],
            (unsigned long long)r[i + 6], (unsigned long long)r[i + 7]);
}

/* Test help for the end of a run: where is the PS2's main CPU? Every branch in the generated code becomes a load from PS2
 * address 0, which is no longer mapped by then. The fault report has the registers. */
static volatile u32 sampling;
static void save(const char *name, u32 from, u32 size)
{
    s32 file;
    u64 done;
    if (!sysLv2FsOpen(name, SYS_O_WRONLY | SYS_O_CREAT, &file, 0666, NULL, 0)) {
        sysLv2FsWrite(file, (void *)(uintptr_t)from, size, &done);
        sysLv2FsClose(file);
    }
}

/* Test help: the last requests of the I/O program, and the disc drive. */
void log_drive(void)
{
    log_disc(1);
    LOG("quit flag %x\n", (unsigned)*(volatile uint8_t *)(uintptr_t)0x934161);
    u32 end = requests;                                     /* it keeps counting */
    u64 status = interrupt_state(154, 0), mask = interrupt_state(152, 0);
    LOG("SPU 0 now: status %x, interrupt status %llx, mask %llx\n", (unsigned)U32(SPU_LS(0) + 0x44024), (unsigned long long)status, (unsigned long long)mask);
    for (u32 i = end > REQUESTS ? end - REQUESTS : 0; i < end; i++) {
        struct request *q = &request[i % REQUESTS];
        LOG("  request %u (%u to %u us): %x %08x %08x pc %08x, status %x, message %x\n", (unsigned)i, (unsigned)((q->at - request[end % REQUESTS].at) / 80),
            (unsigned)((q->left - request[end % REQUESTS].at) / 80), (unsigned)q->op, (unsigned)q->address, (unsigned)q->value, (unsigned)q->pc, (unsigned)q->status, (unsigned)q->message);
    }
    for (u32 at = 0xb53a00; at < 0xb53a00 + 0x100; at += 32)
        LOG("  drive registers: %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)U32(at), (unsigned)U32(at + 4), (unsigned)U32(at + 8),
            (unsigned)U32(at + 12), (unsigned)U32(at + 16), (unsigned)U32(at + 20), (unsigned)U32(at + 24), (unsigned)U32(at + 28));
    for (u32 at = 0x2458208; at < 0x2458208 + 0x100; at += 32)
        LOG("  drive: %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)U32(at), (unsigned)U32(at + 4), (unsigned)U32(at + 8),
            (unsigned)U32(at + 12), (unsigned)U32(at + 16), (unsigned)U32(at + 20), (unsigned)U32(at + 24), (unsigned)U32(at + 28));
}

static s32 unmap(u32 at) { u32 block; lv2syscall2(335, at, PTR(&block)); return (s32)p1; }
void sample_cpu(void)
{
    LOG("main CPU: interrupts %s, timer handler %s, fault step %u at %x for %llx, %u faults\n", cpu.ee ? "on" : "off",
        in_handler[0].depth ? "runs" : "idle", (unsigned)fault_step, (unsigned)fault.pc, (unsigned long long)fault.address,
        (unsigned)running[FAULT_HANDLER]);
    for (u32 i = 0; i < 6; i++) {
        LOG("translator lock %llx, wanted %x %x, timer stops %u; traps: main CPU %u at %x call %x inside %d, tasks %u at %x call %x inside %d\n",
            (unsigned long long)U64(0x260A800), (unsigned)U32(0x260A880), (unsigned)U32(0x260AC0C), (unsigned)STOPS,
            (unsigned)last_trap[1].count, (unsigned)last_trap[1].lr, (unsigned)last_trap[1].r11, (int)last_trap[1].inside,
            (unsigned)last_trap[0].count, (unsigned)last_trap[0].lr, (unsigned)last_trap[0].r11, (int)last_trap[0].inside);
        sleep_us(3000);
    }
    static u64 object[192];                                 /* an exception ends a thread without a word */
    if (!thread_object((u32)cpu_id, object)) {
        LOG("last exception of the main CPU thread: type %x at %llx; PS2 program %llx, block check %llx\n", (unsigned)(object[170] >> 32),
            (unsigned long long)object[171], (unsigned long long)object[19 + 14], (unsigned long long)object[19 + 15]);
        LOG("main CPU thread %x: object of %x, state %x, at %llx, MSR %llx, lr %llx, ctr %llx, cr %llx\n", (unsigned)cpu_id, (unsigned)(object[4]),
            (unsigned)(object[7] >> 32), (unsigned long long)object[55], (unsigned long long)object[56], (unsigned long long)object[53],
            (unsigned long long)object[54], (unsigned long long)object[51]);
        log_registers(object + 19);
        save("/dev_hdd0/tmp/port_thread.bin", PTR(object), sizeof object);
    }
    handler_thread[0] = tasks_id;
    for (u32 n = 0; n < HANDLERS; n++)                      /* the same for the tasks and the threads that answer the SPUs */
        if (handler_thread[n] && !thread_object((u32)handler_thread[n], object) && (object[171] || n < 3)) {
            LOG("%s %x, thread %x: last exception type %x at %llx, state %x at %llx, lr %llx, ctr %llx\n", n ? "interrupt" : "tasks", (unsigned)starts[n].plug,
                (unsigned)handler_thread[n], (unsigned)(object[170] >> 32), (unsigned long long)object[171],
                (unsigned)(object[7] >> 32), (unsigned long long)object[55], (unsigned long long)object[53], (unsigned long long)object[54]);
            log_registers(object + 19);
        }
    log_drive();
    for (u32 i = 0; i < 0x180; i += 32)
        LOG("  shared %03x: %016llx %016llx %016llx %016llx\n", (unsigned)i, (unsigned long long)U64(0x757000 + i), (unsigned long long)U64(0x757008 + i),
            (unsigned long long)U64(0x757010 + i), (unsigned long long)U64(0x757018 + i));
    for (u32 i = 0; i < 64; i += 32)
        LOG("  waiting %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)(6000 + i), (unsigned)U32(0x750000 + 6000 + i), (unsigned)U32(0x750004 + 6000 + i),
            (unsigned)U32(0x750008 + 6000 + i), (unsigned)U32(0x75000C + 6000 + i), (unsigned)U32(0x750010 + 6000 + i),
            (unsigned)U32(0x750014 + 6000 + i), (unsigned)U32(0x750018 + 6000 + i), (unsigned)U32(0x75001C + 6000 + i));
    LOG("requests of the IOP program: %u\n", (unsigned)requests);
    LOG("request of the IOP program: %08x %08x %08x %08x\n", (unsigned)U32(SPU_LS(0) + 0x2C090), (unsigned)U32(SPU_LS(0) + 0x2C094),
        (unsigned)U32(SPU_LS(0) + 0x2C098), (unsigned)U32(SPU_LS(0) + 0x2C09C));
    static const struct { u32 from, size; } code[] = {{0x10000000, 0x100000}, {0x11F00000, 0x100000}};
    save("/dev_hdd0/tmp/port_code.bin", code[0].from, code[0].size);
    save("/dev_hdd0/tmp/port_stubs.bin", code[1].from, code[1].size);
    save("/dev_hdd0/tmp/port_vu0code.bin", 0x18000000, 0x20000);
    save("/dev_hdd0/tmp/port_state.bin", 0x748000, 0x10000);
    save("/dev_hdd0/tmp/port_stack.bin", 0x800000, 0x10000);
    save("/dev_hdd0/tmp/port_ram.bin", EE_BASE, 0x800000);
    save("/dev_hdd0/tmp/port_ram2.bin", EE_BASE + 0x1F80000, 0x80000);
    save("/dev_hdd0/tmp/port_iop.bin", IOP_BASE, 0x200000);
    save("/dev_hdd0/tmp/port_timer.bin", PTR(handler_stack), HANDLERS * STACK);
    LOG("timer stack at %x\n", (unsigned)PTR(handler_stack));
    s32 gone = unmap(EE_BASE);
    sampling = 1;
    for (u32 i = 0; i < 2; i++)
        for (u32 a = code[i].from; a < code[i].from + code[i].size; a += 4) {
            u32 w = U32(a), op = w >> 26;
            if (op == 18 || op == 16 || (op == 19 && (w & 0x7FE) == 0x420)) {
                U32(a) = 0x7C20002E;                        /* lwzx r1,0,r0 */
                __asm__ volatile("dcbst 0,%0; sync; icbi 0,%0; isync" : : "r"(a));
            }
        }
    for (u32 i = 0; i < 100 && sampling; i++)
        sleep_us(1000);
    if (sampling)
        LOG("the main CPU is not in generated code, unmap %x\n", (unsigned)gone);
}

static void fault_thread(void *arg)
{
    sys_event_queue_t queue = (u32)PTR(arg);
    sys_event_t e;
    struct { u64 r[32]; u32 cr, unused; u64 xer, lr, ctr, pc; } at;
    for (;;) {
        if (sysEventQueueReceive(queue, &e, 0))
            sysThreadExit(0);
        /* GameOS sends the event before it has parked the thread, and resuming a thread that is not parked is a kernel
         * panic (if it was preempted in between). So this thread has the lowest priority, and waits. */
        lv2syscall1(141, FAULT_PARK_US);
        fault_step = 1;
        u32 address = (u32)e.data_1, thread = (u32)e.data_2, ps2 = address - EE_BASE;
        s32 r = fault_context(thread, &at);
        u32 pc = (u32)at.pc;
        if (ps2 >= 0x20000000u && ps2 < 0x40000000u)        /* the window drops the top bit of 0xa0000000..0xbfffffff */
            ps2 |= 0x80000000u;
        if (sampling) {
            LOG("main CPU at %x, EE program %x, lr %x, ctr %x, cr %x\n", (unsigned)pc, (unsigned)at.r[14], (unsigned)at.lr,
                (unsigned)at.ctr, (unsigned)at.cr);
            log_registers(at.r);
            sampling = 0;
            sysThreadExit(0);
        }
        if (r || thread != (u32)cpu_id || pc < 0x10000000u || pc >= 0x13000000u) {
            LOG("memory fault at %x for address %x (PS2 %x), thread %x, context %x, lr %x\n", (unsigned)pc, (unsigned)address,
                (unsigned)ps2, (unsigned)thread, (unsigned)r, (unsigned)at.lr);
            log_registers(at.r);
            leave("memory fault");
        }
        int lock = cpu.ee;                                  /* else the parked thread has it */
        u32 before = U32(pc);
        fault.pc = pc;
        fault.address = 2ULL << 32 | ps2;
        fault_step = 2;
        if (lock)
            sysMutexLock(interrupts_off[1], 0);
        fault_step = 3;
        if (ps2 >= 0x10002000u && ps2 < 0x10002040u)
            video_flush();
        in_handler[FAULT_HANDLER].depth = 1;
        in_handler[FAULT_HANDLER].ee = 0;
        task_switch(&native_sp[FAULT_HANDLER], new_stack(handler_stack[FAULT_HANDLER], STACK, fault_stack));
        in_handler[FAULT_HANDLER].depth = 0;
        if (lock)
            sysMutexUnlock(interrupts_off[1]);
        fault_step = 4;
        if (running[FAULT_HANDLER]++ < 1000)
            LOG("  register %x used at %x: %08x becomes %08x\n", (unsigned)ps2, (unsigned)pc, (unsigned)before, (unsigned)U32(pc));
        if ((r = resume(thread)) != 0) {
            LOG("resume: %x\n", (unsigned)r);
            leave("memory fault");
        }
        fault_step = 0;
    }
}

static sys_event_queue_t fault_queue;
void stop_fault_reports(void)
{
    LOG("fault reports end: %x\n", (unsigned)sysEventQueueDestroy(fault_queue, 1));
    sleep_us(20000);
}

static void report_faults(void)
{
    sys_event_queue_t queue;
    sys_event_queue_attr_t attr;
    sys_ppu_thread_t thread;
    attr = (sys_event_queue_attr_t){.attr_protocol = SYS_EVENT_QUEUE_PRIO, .type = SYS_EVENT_QUEUE_PPU, .name = "faults"};
    s32 a = sysEventQueueCreate(&queue, &attr, SYS_EVENT_QUEUE_KEY_LOCAL, 16);
    fault_queue = queue;
    lv2syscall2(327, EE_BASE, queue);
    s32 b = (s32)p1;
    s32 c = sysThreadCreate(&thread, fault_thread, (void *)(uintptr_t)queue, 3000, 0x4000, 0, (char *)"memory faults");
    if (a || b || c) {
        LOG("fault reports: %x %x %x\n", (unsigned)a, (unsigned)b, (unsigned)c);
        leave("no fault reports");
    }
}

/* The display's interrupt (0x4c94c in the emulator): a counter and an event for every picture, and for every flip done. */
#define PICTURES U64(0xB28A30 + 8)
#define FLIPS U64(0xB28A30 + 0x10)
void flip_done(void)
{
    FLIPS++;
    send(0x1000000);
}

static void picture_thread(void *arg)
{
    const u64 period = 79800000ULL * 1001 / 60000;          /* 59.94 pictures per second */
    u64 next = now() + period;
    (void)arg;
    for (;; next += period) {
        s64 left = (s64)(next - now());
        if (left > 800)
            sleep_us((u32)((u64)left * 10 / 798));
        PICTURES++;
        send(0x800000);
    }
}

volatile u32 fake_control[0x1000 / 4] __attribute__((aligned(4096)));
#ifndef CONSOLE
/* Test help for RPCS3, which cannot run commands out of a local store: reads the front end's commands without drawing, and
 * writes the reports and labels that the SPU programs wait for. */
static u32 graphics_word(u32 io)
{
    if (io - 0xE010000 < 0x30000)
        return SPU_LS(4) + (io & 0x3FFFF);
    if (io - 0xE040000 < 0x10000)
        return SPU_LS(1) + (io & 0xFFFF);
    return io - 0x4000000 < 0x1700000 ? 0xB4000000 + io - 0x4000000 : 0;
}

static void graphics_stand_in(void *arg)
{
    u32 get = 0, back = 0, told = 0, label = 0, label2 = 0, where = 0xA0300000;
    (void)arg;
    for (;;) {
        u32 put = fake_control[0x40 / 4];
        for (u32 steps = 0; get != put && steps < 100000; steps++) {
            if (!get)
                get = 0xE027000;            /* where the queue starts */
            u32 at = graphics_word(get), w = at ? U32(at) : 0;
            if (!at) {
                if (told++ < 8)
                    LOG("  graphics stand-in: no memory at %x, put %x\n", (unsigned)get, (unsigned)put);
                get = put;
            } else if (w == 0x20000) {
                get = back;
            } else if ((w & 0xE0000003) == 0x20000000) {
                get = w & 0x1FFFFFFC;
            } else if ((w & 3) == 1) {
                get = w & ~3u;
            } else if ((w & 3) == 2) {
                back = get + 4;
                get = w & ~3u;
            } else {
                u32 count = w >> 18 & 0x7FF, method = w & 0x1FFC;
                for (u32 i = 0; i < count; i++) {
                    u32 from = graphics_word(get + 4 + i * 4), v = from ? U32(from) : 0, m = w >> 30 & 1 ? method : method + i * 4, to = 0;
                    if (m == 0x50)
                        fake_control[0x48 / 4] = v;
                    else if (m == 0x64)
                        label = v;
                    else if (m == 0x1D6C)
                        label2 = v;
                    else if (m == 0x1A8)
                        where = v == 0xBAD68000 ? 0xE000000 : 0;
                    else if (m == 0x6C || m == 0x1D70 || m == 0x1D74 || m == 0x1800) {
                        u32 o = m == 0x6C ? label : m == 0x1800 ? v & 0xFFFFFF : label2;
                        to = where == 0xE000000 ? graphics_word(0xE000000 + o) : 0;
                        if (told++ < 60)
                            LOG("  graphics stand-in: %x writes %x at %x (%x)\n", (unsigned)m, (unsigned)v, (unsigned)o, (unsigned)to);
                        if (to && m == 0x1800) {
                            U32(to + 8) = 0;
                            U32(to) = 1;
                            U32(to + 4) = (u32)now() | 1;
                            U32(to + 12) = 0;
                        } else if (to)
                            U32(to) = m == 0x1D70 ? (v & 0xFF00FF00) | (v & 0xFF) << 16 | (v >> 16 & 0xFF) : v;
                    }
                }
                get += 4 + count * 4;
            }
            fake_control[0x44 / 4] = get;
        }
        lv2syscall1(141, 100);
    }
}
#endif

#ifdef TRAP_AFTER
/* Test help for RPCS3: turns the emulator's code into traps, so that the crash report says where the threads are. */
static void trap_everything(void)
{
    LOG("traps\n");
    for (u32 a = TRAP_FROM; a < TRAP_TO; a += 4)
        U32(a) = 0x7FE00008;
}
#endif

/* tools/spudma.py put code into places of the SPU programs that looked unused. Says when something writes there. */
static void check_spu_code(void)
{
    static const struct { u32 image, from, to, save; } place[RAW_SPUS] = {       /* save: 32 bytes that do change */
        {0x1BE0000, 0x3CE00, 0x3E500, 0x3CEC0}, {0x1C7F400, 0x10A00, 0x11060, 0x10A40}, {0x8B4600, 0xAC00, 0xAF10, 0xAC80},
        {0x89A600, 0x19000, 0x19E70, 0x19040},  {0x1C58400, 0x26C00, 0x26F90, 0},
    };
    for (u32 n = 0; n < RAW_SPUS; n++) {
        u32 wrong = 0, first = 0;
        for (u32 a = place[n].from; a < place[n].to; a += 4)
            if (a - place[n].save >= 32 && U32(SPU_LS(n) + a) != U32(place[n].image + a) && !wrong++)
                first = a;
        if (wrong)
            LOG("  SPU %u: %u words of our code overwritten, first at %x\n", (unsigned)n, (unsigned)wrong, (unsigned)first);
    }
}

/* Test help: the stacks of the tasks and of the main CPU thread, two times. The return addresses in them show who waits
 * where; what differs between the two belongs to calls that were made in between. */
void dump_stacks(void)
{
    LOG("stacks: tasks %x, %x each; cpu %x\n", (unsigned)PTR(task_stack), STACK, (unsigned)PTR(cpu_stack));
    for (u32 n = 0; n < 2; n++) {
        s32 file;
        u64 done;
        if (!sysLv2FsOpen(n ? "/dev_hdd0/tmp/port_stacks2.bin" : "/dev_hdd0/tmp/port_stacks1.bin", SYS_O_WRONLY | SYS_O_CREAT, &file,
                          0666, NULL, 0)) {
            sysLv2FsWrite(file, task_stack, 5 * STACK, &done);
            sysLv2FsWrite(file, cpu_stack, sizeof cpu_stack, &done);
            sysLv2FsClose(file);
        }
    }
}

/* Says what runs, for the log. */
static void watch(void *arg)
{
    (void)arg;
    for (u32 n = 0; n < 4; n++) {
        lv2syscall1(141, 2000000);
        LOG("    [drive state %x, command %x, data %x of %x, sent %x now %x, flags %x; channel: %08x %08x %08x %08x, room %08x %08x]\n",
            (unsigned)U32(0x2458208), (unsigned)U32(0x245820C), (unsigned)U32(0x2458208 + 208), (unsigned)U32(0x2458208 + 212),
            (unsigned)U32(0x2458208 + 228), (unsigned)U32(0x2458208 + 224), (unsigned)U32(0x2458208 + 220), (unsigned)U32(SPU_LS(0) + 0x2AFD0),
            (unsigned)U32(SPU_LS(0) + 0x2AFD4), (unsigned)U32(SPU_LS(0) + 0x2AFD8), (unsigned)U32(SPU_LS(0) + 0x2AFDC),
            (unsigned)U32(SPU_LS(0) + 0x2B170), (unsigned)U32(SPU_LS(0) + 0x2B174));
        LOG("[interrupts: %u late, %u moved]\n", (unsigned)lates, (unsigned)moved);
        LOG("[now: task %s, pending %x%08x, timer %u, interrupts", current ? current->name : "none", (unsigned)(pending >> 32),
            (unsigned)pending, (unsigned)running[0]);
        for (u32 i = 1; i < handlers; i++)
            LOG(" %x:%u", (unsigned)starts[i].plug, (unsigned)running[i]);
        for (u32 i = 0; i < 5; i++)
            LOG(" | %s waits %x%08x has %x%08x", task[i].name, (unsigned)(task[i].wait >> 32), (unsigned)task[i].wait,
                (unsigned)(task[i].arrived >> 32), (unsigned)task[i].arrived);
        for (u32 i = 0; i < RAW_SPUS; i++)                  /* status and next instruction of every SPU */
            LOG(" | SPU %u %x at %x", (unsigned)i, (unsigned)U32(0xE0044024 + i * 0x100000), (unsigned)U32(0xE0044034 + i * 0x100000));
        LOG("]\n");
        check_spu_code();
#ifdef TRAP_AFTER
        if (n == TRAP_AFTER)
            trap_everything();
#endif
    }
#ifndef CONSOLE
    dump_spus();
#endif
    sysThreadExit(0);
}

char disc_image[256] = "/game/TESTHIM01/USRDIR/disc.iso";

void run_emulator(void)
{
    sys_mutex_attr_t attr;
    sys_sem_attr_t sem = {.attr_protocol = 2, .attr_pshared = 0x200, .name = "events"};
    sys_ppu_thread_t thread;
    sysMutexAttrInitialize(attr);
    for (u32 i = 0; i < 2; i++)
        if (sysMutexCreate(&interrupts_off[i], &attr))
            leave("no lock");
    if (sysSemCreate(&work, &sem, 0, 0x7FFFFFFF))
        leave("no semaphore");
    port_state[3] = PTR(cpu_stack);
    port_state[4] = PTR(cpu_stack) + sizeof cpu_stack;
    clock_offset = 0;
    /* Generated code has PS2 values in every register. Its helpers take the stack from here (0x37b8 in the original), below
     * the functions that started it. */
    LOG("stacks for helpers: %llx %llx\n", (unsigned long long)U64(0x74F010), (unsigned long long)U64(0x74F7B8));
    U64(0x74F7B8) = PTR(cpu_stack) + CPU_STACK - 0x8000;
    U64(0x74F010) = PTR(cpu_stack) + CPU_STACK - 0x8000;                 /* the same for VU0 programs (0x3010) */
    DEADLINE = alarms[0] = alarms[1] = now() + 0x7FFFFFFF;               /* the handler reads the time as DEADLINE minus the decrementer */
    for (u32 i = 0; i < TASKS; i++)
        task[i].sp = new_stack(task_stack[i], STACK, task_body);
    handlers = 1;
    if (sysSemCreate(&late_work, &sem, 0, 0x7FFFFFFF))
        leave("no second semaphore");
    sysThreadCreate(&thread, late_thread, NULL, 99, 0x4000, 0, (char *)"late interrupts");
    connect_interrupts();
    report_faults();
#ifdef TRAP_AT                                              /* test help for RPCS3: who comes here, and with what registers */
    U32(TRAP_AT) = 0x7FE00008;
#endif
    sysThreadGetId(&tasks_id);
    sysThreadCreate(&thread, watch, NULL, 50, 0x4000, 0, (char *)"watch");
    sysThreadCreate(&thread, picture_thread, NULL, 150, 0x4000, 0, (char *)"pictures");
#ifndef CONSOLE
    sysThreadCreate(&thread, graphics_stand_in, NULL, 200, 0x4000, 0, (char *)"graphics stand-in");
#endif
    sysThreadCreate(&thread, timer_thread, (void *)1, 200, 0x4000, 0, (char *)"timer");
    sysThreadCreate(&thread, timer_thread, (void *)0, 200, 0x4000, 0, (char *)"task timer");
    sysThreadCreate(&thread, cpu_thread, NULL, 1001, 0x4000, 0, (char *)"main CPU");
    U64(0x933F80 + 0x1D8) |= 0x20000000;                    /* launch setting: the image comes from its menu */
    current = next_task();
    task_switch(&scheduler_sp, current->sp);
    leave("all tasks have ended");
}
