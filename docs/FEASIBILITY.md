# Feasibility

Addresses refer to one `ps2_netemu` build: ELF entry `0x14`, TOC `0x751280`, SELF SHA-256 starting `bad3e45c9a81f257`.
**Read** means found in the file with the tools here or by disassembly. **Assumed** means general PS3
knowledge that this project has not checked.

## The two emulators are different kinds of program

| | `ps1_netemu` | `ps2_netemu` |
|---|---|---|
| SELF type (read) | 4, application | 3, LV2 |
| Load address (read) | `0x10000` | `0` |
| Runs | as a process under GameOS | in place of GameOS, with its own small kernel |

Changing the SELF type is therefore not enough. The emulator owns the page table, exception vectors,
SPUs, GPU and disk, and all of that must come from GameOS instead.

## What it takes from the machine (read)

- 76 different LV1 calls. Most main-code calls pass through its own kernel at `0x0..0x16000`.
- The kernel also uses `rfid`, `slbmte`, `mtmsrd` and similar instructions. The main code reads the MSR in
  58 places and has a few `mtmsrd`, `slbia` and decrementer accesses.
- It creates its own address space (`0x17b50`) and writes page table entries itself (`FUN_00016790`).
- It creates 7 logical SPEs (loop at `0x1139f0..0x113ab8`).
- It asks for `0xF800000` (248 MiB) of video memory (`0x1c8a4`).

## Obstacles

### 1. Addresses
The names in `tools/memmap.py` belong to **virtual** addresses. Programs use **effective** addresses, and the
emulator connects the two with a segment map (read: table at `0x934238`, 35 records, loaded by the loop at
`0x17ed8`; two more segments follow at `0x17efc`). `tools/highaddr.py` prints it. In effective addresses:

| What | Effective address | Reachable by a process? |
|---|---|---|
| Emulator image | `0..0x3175478` | from `0x10000` up; the main code starts at `0x16000` |
| EE code cache | `0x10000000`, 48 MiB | below 4 GiB, but see "Generated code" |
| EE block lookup tables | `0x20000000`, 32 MiB, and `0x2fc00000`, 4 MiB | below 4 GiB |
| PS2 main processor (EE) address space | `0x2_00000000..0x2_ffffffff` | no |
| PS2 I/O processor (IOP) address space | `0x4_00000000`, registers at `0x4_a0000000` and `0x4_b0000000` | only the first 512 MiB |
| SPU2 memory, sound buffer | `0x6_00000000`, `0x8_00000000` | no |
| Scratch area at the very top ("negmem") | last 64 KiB before 2^64 | no |

**EE window.** The whole 32-bit PS2 address space is laid out flat, so cached, uncached and kernel mirrors of the
same memory are separate segments with the same backing. The fixed code builds these addresses in 326 places.

**What the recompiler emits (read).** Each PowerPC instruction has its own small encoder function, for example
`lwbrx` at `0x1b33d0`. A PS2 `LW` (`0x1491b0`) becomes:

```
addi   t, rs, imm
rldicl t, t, 0, 32      clear the upper half
lwbrx  rt, t, r0        r0 = 0x2_00000000
```

The decompiled code shows 21 functions that emit accesses with base `r0`, and 10 with base `r1` for the IOP.
This is a lower bound. The handlers checked emit the `rldicl` as its own step. An `rlwinm` with a mask could take
its place at no cost in instructions, which would bring the access below 4 GiB.

**A layout that fits.** `tools/window.py` checks which PS2 ranges would share a page:

| Bits kept | Window | Result |
|---|---|---|
| 29 | 512 MiB | scratchpad and a RAM mirror land on hardware registers |
| 30 | 1 GiB | scratchpad `0x70000000` lands on the kernel's view of the registers, `0xb0000000` |
| 31 | 2 GiB | no overlaps, if the first MiB of the RAM mirror at `0x30000000` stays unmapped |

With 31 bits the last thing needed is the scratchpad page, so the window takes 1.75 GiB plus 64 KiB. Video memory
starts at `0xc0000000`, so the window has to start at `0x4fff0000` or lower.

The list of ranges comes from the PS2's address map and from `tools/eeaddr.py`, which reads the addresses used by
four BIOS versions and eight games. It only sees addresses that are constants in the code. Games do use
`0xb0001000`, which rules out 30 bits. Two things are open: whether anything needs the first MiB at `0x30000000` or
kernel-view registers at `0xb1000000`, and what a stray access to the unused parts of the window should do.

**Moving to that window.** `tools/ps2window.py` takes the output of `rebase.py` and changes the code to this map
(checked on the PC, not run):

