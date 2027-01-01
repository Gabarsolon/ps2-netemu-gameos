# Test 5: six raw SPUs, and SPU memory for the graphics chip

Needs LV2 4.93 CEX with Cobra. Result: `/dev_hdd0/tmp/rawspu6.log`. Kernel changes are in memory only, last for one
call, and are put back and read back.

| Step, run on the console on 2027-01-01 | Result |
|---|---|
| 6 raw SPUs, check in call 169 changed (`SIX 1`) | refused, `0x8001000a` (busy). Three SPU thread groups of the system each need one normal SPU |
| 5 raw SPUs, transfers on each | works |
| Graphics chip runs a command from main memory | works |
| Hypervisor call 221 through call 10, SPU 4 at `0x4c0000b80000` | refused, `0xffffffef` (illegal value) |

**Why call 221 refuses:** offset, address and size must be multiples of the page size of the graphics context. The
hypervisor (0x214ec0) uses 1 MiB, or 64 KiB when bit 2 of the context flags is set. `ps2_netemu` passes 0x2f. GameOS
call 670 keeps only the bits 0xff0 (kernel 0xebd88), so its contexts always have 1 MiB pages. SPU 4 is not aligned to
1 MiB. This comes from reading the code; a context with 64 KiB pages has not been tried.

**Prepared, not run:** `cmake -DSMALL_PAGES=1` lets bit 2 through by changing the instruction at 0xebd88 during call 670.
`-DON_PC=1` builds a version for RPCS3 without kernel or hypervisor access; it uses main memory in place of SPU memory.
