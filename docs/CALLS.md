# The emulator's kernel and hypervisor calls

What has to replace each call when `ps2_netemu` runs as a GameOS process. All of this comes from reading the code
(`tools/hvscan.py`, `tools/lv2scan.py`); nothing here has run.

The reference is `ps1_netemu` 4.93, which is already a GameOS process. It uses LV2 calls for raw SPUs (150 to 163), the
graphics chip (668 to 677), storage (600 to 621) and USB (530 to 579), and the libraries `cellAudio` and `cellSysutil`.

## Its own kernel

It sits at `0..0x16000` and is entered with `sc 0`. A negative number in `r11` goes straight on to LV1. The two hardware
threads have different call tables (`0x749398` and `0x749380`).

| Call | Thread | Does | Replacement |
|---|---|---|---|
| 0 | both | returns interrupt depth and task number | value kept by the port |
| 5, 6 | both | interrupts off, restore | a lock shared by everything that acts as an interrupt |
| 0x10 | both | stop with an error | log and leave the process |
| 1, 2 | both | start the scheduler, return from an interrupt | part of the scheduler |
| 3, 4 | both | patches two words of the kernel itself | drop |
| 7 | 0 | wait until one of these event bits arrives | scheduler |
| 8 | 0 | send event bits to all tasks | scheduler |
| 9 | 0 | take event bits without waiting | scheduler |
| 0x11 | 0 | checked copy for the performance counters | drop |
| 0x12 | 0 | command to the disc drive (LV1 248) | storage call 604 |
| 0x13, 0x14 | 0 | block and unblock tasks 11 and 12 around a delay | scheduler |
| 0xa, 0xb | 1 | remove and set traps in the code when the seventh SPU changes its job | same, on the text segment |
| 0xe, 0xf | 1 | stop the EE's event timer, start it with a new deadline | timer kept by the port |
| 0xc | 1 | time left on that timer | same |

Thread 0 runs 8 tasks. Each has a mask of events it waits for and a mask of events that arrived. The kernel always
continues the last task in the table that has one it waits for. Interrupts only set event bits.

The tasks expect that only one of them runs at a time, so eight normal GameOS threads side by side would not be safe.
The plan is one GameOS thread that switches between the tasks itself. Other threads receive the GameOS events and turn
them into event bits.

## LV1 calls

Most of them are made once, by the start function `0x17324`. A new start function replaces it.

| Group | Calls | Replacement |
|---|---|---|
| Memory and address space | 0, 1, 2, 7, 69, 73, 74, 95, 98 | drop: the program loader and LV2 do this |
| Vector mode | 97 | the same call through Cobra, see below |
| Performance counters | 140 to 157 | drop |
| Files on a development host (inferred from the arguments: a path and a buffer) | 124, 125, 126, 136 | drop |
| Interrupts | 18, 26, 27, 28, 120, 197 | event queues; 26 reads the 256-bit map of pending interrupts (one use, `0x4c750`: takes 0, returns four words) |
| SPUs | 57, 61, 66, 67, 78, 207 | raw SPU calls 150 to 163 |
| Graphics | 15, 116, 118, 210, 212, 214, 217, 221, 225, 227, 228 | calls 668 to 677 |
| Disc, hard disk, USB | 170 to 172, 174 to 179, 245, 246, 248, 249 | storage and USB calls; files instead of its own file system |
| Virtual serial ports: video mode, system manager | 162 to 166 | `cellVideoOut`, `cellSysutil` |
| Other | 9, 91, 255 | yield; fixed values; leave the process |

31 of the 76 calls go away, and the rest have a counterpart that `ps1_netemu` or a library already uses.

### Call 97: vector instructions that count like a PS2

`lv1_set_vmx_graphics_mode(1)` at `0x18f08`. **Read** in LV1: it sets bit `0x00080000 << 32` of HID1. Vector instructions then
have no infinity and no NaN; a result that is too large becomes `0x7fffffff`. The PS2 and the SPUs count that way, and the
generated code compares with `0x7fffffff`. **Measured:** without it Richard Burns Rally crashed at the start of the first
driving lesson. A collision box had NaN as its centre, the query returned 1110 hits for a table of 512, and the surplus
overwrote a list. With it the lesson runs. The mode is one setting for all of GameOS, so the port turns it off when it ends.

## SPUs