| Space | Old address | New address | Address bits kept |
|---|---|---|---|
| EE | `0x2_00000000` | `0x40000000..0xbfffffff` | 31 |
| EE scratchpad, inside it | `0x2_70000000` | `0xb0000000` | offset only |
| IOP | `0x4_00000000` | `0x80000000..0x9fffffff` | 29 |
| SPU2 memory | `0x6_00000000` | `0xa0000000` | |
| Sound buffer | `0x8_00000000` | `0xa0400000` | |

The last three sit in EE addresses `0x40000000..0x6fffffff`, where the PS2 has nothing. A game that goes there by
mistake would reach them instead of causing a fault.

What changes (counts from its output):

- Generated code: 26 places in the recompiler that emit the clean-up in front of a PS2 access now keep 31 bits. The
  generated access gets no extra instruction.
- C code: 268 places that build a base, and the accesses that use them. `or` becomes `add`, because the address bits can
  now overlap the base.
- Hardware registers: the handlers expect addresses like `0xb0003000`. With 31 bits that arrives as `0x30003000`, so
  the top bit is put back first.
- Where a pointer is turned back into a PS2 address (the IOP's USB lists, DMA address registers), the new base is taken
  off.
- 8 fixed-address accesses with a small index register, which `fixedaddr.py` does not see and `rebase.py` left as they were.

`tools/lockstep.py` checks both patchers together. It runs the original and the patched code side by side along random
paths with random data, and compares every load, store, compare and call. It executed 4179 of the 4270 changed
instructions. It reports 70 differences. The ones examined come from random values the emulator would not
produce, or are meant to be there. It found mistakes while the patch was written, for example DMA addresses written back with the base
still in them.

What this does not prove:

- Of the 91 instructions it did not reach, 22 belong to the window change and were compared by eye. The others come from
  `rebase.py` and have only its own check.
- Emitted code was judged by the arguments given to the encoders. No generated code has been looked at yet.
- SPU programs use their own address maps, which GameOS does not provide. See "Address map of each SPU" in
  [CALLS.md](CALLS.md).
- Code that belongs to the emulator's own kernel still uses the old addresses. It has to be replaced anyway.
- The data memory of the vector unit is no longer mapped at `0x11004000` for the EE. Handlers do those accesses (see
  "VU0's data memory" below). An SPU transfer to that address would find no page.
- The IOP's cache control register `0xfffe0130` arrives as `0x1ffe0130`. Its handler has to know.

**Fixed addresses.** 3055 loads and stores in the main code use an address just below zero without a base register,
such as `std r5,-0x66b8(0)`, and 195 use `0..0x7fff`. A process can map neither. `tools/rebase.py` moves both areas to
`0x74e930..0x758000`, which the image leaves empty, and gives each access a base register (checked on the PC, not run):

| Old address | New address | From `r12 = 0x750000` |
|---|---|---|
| `-0x8000..-1` | `0x750000..0x757fff` | `0..0x7fff` |
| `0x3000..0x38ff` | `0x74f000..0x74f8ff` | `-0x1000..-0x701` |
| below `0x1000` | none | 75 accesses that crash on purpose after a failed check |

The base must end in `0000`. The recompilers take the low 16 bits of a pointer as the displacement of the instruction
they emit, and with this base those bits stay right.

What the patcher changes (counts from its output):

- 471 accesses go through `r2`, which holds the TOC `0x751280` in C code, and 2678 through `r12`.
- 186 addresses built with `li` become `addi` with the same base.
- 26 stubs that restore registers after C code set `r12` first, in the place where they used to load it.
- 28 accesses, mostly in the hand-written code at `0x186780..0x187c48`, take a detour through the unused end of the
  text segment, because `r12` has to be set there first.
- 155 pointers in the TOC, the constants page and two stack tops in it are moved.
- `r12` leaves the recompilers' register pools: `r1..r12` for the EE and IOP, `r3..r12` for VU0. One register less
  costs some speed; how much is not known. The other registers are taken: in EE code `r0` is the base of PS2 memory,
  `r13` counts cycles, `r14` is the program counter, `r15` the address of a hardware access, and `r16..r31` appear to
  hold PS2 registers permanently.
- 14 encoders and 49 calls that emit `li` now make generated code use `r12`. Vector loads and stores get their address
  either that way or from the moved pointers.

The patcher then reads its output back. It checks that no fixed access without a base register is left except the 75
(8 more use a small index register; `ps2window.py` moves those), that each changed one is
the same instruction reaching the moved address, and that its base register is set on every path the tool can follow.
What this does not prove:

- For about 700 of the accesses the state of the registers at the start is a guess from the surrounding function.
- The emulator's own kernel code below `0x16000` is untouched. It has to be replaced anyway.
- The changes to the recompilers follow from reading them. No generated code has been looked at yet.

The page at `-0x2000` looks like device registers because it is accessed byte-reversed. It is memory: the value of a
hardware register access is passed through it in PS2 byte order (read).

### 2. Memory
The image and the fixed objects need 220.8 MiB, before USB, disk and stack buffers. A GameOS game process
gets 213 MiB (measured, see below). That is at least 7.8 MiB too much. Candidates (sizes read, effect not tested):

| Part | Size | Idea |
|---|---|---|
| EE code cache | 48 MiB | done: 32 MiB, see below |
| EE block lookup table | 32 MiB | one 32-bit entry for each instruction in PS2 RAM; smaller only with a different lookup |
| Uninitialised data | 38.3 MiB | done: 8.2 MiB of it is never used, see below. More may go with the USB and disk code |
| `SGSXdr` | 23 MiB | purpose not known |

`tools/ram.py` saves 24.2 MiB (checked on the PC, not run). That leaves 196.6 MiB, 16.4 MiB below the limit, for
stacks, libraries and what the port itself adds:

- **Code cache, 16 MiB.** The cache is two areas on one free list, and the setup no longer adds the second. Before it
  translates code, the emulator goes round the cache and drops the oldest translations until the new one fits
  (`0x181b44`). A smaller cache means that games with a lot of code translate some of it again. How often is unknown.
- **Memory card buffer, 8.2 MiB.** `0x1bdc7a0` to `0x241c7a0` is used only by the function `0x1289f0`, which nothing calls.
  The data segment is split around it.

### 3. SPUs
It creates 7; GameOS gives a process 6, of which 5 can be raw. The seventh is shared by the video decoder and a second
graphics helper, and the emulator can already work without that helper. What is missing is a place for the video decoder.
The kernel can hand out a seventh SPU to a process with system permission. That is read from its code and not tried yet.
The SPU addresses also have to move. See [CALLS.md](CALLS.md).

### 4. Memory faults
The recompiler relies on them (read). An access to a hardware register faults, and `0x2efcc` replaces that
instruction in the code cache with a call to a handler. The handler can later put a normal access back
(`0x2e6bc`, `0x2ec58`). So most faults should happen once for each instruction, and their speed matters less than feared.
LV2 has the calls for this (read): report faults of an address range to an event queue (327), read the faulting
thread's registers (58) and resume it (57), after which it repeats the instruction. Two rules came out of it:

- The range must be reserved without access for SPUs (flags `0x20c` in call 330), or call 327 returns `0x80010002`
  (read, and the refusal was measured).
- LV2 sends the event before it parks the thread. Call 57 panics the kernel if it finds the thread neither running
  nor parked (read at `0x1fa08`). The handler must not run ahead of the faulting thread. This is the likely
  cause of the console hang on 2026-12-31, which left no log. With a lower handler priority and a 2 ms wait the same
  calls work. The port needs a proper check instead of the wait.

Measured with `test2_window`: a process receives the fault, maps the page or rewrites the faulting instruction in its
own text segment, and the thread carries on (32 of 32 for both). From the access to the handler takes 8 to 10 us. The
way back was not timed. The emulator rewrites each instruction after its first fault, so this cost should be paid
once per instruction, until the original access is put back.

### 5. Generated code
A process may only execute from its text segments. The emulator writes code to two areas: the EE and IOP cache at
`0x10000000` (48 MiB) and the VU0 cache at `0x18000000` (4 MiB).

**They can stay there.** The kernel's program loader maps every loadable segment of the file at its own address, and
makes it executable if its flags are read + execute (`5`; with the write flag, `7`, it is mapped as data). A segment can
be larger than its part in the file, so the caches cost no file space. From reading `0x5004`, `0x4980` and `0x4d80` in the
kernel: at most 32 program headers, 64 KiB pages, start below `0x30000000`.

Measured on the console with `test3_codecache/` (2027-01-01), which has this layout:
- Code written at the start, middle and end of both caches runs, and runs again after a change.
- It reaches the program with an absolute branch, and the other end of the cache with a relative one.
- All areas start as zeros and keep what is written.
- `0x40000000` to `0xbfffffff` is still free afterwards.
- Making the whole 48 MiB cache visible to the instruction fetch takes 8.9 ms.

**The lookup tables must move.** `liblv2` takes the two lowest free 256 MiB ranges when a process starts. With the tables
at `0x20000000` the second one is `0x40000000`, which belongs to the PS2 window (seen in RPCS3). `tools/tables.py`
moves them into ranges the program already uses:

| | Before | After |
|---|---|---|
| EE lookup table, RAM part, 32 MiB | `0x20000000` | `0x04000000` |
| EE lookup table, ROM part, 4 MiB | `0x2fc00000` | `0x13c00000` |

54 instructions change: 11 handlers that merge the base into the address, and 3 places that build it. No instruction is
added to generated code.

**Handlers between the constants.** The page at `0x3000` also holds two handlers, at `0x3800` and `0x3880`, that generated
code calls. An earlier version of `tools/rebase.py` moved them into data with the rest of the page, unpatched and cut
short. They now stand in the text segment at `0x15e00`. Every address that the C code gives to the absolute-branch
encoders is inside the text segment.

**VU0's data memory.** The original maps these 4 KiB four times in a row at `0x30000000`, with VU1's registers behind
them. `liblv2` takes that page, and a process has no pages below 64 KiB (read in calls 330 and 332), so the
repeats cannot be mapped. `tools/vu0mem.py` changes this (checked on the PC, not run):

- The memory appears once, at `0x9100c000`, in an unused part of the IOP window.
- Generated code clears the two address bits that select a repeat. That is one more instruction per VU0 access.
- VIF0 merges its base in 113 places. Its offsets are always below 4 KiB, so nothing has to be cleared there.
- EE accesses to `0x11004000` go through handlers like those of VU1's data memory. They are slower than a mapped page.
- VU0 code that reaches VU1's registers hits the unmapped page `0x91010000`. The fault handler has to do these accesses;
  it does not exist yet.

Still open here:
- Six calls go into code below `0x10000`, which a process cannot have. They read a configuration file (`0x3960` to
  `0x3af0`) and belong to the call layer.

## Speed

Some loss is likely. The size is unknown until it is measured.

| Part | Expected effect |
|---|---|
| Recompiled EE code | none to small, see below |
| 6 SPUs instead of 7, if the seventh cannot be had | probably the largest loss, worst in games that already struggle |
| Smaller code cache | stutter when a game refills it |
| Faults and interrupts through GameOS | small to large, depending on how often they happen |
| XMB and plugins in the background | small |
| GPU work | little change, since the GPU does the same drawing |

Moving the EE window below 4 GiB does not have to slow down memory accesses, because the address clean-up that is
already emitted can do the masking. That holds only if the overlap described in obstacle 1 can be solved.

## Confirmed from the LV2 kernel (4.93 CEX, read-only analysis 2026-12-31)

The kernel decides a process's reachable addresses in two places, and both shut out the emulator's map.

- **Segment faults.** A data or instruction segment miss enters the handler at `0x275168`/`0x2752ac`, which
  calls `0x2666f8` -> `0x735a8`. `0x735a8` inserts an SLB entry only when the faulting address is
  `< 0x100000000`, or in the single window `0x400000000 .. 0x41fffffff`. Any other address returns -1 and
  the fault becomes fatal to the process.
- **Explicit maps.** `sys_mmapper_allocate_address` and `sys_mmapper_map_shared_memory` pass user addresses as
  32-bit values, so an ordinary process cannot ask for a range above 4 GiB with them.

Of the emulator's effective addresses, the lower part of the IOP window at `0x4_00000000` is the only high range that
is accepted. The EE window, SPU2 memory and the scratch area at the top are not.

**So the emulator's current memory map cannot be used by an unmodified GameOS process.** Two routes remain:
change what the kernel accepts, or move the high windows below 4 GiB and patch the code and the recompiler.
This comes from reading the kernel; no address above 4 GiB was tried on a console.

## Measured on the console (2026-12-31, CECH-25xx, 4.93 CEX, Cobra 8.5)

`test1_highmem/`, a homebrew app started from the XMB:

| | Result |
|---|---|
| Main memory of the process | `0xd500000`, 213 MiB |
| Still free in the test app | `0x92e0000`, 146.9 MiB. The SDK's default heap takes 64 MiB of the rest |
| Free 256 MiB address ranges | 7, from `0x50000000` to `0xbfffffff` |
| Mapping 1 MiB at `0xb0000000`, write and read back | works |
| The same 32 MiB of memory mapped at three addresses 512 and 768 MiB apart (`test2_window/`) | works, all three show the same data |

- **Address space is not the limit below 4 GiB.** 1.75 GiB is free, and the emulator's memory objects add up to
  171.3 MiB. The range at `0x40000000` is free as well if the program does not use the SDK's
  default heap: `test2_window` reserved all of `0x40000000` to `0xbfffffff`, the 2 GiB the 31-bit window needs.
- **Main memory is.** The known need is 220.8 MiB, so at least 7.8 MiB must go before anything else is added.
