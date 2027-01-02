# Plan

## Design
1. **Process shell.** A type 4 SELF started by the XMB like `ps1_netemu`. It gets memory, SPUs, the GPU
   context, pad, sound and files through normal GameOS calls.
2. **Emulator image.** The main code of the user's own `ps2_netemu`, loaded by the shell and patched in memory.
   Its small kernel is not run.
3. **Call layer.** Replaces the kernel calls and the LV1 calls with GameOS equivalents.
4. **Small LV2 payload (needs CFW).** Only for what a process cannot do: segments above 4 GiB and fast delivery of
   memory faults.

Alternative without a payload: move the high windows below 4 GiB and patch the recompiler's encoders. The code
cache and lookup tables are already below 4 GiB. Open problems: a layout for the EE window, and 3250 fixed-address
accesses. See obstacle 1 in FEASIBILITY.md.

## Status (2026-12-31)
- Test 1: not run. Reading the kernel shows an unmodified one refuses these addresses (see FEASIBILITY.md).
- Test 2: main memory measured, 213 MiB. Video memory is still open.
- A 2 GiB window for the PS2 address space has no overlaps (see FEASIBILITY.md). Mapping PS2 RAM at its mirror
  addresses works on the console.
- The window at `0x40000000`, fault reporting and rewriting the faulting instruction all work in a process on the
  console (`test/test2_window`, all stages).
- `tools/rebase.py` moves the fixed addresses behind the emulator's data and takes `r12` out of the recompilers' pools
  (see FEASIBILITY.md). Its output passes its own checks on the PC. It has not run anywhere.
- `tools/ps2window.py` moves the PS2 address spaces into the 2 GiB window, in C code and in what the recompiler emits.
  `tools/lockstep.py` compares the result with the original. It has not run anywhere either.
- The code caches can stay at their addresses as extra executable program segments: `test/test3_codecache` passes on the
  console. `tools/tables.py` moves the lookup tables out of the way.
- `tools/vu0mem.py` moves the data memory of VU0 into the window, and `tools/ram.py` saves 24.2 MiB, which puts the
  emulator 16.4 MiB below what a process gets. Neither result has run anywhere.
- All kernel and hypervisor calls are sorted in [CALLS.md](CALLS.md): 32 of 76 LV1 calls go away, the others have a GameOS
  counterpart.
- `tools/spuaddr.py` moves the main CPU's SPU addresses to `0xe0000000`. Checked on the PC, not run.
- Each SPU used its own address map, which a process cannot set up (see [CALLS.md](CALLS.md), "Address map of each SPU").
- `test/test4_spumap`: plain transfers work on 5 raw SPUs. Setting the maps through the kernel powered off the console
  (2027-01-01), so that way is dropped.
- `tools/spudma.py` translates the transfer addresses inside the SPU programs. Checked on the PC, not run.
- `port/`: the scheduler and the new start function run in RPCS3 up to the first graphics commands.
- `test/test5_rawspu6`: GameOS gives 5 raw SPUs, not 6, even with the changed check.
- Next: graphics access to SPU memory with 64 KiB pages, then one SPU role as a thread. See [CALLS.md](CALLS.md),
  "What blocks graphics".

## Go / no-go tests
Each is a small standalone program for the console. Test 1 comes first because the design depends on it.

| # | Question | Pass |
|---|---|---|
| 1 | Can a payload map memory at `0x1_00000000` in a GameOS process, and does it survive thread switches? | reads and writes stay correct for 10 minutes on both PPU threads, and the XMB still opens |
| 2 | How much main and video memory does a process started like `ps1_netemu` get? | main memory covers the need after trimming, video memory is 248 MiB or the need can be cut |
| 3 | How long does a memory fault take to reach a handler and return? | time is known and compared with how often the emulator faults |
| 4 | Which roles can share an SPU during video? A seventh is not available for raw use ([CALLS.md](CALLS.md)) | a working map for 6 |

If test 1 fails, use the alternative design or stop.

## After the tests
1. Load the image and reach the emulator's main code with the call layer logging every request.
2. PS2 BIOS code runs, with no picture.
3. Picture through the GameOS GPU context.
4. Sound, pad, memory cards, disc image.
5. Leave the game and return to the XMB without a restart.
6. Compare frame rates with the original on the same games.
