# Test 5: six raw SPUs, and SPU memory for the graphics chip

Needs LV2 4.93 CEX with Cobra. Result: `/dev_hdd0/tmp/rawspu6.log`. Kernel changes are in memory only, last for one
call, and are put back and read back.

| Step, run on the console on 2027-01-01 | Result |
|---|---|
| 6 raw SPUs, check in call 169 changed (`SIX 1`) | refused, `0x8001000a` (busy). Three SPU thread groups of the system each need one normal SPU |
| 5 raw SPUs, transfers on each | works |
| Graphics chip runs a command from main memory | works |
| Hypervisor call 221 through call 10, SPU 4 at `0x4c0000b80000` | refused, `0xffffffef` (illegal value) |
| The same with `SMALL_PAGES=1` | accepted |
| Graphics chip copies 256 bytes out of SPU 4 | all 64 words right, then the chip stops taking commands |
| Copy into SPU memory, commands out of SPU memory | not reached |

**Why call 221 refuses:** offset, address and size must be multiples of the page size of the graphics context. The
hypervisor (0x214ec0) uses 1 MiB, or 64 KiB when bit 2 of the context flags is set. `ps2_netemu` passes 0x2f. GameOS
call 670 keeps only the bits 0xff0 (kernel 0xebd88), so its contexts always have 1 MiB pages. SPU 4 is not aligned to
1 MiB.

**The hang:** the command after the copy never ran. The picture stayed black after the program ended, a soft restart did
not come back, and the console needed a power cycle. Assumed cause: the test did not set the notify target of the copy
engine (`0x2180`), which RPCS3 ignores. It does now, and it first does a control copy inside main memory. Run the build
without `SMALL_PAGES` first: it makes that control copy without changing the kernel.

**Builds:** `cmake -DSMALL_PAGES=1` lets bit 2 through by changing the instruction at 0xebd88 during call 670.
`-DON_PC=1` builds a version for RPCS3 without kernel or hypervisor access; it uses main memory in place of SPU memory.