| Role | Program | SPU |
|---|---|---|
| 0 | `spu_iop` | 0 |
| 1 | `spu_spu2` | 1 |
| 2 | `spu_vu1` | 2 |
| 3 | `spu_eedma` | 3 |
| 4 | graphics, front end | 4 |
| 5 | graphics, back end (`be`) | 5 |
| 6 | `spu_ipu`, video decoder | 6 |
| 7 | graphics, second back end, same program as role 5 | 6 |

Roles 6 and 7 take turns: when a game decodes video, the second back end is saved and stopped, and one back end does
the work alone (`0x11a7d8`, `0x11a8c8`). So the emulator already runs with six SPUs' worth of roles, 0 to 5, except
while the video decoder works.

`ps1_netemu` asks for 6 SPUs, 5 of them raw (call 169 at `0xb3ad0`), and the kernel only accepts fewer raw SPUs than SPUs.
Two problems remain: one role has to run as a normal SPU thread, and video needs a seventh place. The second one could
share an SPU with a role that is idle during video.

**A seventh SPU in GameOS exists, but not for raw SPUs.** Read in the 4.93 kernel, with the counts read from the console:
- There are 6 normal SPUs plus 1 extra. Call 169 (`0x4ade0`) accepts 7 when the process has a system permission.
- The code that hands them out (`0x38328`) adds the extra SPU only when more than 6 are asked for as normal SPU threads,
  and takes it away again when fewer are. Raw SPUs come only from the 6 normal ones, so asking for 7 with any raw SPU is
  accepted but leaves one raw SPU missing. The choice is 7 normal threads, or 6 in total as soon as one is raw.
- The emulator's main CPU code reaches into the SPUs directly, which needs raw SPUs. So the seventh does not help, unless
  the kernel's counts are changed. That works (**measured**, 2027-01-02): the record at `0x80000000003490A8` goes from "6 normal,
  1 extra" to "7 normal, 0 extra", and the extra SPU to the kernel's scheduler. Only memory is changed, not the flash.

**GameOS needs that SPU for itself, for moments.** Measured on 2027-01-02 with `test/test9_seventh_spu`:
- The kernel decrypts programs and system libraries on an SPU of its own (number `0xb` at the hypervisor, object at `0x3ddf48`).
  The hypervisor gives it no turn while the extra SPU exists. The thread `_self_decrypter` then waits for ever. Loading one
  system library was enough to freeze the console at once. With 6 SPUs the same load works.
- This was the cause of the freezes at the end of a game: the XMB had loaded something in the meantime, or the next program was
  loaded while the port still had the SPU.
- All such jobs begin with the function at `0x349d8` (six calls in the kernel). The port puts a branch there
  (`port/source/lend.S`). It gives the extra SPU back before the job, with the same functions and the same lock that call 169
  uses. A thread of the port takes it again when there has been no job for a second. In between the sound program and the
  decoder share an SPU. The branch stays until the console is turned off and does nothing when nobody has the seventh SPU.
- A program must still give the SPU back at its end. When one ended without that, the XMB did not start another program.

**Two more ways to freeze** (measured the same day, by ending the set-up of the port at chosen steps and starting it again):
- *The new SPU never runs.* `0x358c4` in the kernel waits until the hypervisor has put the new SPU on a real one (word `0xf00` of
  its shadow registers becomes 3). It has no time limit, and the caller holds the lock of the SPUs. In about one of ten starts
  that never happened. So `lend.S` makes the SPU itself (`0x3568c`), waits 50 ms at most, removes it again, and the port tries
  again 100 ms later.
- *A thread ends on the seventh SPU.* With the sound program and the decoder both running, ending them and giving the SPU back
  afterwards froze the console at the next program, often the first time. GameOS's own SPU was then on a real one (3) and
  never finished, with no interrupt waiting. Each program alone did not do it. The port now gives the SPU back first. The kernel
  then moves the thread away like it does for a loan, and the threads end on a normal SPU. What exactly stays behind in the SPU
  is not known. Full mailboxes, unread signals, an event mask, a running decrementer and a reservation did not reproduce it.
- The kernel destroys the extra SPU while it is still on a real one. Linux switches it off first (hypervisor call 65), and so does
  `lend.S` now. The state goes from 3 to 0 before the SPU is removed. This alone did not cure the second freeze.

So the port uses 7 SPUs: 5 raw ones and 2 normal threads, one for the sound program and one for the video decoder. While GameOS has
the seventh, both programs share one SPU.

**The second graphics back end** (role 7, measured 2027-01-02, `port/source/backends.c`). In Test Drive Unlimited the one back end was
busy 93 % of the time while the decoder's SPU idled, so the back end held everything else up. Now, like in the original:
- No video for half a second: the sound program and the decoder share SPU 6, and SPU 5 becomes the sixth raw SPU with the second
  back end. The emulator asks for this itself (`0x49dc0` calls `0x11a7d8`), and `0x285b34(2)` loads and starts it. The whole switch
  takes about 0.5 ms.
