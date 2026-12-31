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
gets about 213 MiB (assumed). That is at least 7.8 MiB too much. Candidates to shrink are the 48 MiB EE code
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
- **Explicit maps.** `sys_mmapper` (syscalls 330/332/337/348) maps inside the process's virtual address-space
  object, whose base and length (fields `+0x38`, `+0x40`) are fixed when the process starts and stay below 4 GiB.

The emulator's map needs `ee_ram` at `0x1_00000000`, `ee_jit_code` at `0xd_00000000`, `eeram_jit_lut` at
`0xe_00000000`, and `/dev/zero`/DMA aliases at `0x40_00000000`. None of these is `< 0x100000000` or in the
`0x400000000` window (note `0x100000000` is 4 GiB exactly, which already fails the `<` test). `iop_ram` at
`0x400000000` is the only region that lands in the window the kernel already serves.

**So the no-payload path cannot work on this firmware.** A GameOS process gets no segment above 4 GiB. The
design's small LV2 payload (CFW) must either widen `0x735a8`'s bounds and the process VAS range, or insert the
high segments directly. The free low kernel space found for such a payload: `0x110`, `0x20c`, `0xf68` (live,
zeroed), and spare SLB slots are available. These are analysis notes, not yet a built or tested payload.

## On-console probe (built 2026-12-31, not yet run)

`test1_highmem/` builds a homebrew app that asks the kernel (via `sys_mmapper`) for addresses at 2 GiB (control),
4 GiB, `0x400000000`, `0xd_00000000` and `0xe_00000000`, and logs each return code to
`/dev_hdd0/tmp/mmtest.log`. It only reads syscall results, never dereferences an unmapped address, so it cannot
fault the system; at worst the app itself exits. It confirms the static finding above on real hardware and
measures the address class a normal process is handed. Build: `deliverables/TestHighmem.pkg`.
