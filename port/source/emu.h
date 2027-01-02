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
#define SPU2_BASE 0x88000000u
#define SOUND_BASE 0x88400000u
#define RING_BASE 0x89000000u       /* 16 MiB of drawing data for VU1 */
#define SOUND_READY 0x01000001u     /* first word of the sound program's record for a full buffer */
#define SPU_SHADOW 0x7F000000u      /* SPUs without a raw SPU, see PLACE in tools/spuaddr.py */
#define GS_BASE 0xB4000000u
extern volatile u32 shutting_down;     /* set by clean_up in main.c, stops all threads of the emulator */
#define SPU_LS(n) (0xE0000000u + (n) * 0x100000u)

/* Registers of the emulator at a redirected instruction. trap.S fills it and loads it again afterwards. */
struct frame {
    u64 link_area[0x100 / 8];
    u64 r0, lr, ctr;       /* 0x100 */
    u64 r[32];             /* 0x118: r[n]. r[1] is unused, r[0] only valid in dispatch() */
    u64 cr, xer, back;     /* 0x218; back is in the stub, 12 bytes before the original instruction */
};
_Static_assert(__builtin_offsetof(struct frame, cr) == 0x218, "trap.S and struct frame differ");

/* Interrupt plugs: SPU n has n + 1 for its mailbox class, n + 0x40 for class 1, n + 0x48 for errors. */
#define INTERRUPTS 0x50
extern struct handler { u32 code; } interrupt[INTERRUPTS];

extern u64 port_state[8];

/* files.c, calls.c */
#define FILE_CALLS 0x20
int file_call(struct frame *f, u32 number);
u32 memory(u32 size);
extern char disc_image[];                                   /* sched.c: where the game is */
/* sched.c */
extern volatile u32 fake_control[];                         /* test help, see graphics_stand_in */
#define RAW_SPUS 5
#define SPARE_SPU 5                                         /* a sixth one, for the second graphics back end */
void run_emulator(void) __attribute__((noreturn));
void kernel(struct frame *f, u32 number);
void give_up(const struct frame *f);
u64 msr_of(const struct frame *f);
void set_msr(const struct frame *f, u64 value);
int on_main_cpu_thread(const struct frame *f);
u64 decrementer(int main_cpu);
void set_decrementer(int main_cpu, u64 value);
extern u32 spus;                                            /* calls.c: raw SPUs created so far */
void unknown(const struct frame *f, const char *what, u32 number) __attribute__((noreturn));

void LOG(const char *format, ...);
void leave(const char *why) __attribute__((noreturn));
enum { XMB, AGAIN, MENU };                                  /* what comes next; MENU: the launcher's list of games */
void end_run(int next, const char *why) __attribute__((noreturn));       /* main.c */
u64 emu(u32 code, u64 a, u64 b, u64 c, u64 d);
void flip_done(void);
void sound_start(void);                                     /* sound.c */
void sound_signal(u32 bits);
void sound_played(u32 buffers, int dry);
void audio_stop(void);
void video_start(void);
void video_state(void);
void video_flush(void);
void sound_state(void);
void sound_stop(void);
void graphics_open(void);
s32 graphics_close(void);
void sleep_us(u32 us);
void dump_spus(void);
void dump_stacks(void);
int thread_object(u32 thread, u64 *to);                      /* kernel.c, 1536 bytes */
u64 thread_word(u32 thread, u32 word);                      /* kernel.c: one of its 192 words */
u32 main_cpu_thread(void), tasks_thread(void);              /* sched.c */
int graphics_busy(void);                                    /* graphics.c: commands are waiting */
void profile(const char *leave);                                         /* profile.c, test help */
struct trap_note { u32 lr, r11, count; s32 inside; };        /* last trap of the other thread, of the main CPU's */
extern struct trap_note last_trap[2];
void sample_cpu(void);
void note_status(u32 status);
void handle_lost_interrupts(void);
#define DRIVE_FOLDER "/DRIVE/"                              /* drive.c: a disc in the drive looks like a file in this folder */
int drive_start(char *path, u32 size);
void drive_unlock(void);
void drive_stop(void);
s32 ask_webman(const char *page);
void take_spus(u32 raw);
void give_spus_back(void);
int has_seventh_spu(void);
s32 spare_spu_out(void), spare_spu_back(void);              /* kernel.c: from the SPU threads to the raw SPUs, and back */
extern volatile u32 most_back_ends;                         /* backends.c */
int second_back_end_runs(void);
u32 back_ends(void);
void second_back_end_in(void);
void second_back_end_stop(void);
u32 gamepad_master(void);                                   /* kernel.c */
s64 drive_read(u64 offset, void *at, s32 size);
u64 drive_size(void);
void log_drive_reads(void);
void log_events(void);
void wait_for_disc(void);
void disc_arrived(void);
int next_line_is_dead(void);
void note_message(u32 message);
void finish_interrupts(void);
void interrupt_mask(u32 spu, u32 class, u64 mask);
extern u32 requests;                                        /* of the I/O program, sched.c */
void log_drive(void);
void stop_fault_reports(void);
void graphics_watch(void);
s32 graphics_map(u32 io, u32 address, u32 size, u64 flags);
s32 with_small_pages(s32 (*open)(void));                        /* kernel.c, console only */
s32 map_local_store(u32 context, u32 io, u32 address, u32 size, u64 flags);
s32 graphics_attribute(u32 what, u64 a, u64 b, u64 c, u64 d);
void graphics_connect(void);
u32 graphics_driver_page(void);
u32 graphics_control(void);
s32 graphics_map_once(u32 io, u32 address, u32 size);
void graphics_unmap_once(u32 io, u32 size);
u32 context_number(void);
void audio_start(void);                                     /* audio.c */
void pads_swap(u32 from, u32 to);                            /* pads.c */
void pads_stop(void);
void pads_start(void);                                      /* pads.c */
void display_start(void);                                   /* display.c */
void display_mode_changed(void);
void display_prepare(u32 room);                             /* 1 MiB that nothing uses yet */
u32 display_flip(u32 to, u32 offset);
void display_save(int more);
extern volatile u32 clearing;                               /* calls.c: address in an SPU */
extern volatile u32 quit_wanted;                            /* pads.c: 1 the XMB wants it, 2 the player */
void close_system_menu(void);
extern volatile u32 system_menu;                            /* pads.c: GameOS's own menu is open */
void vector_mode(int like_ps2);                            /* kernel.c, console only */
void patch_load(void);                                     /* patch.c */
void patch_game(void);
void cards_setup(const char *disc);
void cards_save(void);
void log_disc(int all);                                     /* files.c, test help */
#endif