- A video (more than 16 messages to the decoder in one picture): `0x285b34(1)`, the raw SPU ends, and the decoder has an SPU of its
  own again, 0.15 ms. The original does this when the game touches the decoder's registers. Here it happens once for each picture,
  in place of the question for the number of back ends at `0x49fa4`.
- The front end has the number of back ends at `0x22bc0` and shares the work out. It needed no change.
- The graphics chip sees the local store of SPU 5 from the start, before it is raw: its real address does not change.

| Same scene, pictures a second | one back end | two |
|---|---|---|
| V-RENT, a car in the car park | 34.8 | 38.7 |
| on the road | 35.4 | 43.0 |

Who works at the same moment, with two back ends on the road (measured, `p3`): the front end never lacks input. It works 78 % of the
time, waits for the back ends 14 % and for transfers 8 %. Each back end is busy 92 %, the graphics chip has commands 80 %, and VU1
waits for room 29 %. So the three graphics stages together hold the picture up.

**The graphics stages need no address stubs on the console.** Nearly 6 % of the front end's time was in the stubs of
`tools/spudma.py`, and 4 % of the back ends'. All their addresses are the same in this process: `0xa...` (control registers),
`0xb...`, `0x7...` and `0xe...`. Only the shared page at `0xd0000000` is not. The front end gets that address as a parameter
(`0x205f4` stores it, `0x14d28` adds to it), so the port passes the real one and puts the 68 + 32 original instructions back
(`graphics_without_stubs` in `port/source/main.c`). The order matters: the instructions go back before `0x20588`, which copies the
programs into the SPUs, and the address changes after it, because it writes the parameters. With a stub still in the SPU the front
end waits for ever at `0x14d14`.

**The gain is too small to see (measured):** at the same place 42.6 before and 43.2 after, and 40.3 on average in both long
drives. So the front end's own time does not hold the picture up. The two back ends, busy 92 %, are the next suspects.

What the main CPU does meanwhile (measured on the road and in the car rental): it never sleeps. In about three quarters of the
samples it is in the game's own loop that waits for the end of the drawing (`0x1b40dc` in the game), mostly in the emulator's
handlers that read a register of the DMA program (`0x1231e0` to `0x1233ff`). So the picture is limited by the chain of SPUs, not by
the main CPU. The game waits for an interrupt of VIF1 and compares the word at the DMA address with a marker (`0x1b74c0`).

A thread's state in the kernel (word 7 of its record, upper half): 1 and 2 wait for a hardware thread, 3 runs, 4 sleeps.

What the kernel allows, with the seventh SPU counted as a normal one (measured with `test9`, modes 40 and 41):
- 6 raw SPUs plus 1 for threads work. Raw SPU *n* is the kernel's SPU *n*.
- Call 169 must not take SPU 5 from running threads. For 7 SPUs it uses `0x270178`, which stops one thread and then removes the SPU
  with the lowest number, without a look whether that thread was on it. With two threads at work the console froze at once.
  `0x2702b0` stops all of them first. `lend.S` uses that one (operation 3). 30 of 30 switches worked, with a loan in between.
- The way back, call 169 with (7, 5), is safe.
- A loan takes SPU 6, now the only one of the threads. Call 169 refuses to take the last one, so `lend.S` does the steps itself. Sound
  and decoder stop until the SPU comes back, about a second. The raw SPUs go on.

**The eighth SPU is ruled out.** Forum reports conflict on whether it can be switched on, but Linux still saw 7 after
the setting was changed, and a chip that marks it as defective ignores the setting. The setting is in the system
controller's EEPROM, and developers there warn that writing it can brick the console. Do not write it.

**New addresses.** The code reaches the SPUs at `0x40000000 + n * 0x80000`, inside the new PS2 window. GameOS puts raw
SPUs at `0xe0000000 + n * 0x100000`, with the same layout inside. At least 165 places in 79 functions need the change. The
privileged registers at `0x5006xxxx` (48 places in 10 functions, mostly the switch between roles 6 and 7) do not exist
for a process.

## Address map of each SPU

`0x1128f0` gives every SPU its own segment table (tables at `0x20840`, pairs of SPU address and main CPU address), so the
same address means different memory on each SPU:

