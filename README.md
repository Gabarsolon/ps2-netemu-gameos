# ps2-netemu-gameos

Research: run the PS3's `ps2_netemu` under GameOS, the way `ps1_netemu` runs.

Today, starting a PS2 game shuts GameOS down and gives the whole console to the emulator. The goal is a
`ps2_netemu` that the XMB starts as a normal process, so GameOS, the PS button, networking and plugins
stay alive while the game runs.

**Status: analysis, plus test apps that have run on a console. There is no port yet.**

- [docs/FEASIBILITY.md](docs/FEASIBILITY.md): what the emulator needs, what GameOS offers, effect on speed
- [docs/PLAN.md](docs/PLAN.md): the design and the tests that decide whether it can work

## Tools

Python 3, no dependencies. They need your own decrypted `ps2_netemu.elf`.

| Script | Shows |
|---|---|
| `tools/selfinfo.py <self>` | whether a SELF is a GameOS process or its own guest |
| `tools/memmap.py <elf>` | the emulator's built-in memory map and total memory need |
| `tools/highaddr.py <elf>` | where the code builds addresses above 4 GiB |
| `tools/eeaddr.py <file>` | which PS2 addresses a game or BIOS uses |
| `tools/fixedaddr.py <elf>` | which base register each fixed-address access could use |
| `tools/rebase.py <elf> <output>` | moves the fixed addresses to where a process can have them; the output does not run yet |
| `tools/ps2window.py <rebased elf> <output>` | moves the PS2 address spaces below 4 GiB; the output does not run yet |
| `tools/tables.py <windowed elf> <output>` | moves the lookup tables next to the code caches; the output does not run yet |
| `tools/vu0mem.py <elf from tables.py> <output>` | gives the vector unit's data memory a page a process can have; the output does not run yet |
| `tools/ram.py <elf from vu0mem.py> <output>` | gives back 24 MiB of memory; the output does not run yet |
| `tools/spuaddr.py <elf from ram.py> <output>` | moves the SPU addresses to where GameOS has raw SPUs; the output does not run yet |
| `tools/spudma.py <elf from spuaddr.py> <output>` | translates the transfer addresses inside the SPU programs; the output does not run yet |
| `tools/lockstep.py <original elf> <patched elf>` | where the patched code behaves differently from the original |
| `tools/window.py` | whether the PS2 address space fits in a smaller window |
| `tools/hvscan.py <elf>` | every kernel call and LV1 hypercall |
| `tools/lv2scan.py <elf>` | the GameOS calls of a normal process, such as `ps1_netemu` |
| `tools/privscan.py <elf>` | instructions a GameOS process may not execute |

No Sony files are included, and none may be committed.
