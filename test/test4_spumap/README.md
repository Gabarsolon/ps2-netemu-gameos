# test4_spumap

Checks what a process can do with raw SPUs. As built (`KERNEL_ACCESS 0`) it does plain transfers only and logs every
step. All of it passes on the console (2027-01-01): 5 raw SPUs of 6 usable ones, each reads and writes main memory at
`0x40000000` and `0x50000000`.

**Do not build it with `KERNEL_ACCESS 1`. That powered off the console on its only run (2027-01-01).** It tries to give
each SPU its own address map by writing the segment registers of the program's own SPUs through Cobra's kernel write call
(call 8, `0x7777`, `0x1007`). It does not write to flash or change kernel code.

- Measured: the path from an SPU number to its registers in LV2 4.93 CEX is right. SPU `n` is at
  `0x80000000e0000000 + n * 0x100000`.
- The log ends where the first plain transfer and the first access to the segment registers happen. The same transfer
  works without the kernel access, so the register access is the likely cause. Which read or write it was is not known.

Build it like `test1_highmem`. The log is `/dev_hdd0/tmp/spumap.log`.