| SPU | `0x0` | `0x10000000` | other ranges |
|---|---|---|---|
| 0 `spu_iop` | IOP memory | IOP ROM and scratchpad | `0x2_00000000` EE memory, `0x80000000` `0x70000000`, `0x400_00000000` trace |
| 1 `spu_spu2` | SPU2 memory | | `0xe0000000` sound buffer, `0x20000000` `0x19_00000000`, `0x30000000` `0x16_00000000`, `0xa0000000` `0x80000000` |
| 2 `spu_vu1` | | | `0x1_00000000` `0xc_00000000` |
| 3 `spu_eedma` | EE memory | `0x40_00000000` | `0x80000000` and `0x90000000` scratchpad, `0xb0000000` `0x19_00000000` |
| 4 and 5, graphics | | | `0xb0000000` `0x19_00000000`, `0xa0000000` `0x80000000` |
| 6 `spu_ipu` | EE memory | | `0x80000000` scratchpad, `0xb0000000` `0x19_00000000`, `0xa0000000` `0x80000000` |

All of them see the other SPUs at `0x40000000`; most see `0x17_00000000` at `0xd0000000`.

GameOS gives raw SPUs the map of the process, the same for all. Of two ways out, the first is the plan:

- Patch the SPU programs: they contain 504 writes of a transfer address, and some transfers use lists.
- Write the seven maps into the SPUs' segment registers from the kernel. In LV2 4.93 the object of raw SPU `n` is
  `*(*(0x8000000000349010) + 0x21d8 + 8n)`, its first word points to the SPU object, and `0x35ec0` writes one segment
  entry at `*(SPU object + 0xa8) + 0x61108/0x61118/0x61110` (index, segment, address). The path to the registers is
  measured. The first try to use them powered off the console (see `test/test4_spumap`), so this is dropped.

`tools/spudma.py` does the first one. Its output passes its own checks on the PC and has not run anywhere.

- **Stubs.** Every write of a transfer address (`wrch $ch18`, 504 of them) branches to its own stub of 12 instructions.
  The stub saves two registers, adds an offset from a table of 16 words (chosen by the top 4 bits of the address), writes
  the channel and branches back. No program has asynchronous interrupts, so one save area per program is enough.
- **Lists.** 13 writes start a list transfer; their address is in the local store and stays. Three of the five in
  `spu_spu2` are live and use two bases stored at `0x178dc` and `0x178e4`, which are translated there; the other two are
  in functions that nothing calls. All 8 in the graphics front end point at graphics memory (read from the code that
  builds them), so that memory has to stay at `0xb4000000`. In the PS2 window this is EE address `0x74000000`, where the
  PS2 has nothing.
- **High address halves.** 8 writes in `spu_iop` (5 trace, 3 EE memory) and 2 in `spu_vu1` become no-ops, and the address
  write behind each uses its own table. 13 more in `spu_iop` load the high half from `0x2b090..0x2b130`, which is zero in
  the image and which no instruction found so far writes. They are unchanged.
- **Sound buffer.** `spu_spu2` builds it at `0xe0000000`, now the address of the SPUs. Two constants (`0x92a0`, `0x9598`)
  change to `0xf0000000`, and the table turns that into `0x88400000`.

| Program | Stubs | Where in the local store | Why that place is free (read) |
|---|---|---|---|
| `spu_iop` | 118 | `0x3ce00..0x3e500` | behind the last variable; the stack comes down from the top, the deepest call chain found needs 448 bytes |
| `spu_spu2` | 140 | `0x38400..0x39ea0` | the program itself checks that it ends below `0x3f000` and leaves the rest to the stack |
| `spu_eedma` | 75 | `0x19000..0x19e70` | zero padding in front of an aligned buffer |
| `spu_vu1` | 13 | `0xac00..0xaf10` | zero padding in front of an aligned buffer |
| graphics front end | 68 | `0x26c00..0x26f90` | behind the program and its stack, in front of the command queue at `0x27000`; short stubs, see below |
| graphics back end | 32 | `0x10a00..0x11060` | between the last table and an aligned buffer |
| `spu_ipu` | 47 | `0x3a300..0x3ac30` | behind the program; nothing refers to it |

The first version of the front end's stubs reached `0x27920`, into the command queue that the graphics chip reads. The main
CPU passes that place as a parameter (`0x28cacc`), so nothing in the SPU program shows it. The stubs now use registers 117 to
120, which the program never uses, and share one routine.

An address that is computed at run time could still reach one of these places. `check_spu_code` in `port/source/sched.c`
compares them with the image while the emulator runs. The first runs should compare the stubs with
the original image.

