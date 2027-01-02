# test2_window

Checks on the console whether the PS2 address window can live below 4 GiB in a GameOS process:

- **A** which addresses are in use
- **B** the same memory mapped at the PS2's RAM mirrors, and scratchpad below `0xc0000000`
- **C** page faults reported to a thread, which maps the page and resumes the access
- **D** the same, but the thread rewrites the faulting instruction

Build it like `test1_highmem`. `-DSTAGE=1` stops after B, `2` after C, `3` runs everything. Start with the lowest
stage: an early version hung the console. All stages pass since 2026-12-31. The log is `/dev_hdd0/tmp/window.log`. RPCS3 runs A to C, but not D.
