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