The programs that grow move to a new segment at `0x1be0000` (0.92 MiB), and the emulator's pointer table follows. The
old copies stay in the data segment for now.

Still open:
- The new places of RSX memory, the VU1 ring (`0xc_00000000`), `0x16_00000000`, `0x17_00000000` and the trace. The tool
  prints the table words to fill in. Until then such a transfer goes to `0xf0000000`, where it stops with an error.
- EE DMA to VU0 memory (`0x40_01004000`): four 4 KiB mirrors, which a process cannot map. It stops with an error too.
- Whether the main CPU hands an SPU an address that `ps2window.py` has already moved.

## Video memory

The emulator allocates `0xf800000` bytes. A process gets them (measured). `ps1_netemu` asks for up to `0xf900000` as a process (`0x12030`); that is
video memory and depends on the SDK version, it does not show that `ps1_netemu` gets more main memory.

## State of the port program (early 2027-01-01, RPCS3 only; for later results see "On the console")

`port/` holds the start function and the GameOS side of all calls. `tools/kcalls.py` redirects the calls, `tools/merge.py`
joins both programs. The whole set-up passes, five SPU programs run, and the emulator's menu task sends its first graphics
commands. The main CPU thread waits for the launch settings, so no PS2 code has run yet.

- **Tasks** (`sched.c`): SYS, VRC, MECHA, HDD and UI. USB and Bluetooth stay with GameOS. Event waits and sends work.
  Interrupts and the timer are written, but none has fired yet.
- **Files** (`files.c`): the emulator's own file layer answers through GameOS. The disc image is a plain file.
- **Left out at that time:** the video decoder (`0x1fc38`). It works since; see "What works".
- **Console build** (`-DCONSOLE=1`): `kernel.c` opens the graphics context with 64 KiB pages and maps the local store of
  `spu_fe`, so the real graphics registers replace `fake_control`. It changes the instruction at `0x80000000000ebd88` for
  the length of one call. A run ends by itself after 20 seconds.
  A digit in `USRDIR/port.stage` ends a run early: 0 program loaded, 1 memory and graphics, 2 constructors, 3 and 4 set-up,
  9 everything.
  A second digit is a pause after every log line of the second set-up part (units of 0.5 s), an "r" after it gives the front
  end the real graphics registers.
  **Measured on 2027-01-01:** the whole set-up runs, 5 raw SPUs work, 6 MiB of memory stay free, and the run ends back in
  the XMB. The graphics chip executes the front end's commands out of its local store (`put` = `get` = `0xe027040`). At the
  end the local stores of all five SPUs are the same as in RPCS3, word for word, apart from the table entry for the graphics
  registers. What it took:
  - Program headers at the front of the ELF. At the end they made the signed header 13 MB long, and the console froze.
  - `0x285890` builds the address of the graphics labels (`0xa0040000`) with `subis`. It needed the new address too.
  - One unexplained freeze in stage 4, when the run ended right after it. Since then the port waits until the graphics chip
    is idle before it closes the context.
  - While the port runs, webMAN sometimes does not answer for half a minute. That is not a freeze.
- **Test help, to be removed:** `back_end_stand_in` accepts graphics blocks without drawing, and `fake_control` stands in
  for the graphics registers that `spu_fe` uses.

### What blocks graphics

1. The back end needs a sixth SPU that other SPUs and the main CPU can reach.
2. The graphics chip has to read and write the local stores of the two graphics SPUs: `spu_fe` keeps its command queue
   there. GameOS call 672 only accepts main memory.

Two ways:

| | Kernel | SPU programs |
|---|---|---|
| Sixth SPU | change one comparison of call 169 | run the back end as an SPU thread and copy its inbox |
| Local stores for the graphics chip | hypervisor call 221, as the emulator does itself | copy queue and buffers to main memory |
| Cost | needs custom firmware, temporary until a restart | much more patching, extra copies |
| Test in RPCS3 | no | yes |

**Tried on the console on 2027-01-01 (`test/test5_rawspu6`), no kernel panic:**

- **Sixth raw SPU: refused.** With the comparison at `0x800000000004ae78` changed from `409d0020` (`ble`) to `419c0020`
  (`blt`), call 169 gets further and then answers `0x8001000a` (busy). Three SPU thread groups of the system each need one
  normal SPU, and `0x38328` keeps enough SPUs for them. Dropped: getting past that check would leave those groups without
  an SPU. So 5 SPUs are raw and one role has to run as an SPU thread. It should be a role whose local store the graphics
  chip does not use, which leaves IOP, SPU2, VU1 and EE DMA. Not designed yet.
  The choice fell on `spu2` (sound and picture), see "On the console" below.
