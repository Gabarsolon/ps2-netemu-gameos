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
| Memory and address space | 0, 1, 2, 7, 69, 73, 74, 95, 97, 98 | drop: the program loader and LV2 do this |
| Performance counters | 140 to 157 | drop |
| Files on a development host (inferred from the arguments: a path and a buffer) | 124, 125, 126, 136 | drop |
| Interrupts | 18, 26, 27, 28, 120, 197 | event queues; 26 reads the 256-bit map of pending interrupts (one use, `0x4c750`: takes 0, returns four words) |
| SPUs | 57, 61, 66, 67, 78, 207 | raw SPU calls 150 to 163 |
| Graphics | 15, 116, 118, 210, 212, 214, 217, 221, 225, 227, 228 | calls 668 to 677 |
| Disc, hard disk, USB | 170 to 172, 174 to 179, 245, 246, 248, 249 | storage and USB calls; files instead of its own file system |
| Virtual serial ports: video mode, system manager | 162 to 166 | `cellVideoOut`, `cellSysutil` |
| Other | 9, 91, 255 | yield; fixed values; leave the process |

32 of the 76 calls go away, and the rest have a counterpart that `ps1_netemu` or a library already uses.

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
  the kernel is patched.
- The extra SPU also belongs to the system's security services. The PS3 developer wiki says that most of them stop
  working while Linux uses it.

So the plan is 6 SPUs: 5 raw and 1 normal thread. The video decoder has to share an SPU, for example by swapping with a
role through the emulator's own save and load code (`0x113108`, `0x1133ec`).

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
  measured. The first try to use them powered off the console (see `test4_spumap`), so this is dropped.

Design for the patch (read from the programs, nothing written yet): every write of a transfer address (`wrch $ch18`)
branches to its own stub, which looks up the new range by the top 4 bits of the address, writes it, and branches back.
That is 6 instructions plus saving two registers.

| Program | Address writes | Special cases |
|---|---|---|
| `spu_iop` | 118 | 8 writes of a fixed high address half (5 trace, 3 EE memory), 11 loaded from memory |
| `spu_spu2` | 143 | 5 list transfers |
| `spu_vu1` | 13 | high half 1 in two places; uses SPU interrupts, so a stub must survive one |
| `spu_eedma` | 75 | |
| graphics front end | 76 | 8 list transfers, 6 more transfers with a command not identified |
| graphics back end | 32 | 2 transfers with a command not identified |
| `spu_ipu` | 47 | |

Open: where the stubs go in each local store. Areas that are zero in the image can be buffers at run time, so an area
counts as free only after its use is understood. The lists and the addresses of other SPUs also need a look.

Each entry moves a whole 256 MiB range, so every target needs its own range that starts at offset 0. The sound buffer at
`0xa0400000` breaks that rule and has to move. SPU programs that use addresses of other SPUs also need the new distance of
`0x100000`.

## Video memory

The emulator allocates `0xf800000` bytes. `ps1_netemu` asks for up to `0xf900000` as a process (`0x12030`), so this should fit.
