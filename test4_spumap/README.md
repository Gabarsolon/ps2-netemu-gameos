# test4_spumap

**Do not run this as it is. It powered off the console on its only run (2027-01-01).**

Checks whether each raw SPU can get its own address map, by writing the segment registers of the program's own SPUs
through Cobra's kernel write call (call 8, `0x7777`, `0x1007`). It does not write to flash or change kernel code.

Measured before the failure:

- 5 raw SPUs of 6 usable ones can be created
- the path from an SPU number to its registers in LV2 4.93 CEX is right: SPU `n` is at `0x80000000e0000000 + n * 0x100000`

The log ends at the start of step C. That step does a normal SPU transfer, then the first access to the segment
registers through the kernel, and logs only after both. So the cause is one of these two, and the log does not say which.

Before another run: split step C in two programs, the plain transfer first and without any kernel access, and log before
every single access.

Build it like `test1_highmem`. The log is `/dev_hdd0/tmp/spumap.log`.