- **Local stores for the graphics chip: works.** Call 221 is reachable through call 10 but at first refused the local store, because
  GameOS opens its graphics contexts with 1 MiB pages. 64 KiB pages need flag bit 2, which call 670 removes with the
  instruction at `0x80000000000ebd88`. With `549b0536` changed to `549b053e` during call 670, the mapping is
  accepted. Copies out of SPU 4 and into it and commands read from it are all right (measured).

## On the console (2027-01-01, measured unless marked)

The port boots a PS2 disc image on a 4.93 CEX console, and the game runs at about 50 flips a second.

### The TV
- GameOS accepts flips by address (attribute `0x102`, commands `0x4E920` and `0x4E924`) and counts them, but the TV stays black.
  `test/test6_display` narrowed this down: context flags, memory size, attributes `0x104` and `0x10a` and call 677 make no
  difference. A picture came only with the flip of Sony's library.
- That flip (read in `libgcm_sys`) queues a registered picture with `0x4E944 = number` and then shows it with
  `0x4E924 = 0x80000000 | context << 8 | 0xf` (`0xf`: the one queued last). It uses output 1 only. The context is the
  handle xor `0x55555555`. The XMB has context 0, so a program's first context is 1.
- The emulator chooses its mode from the TV's abilities at `*(0x74DBD0) + 0x1C` (read): `0x200` is 720p at 50 Hz, `0x1000` at 60 Hz.
- **CRT TVs (modes read; 576i measured on 2027-01-02 on a CRT at AV MULTI OUT):** the port used to offer 720p only, whatever the XMB was
  set to. The emulator's ten modes (`0x1173d4`) are 0: 480i, 1: 480p, 2: 576i, 3: none, 4 and 5: 720p at 60 and 50 Hz, 6 to 9: 1080. In the
  TV's abilities the low four bits stand for 480 lines and the next four for 576. When the XMB has 480 or 576 lines, the port now
  offers all four bits of that height and nothing else (`0xf` or `0xf0`), so the TV mode is set once and stays.
  Changing the mode while the emulator runs (576, 480, 576 lines) leaves the TV black, although it changes to 60 Hz and the emulator
  goes on drawing and flipping (measured twice). Repeating the handshake of `display_prepare` in the emulator's own queue after the
  change stops the graphics chip, also for later starts, until a power cycle. So an NTSC game on a TV with 576 lines runs at 50 Hz.
  Modes 0 and 2 are 640 wide in the emulator, GameOS's are 720: the last 80 columns showed old memory and flickered. `tools/kcalls.py`
  makes them 720, and the picture fills the screen.
- The capture card mutes its picture at every mode change. A black capture alone proves nothing.
- Reading the chip's display registers with the hypervisor peek of webMAN's system call page crashes the console.

### The SPU thread
- With 5 raw SPUs one of the 6 is left for a thread. It runs `spu2`, whose local store the graphics chip does not use. The
  original program runs unchanged apart from the patches in `tools/spuglue.py`; signals and mailboxes go through main memory.
- The kernel expects 24 bytes per segment in `sysSpuThreadInitialize`: type, address, size, padding, source at `+0x10`, padding.
  The SDK's structure lacks the first padding, and the kernel then loads from address 0. The group stays in the waiting state.
- The picture signals at `0x49958` and `0x499E0` go to the SPU in `*(0xB53000)`, which is SPU 0, not to `spu2`.

### Gamepads
- `port/source/pads.c` replaces the USB and Bluetooth code. The records at `*(0x2456618)` take the button array of
  `cellPadGetData` almost unchanged (read at `0xbc168`).
- Without a connected gamepad the emulator stops the game and shows "Press the PS button."

## What works (2027-01-01, on the console)

**Measured** with Richard Burns Rally (PAL), all through webMAN's virtual gamepad and a capture card:
- logos, the full intro video with sound, menus, and driving in the first lesson at about 50 pictures per second;
- the emulator's own menu: Controller Settings, Configuration (L2H Improvement, Force Flip Field, EE Cyclerate, NO BLUR),
  Reset Game and its question. Reset Game restarts the port in place.

### The video decoder's output address
The main CPU writes the address (`0xd0`) and the length (`0xe0`) of the decoder's output straight into the local store
(`0x29898`, `0x298f8`), without a signal, while the decoder is idle. The decoder changes both itself later. The glue in
`port/spu/video.c` copies them only when the signal that starts the output (`0x90`) arrives.

