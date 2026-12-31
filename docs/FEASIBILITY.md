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

### 1. Addresses above 4 GiB
PS2 memory is mapped at high addresses: `ee_ram` at `0x1_00000000`, `ee_jit_code` at `0xd_00000000`,
`eeram_jit_lut` at `0xe_00000000`, and so on. A GameOS process normally gets only the lower 4 GiB (assumed).
Either the kernel gives this process extra segments, or every place that builds these addresses,
including the recompiler's output, has to change.

### 2. Memory
The image and the fixed objects need 220.8 MiB, before USB, disk and stack buffers. A GameOS game process
gets 213 MiB (measured, see below). That is at least 7.8 MiB too much. Candidates to shrink are the 48 MiB EE code
cache, and the USB and disk buffers that GameOS would make unnecessary.

### 3. SPUs
It creates 7, while GameOS gives a process 6 (assumed). Eight logical roles are already spread over the seven
SPUs, with two sharing one, so sharing more may be possible. Which roles can share is unknown.

### 4. Memory faults
The emulator has its own handlers for memory exceptions. If it relies on faults to catch PS2 hardware register
access, those faults must reach its handler quickly. This has not been traced yet.

## Speed

Some loss is likely. The size is unknown until it is measured.

| Part | Expected effect |
|---|---|
| Recompiled EE code | none, if the high addresses stay as they are |
| 6 SPUs instead of 7 | probably the largest loss, worst in games that already struggle |
| Smaller code cache | stutter when a game refills it |
| Faults and interrupts through GameOS | small to large, depending on how often they happen |
| XMB and plugins in the background | small |
| GPU work | little change, since the GPU does the same drawing |

Rewriting the recompiler for 32-bit addresses would add work to memory accesses, so it is the slower choice.

## Confirmed from the LV2 kernel (4.93 CEX, read-only analysis 2026-12-31)

The kernel decides a process's reachable addresses in two places, and both shut out the emulator's map.

- **Segment faults.** A data or instruction segment miss enters the handler at `0x275168`/`0x2752ac`, which
  calls `0x2666f8` -> `0x735a8`. `0x735a8` inserts an SLB entry only when the faulting address is
  `< 0x100000000`, or in the single window `0x400000000 .. 0x41fffffff`. Any other address returns -1 and
  the fault becomes fatal to the process.
- **Explicit maps.** `sys_mmapper_allocate_address` and `sys_mmapper_map_shared_memory` pass user addresses as
  32-bit values, so an ordinary process cannot ask for a range above 4 GiB with them.

Of the emulator's map, only `iop_ram` at `0x4_00000000` falls in an accepted window. `ee_ram`, `ee_jit_code`,
`eeram_jit_lut` and the `/dev/zero` and DMA aliases do not.

**So the emulator's current memory map cannot be used by an unmodified GameOS process.** Two routes remain:
change what the kernel accepts, or move the map below 4 GiB and patch the code that builds these addresses,
including the recompiler. This comes from reading the kernel; no address above 4 GiB was tried on a console.

## Measured on the console (2026-12-31, CECH-25xx, 4.93 CEX, Cobra 8.5)

`test1_highmem/`, a homebrew app started from the XMB:

| | Result |
|---|---|
| Main memory of the process | `0xd500000`, 213 MiB |
| Still free in the test app | `0x92e0000`, 146.9 MiB (what holds the other 66 MiB was not checked) |
| Free 256 MiB address ranges | 7, from `0x50000000` to `0xbfffffff` |
| Mapping 1 MiB at `0xb0000000`, write and read back | works |

- **Address space is not the limit below 4 GiB.** 1.75 GiB is free, and the emulator's memory objects add up to
  171.3 MiB. Alignment and the address arithmetic in the code still have to be checked.
- **Main memory is.** The known need is 220.8 MiB, so at least 7.8 MiB must go before anything else is added.
