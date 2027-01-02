# test3_codecache

Checks whether the emulator's generated code can stay at its own addresses in a GameOS process, as extra read + execute
program segments:

- **A** free memory, and what the kernel reports for each area
- **B** each area starts as zeros
- **C** code written at the start, middle and end of both caches runs, and runs again after a change
- **D** it calls the program with an absolute branch and reaches the other end of the cache
- **E** the data areas keep what is written, and `0x40000000` to `0xbfffffff` is still free for the PS2 window

Build it like `test1_highmem`. The log is `/dev_hdd0/tmp/codecache.log`; the last line is `test3 done, all good`.

RPCS3 passes all steps, but only with the write flag added to the code segments, because it maps them read-only. The
console file must not have that flag: the kernel would then map them as data. All steps pass on a
console since 2027-01-01.