### Interrupts of raw SPUs
**Read** in the kernel (4.93):
- `0x8728` connects every one of these interrupts to hardware thread 0. Each gets the lowest free number.
- An interrupt is off while its thread works. The mark for that is a bit at `+288` of the record of the hardware thread
  (two records of 640 bytes). Only the end of the interrupt, system call 88 (`0x92c8`, then `0x8098`), clears it. Connecting
  (`0x82ec`) and disconnecting (`0x81b0`) do not.
- The end calls `0x7e94`, which gives the new mask to the hypervisor. On the other hardware thread it returns without that,
  and the interrupt stays off until something else ends an interrupt on hardware thread 0.

**Measured:** in some runs SPU 0 waited for ever with its status set (`0x12`) and its mask open (`7`). The line was dead for the
whole run. The bit of number 21 was set then, and it was still set after the program had ended and the number was free.

The reason was the end of the run before. A handler at work during the shutdown made a call of the emulator, and the port blocks
all of these from that moment on. So its interrupt never ended, and the next run got the dead number. Now the port closes the
masks and waits for the handlers first. After a crash only a restart of the console clears the bit. So before it connects a line,
the port looks at the bit of the next free number (numbers given out: `+224`) and gives a dead one to an error line, which never
raises an interrupt in a good run.

**Assumed:** a line that stopped in the middle of a game had the other reason, an end on hardware thread 1. So an interrupt
thread of the port does not wait: no blocking lock, no write to a file. `mfspr 136` tells a program where it runs (leading
zeros: 0 or 1).

### Memory cards
**Read:**
- The settings record `0xb46100` holds the path of the card file: slot 1 at `+0x22e0`, slot 2 at `+0x23e0`. The path has to start with
  `/savedata/vmc/`, otherwise changes stay in memory.
- The image is `0x840000` bytes, 16384 pages of 528 bytes with their check bytes (`.VM2`), at `0xb5c510 + slot * 0x840140`. It goes
  back to the file one second after the last change (`0x128ccc`).
- `0x137af8` opens the console's encryption device (bus 4, device 0) for encrypted cards. Each change of a card also marks the changed
  blocks in the buffer of that device (`0x137534`), even for a raw card. GameOS keeps the device for itself, so the port provides
  the buffer. Without it the first erase command faults at `0x13757c`.

The port makes one card for each game, `/dev_hdd0/savedata/vmc/<name of the image>.VM2`. A new one is erased (all `0xff`), and the
game offers to format it.

### Disc drive
**Measured** with `test/test8_disc`:
- Opening the drive (call 600, device `0x0101000000000006`) and asking for its size (609) work in any program. Reading (602) fails
  with `8001002f`, and files under `/dev_bdvd` cannot be read either, even by webMAN. It works again in the XMB. So starting a
  program takes away the access profile that the XMB reads discs with.
- Call 864 with `0x5004, 0x29` sets that profile. A program gets `80010505` from it. The same call from the XMB process succeeds, and
  the program can read from then on. webMAN's page `/syscall.ps3?864|0x5004|0x29` makes it, and the port asks for it through
  `127.0.0.1`.
- A burned DVD: 4.7 MiB/s near the start, 8 MiB/s near the end, 130 ms for a jump anywhere, 50 ms for a near one. Single sectors
  reach 1.5 MiB/s only, so the port reads 32 KiB at a time.

**Measured:** GameOS needs memory of its own for a read of 32 KiB. When the program has taken nearly all of it, single sectors still
work, and larger reads end with `80010001`. So the cache gets smaller (down to 512 KiB) until 384 KiB stay free.

The meaning of `0x29` comes from Cobra's source ("current 0x29 profile"). The emulator asks for one sector at a time. `drive.c` reads
ahead into a cache, and the other tasks run while one waits, on the event of the original's disk driver (`0x40000000`).

`port.disc` holds the choice made in the list: `drive` or the path of an image. The list shows the disc type that Cobra reports
(`ff61` is a PS2 DVD). PS2 CDs are not supported yet.

### Gamepads and the menus
- The emulator's menu reads the same records as the game. A byte at `0x1a` of a record opens it. The original sets it from the
  PS button.
- **Measured:** `ioPadGetData` does not show the PS button of a real gamepad. The kernel's own report does: call 500 (type 1, port,
  address for the handle) opens it, call 502 (handle, `0x82`, buffer, size) reads it, call 501 closes it. It holds the same 16 bit
  values as `ioPadGetData`, with the PS button as `0x100` in the third one. **Read:** the kernel turns `0x82` into `0xff`, the raw
  report, without the check of who may read it. **Measured:** a report is new only once, no matter who reads it. With both ways in
  use `ioPadGetData` gets nothing. So the port takes all buttons from the report.
- **Measured:** when GameOS sees the PS button it opens its own menu, too (events `0x121` and `0x131`), and keeps the gamepads for
  it: `info` of `ioPadGetInfo2` becomes 1 and `ioPadGetData` stays empty. That menu does not appear on the screen and the game runs
  on behind it. `ATTRIBUTE` 0x10 in PARAM.SFO changes nothing. **Assumed:** the menu needs an SPU, and the port holds six of them,
  five as raw SPUs that GameOS cannot interrupt. The reports go on. Call 509 with the XMB's process ID gives the gamepads back.
  Only the XMB may make this call, so the port asks webMAN for it.
- **Measured (2027-01-02):** GameOS opens that hidden menu only in some runs. When it does, the menu is still open after the game and
  covers the list, and GameOS tells the new program nothing about it. A press of the PS button closes it. So the port leaves the
  file `port.menu`, and the list has webMAN press the button. GameOS also draws its menu into the program's own pictures and leaves
  them black, so the list fills them again afterwards.
- "Reassign the Controller" calls `0xbcb98`, which swaps two records and then sets the lights through the emulator's own USB code
  (`0xd0844`, `0xd0920`, `0xd09fc`). That waits for ever and takes so much time that webMAN hardly answers. The port makes the swap.
  "Turn Off the Controller" (`0xba970`) leads to the same code and does nothing now.
- The first gamepad to press a button becomes player 1. GameOS keeps webMAN's virtual gamepad in first place after its use.
- **Assumed:** `ps1_netemu` does not have the problem because the XMB knows that it has started the PS1 emulator. Starting the
  port in its place through Cobra's path mapping would give the same, without a change to `dev_flash`. Not tried.
- `0x1123b8` ends the emulator. Its argument: 1 quit, 2 turn off, 3 reset, 0x81 and above an error. The port answers it.

### Starting
- The XMB entry made by copying files over FTP fails with `80010006`. A package with a small launcher (`port/launcher`)
  works: the launcher starts `PORT.SELF`.
- **Measured (2027-01-02):** the console freezes at times while GameOS loads a program. It has nothing to do with the port: a program
  of 80 KB that only starts itself again froze it, too. The cause is a plugin, `crt_ps1_auto.sprx` of CRT Toolset 1.7.0, which asks
  Cobra for the list of processes every 5 seconds. In a loop the port froze after 15 to 25 starts with the plugin. Without it 300
  starts in a row worked. **Read** (in the source of PS3HEN, which has the same function as Cobra): `ps3mapi_get_all_processes_pid`
  walks the kernel's table of processes without a lock. **Assumed:** it meets a process that is only half set up or already gone.
  Another sign of it (assumed, seen once): the XMB stays black while it starts the list, and webMAN still answers.

### Known faults
- When the emulator gives up inside an interrupt handler, call 161 for that SPU never returns.

### The video decoder's messages
Measured on 2027-01-02 with the intro of Test Drive Unlimited: 675 pictures, 27 s, on average 31 KB each, 14 KB of that padding.
- The game's library reads padding and skipped pictures byte by byte with command 4 of the decoder. Each one was a message to the
  SPU and back, 1.9 to 3 µs. Above about 1.3 µs the library never catches up once it is late: it then shows one new picture every
  1.4 s and the sound repeats its buffer. More SPU time does not help, the decoder works for an eighth of the time.
- **Messages:** the SPU writes each answer as whole lines of 128 bytes with `PUTLLC` and watches for commands with `GETLLAR`
  (`port/spu/video.c`). The line with the results has to go first, because the library reads the result before the counter.
- **Look-ahead:** with each answer to command 4 go the next 64 bits of the stream. `port/source/ipu.S` answers the following
  commands 4 on the main CPU and sends the sum of the bits with the next message. `tools/merge.py` puts this code at `0x17000`, where
  the emulator's old kernel has page table code that never runs here.
- The position and control registers must stay live: at the start of a stream the library reads them until the input buffer fills.
- After a write the generated code expects the address of the PS2 memory in `r0`, `2 << 29` here (the original has `2 << 32`).
- **Result:** the whole film in 27 s, no repeats in the sound, 20 to 25 new pictures per second.

### The log
Writing the log to the hard disk from two threads at once once produced a file of 4 GB when the disk was slow. Now the end of a run
waits for the log thread.
