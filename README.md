# ps2-netemu-gameos

Runs the PS3's own PS2 emulator, `ps2_netemu`, as a normal GameOS program, the way `ps1_netemu` runs.

Normally, starting a PS2 game shuts GameOS down and gives the whole console to the emulator. Here GameOS, networking and
plugins stay alive while the game runs, and the game can come straight from a PS2 DVD in the disc drive, also on consoles
that do not support PS2 discs.

**Status: early test version.** Measured on one console, a CECH-25xx with 4.93 CEX, Cobra 8.5 (Evilnat) and webMAN MOD 1.47.48a:

| Game | Source | Result |
|---|---|---|
| Richard Burns Rally (PAL) | image | menus, videos, driving at about 50 pictures per second |
| Gran Turismo 4 (PAL) | image | races at 46 to 48 of 50 pictures per second, saving works |
| Test Drive Unlimited (PAL) | burned DVD in the drive | intro video at full speed, car rental, driving on the island |

## Before you try it

The port changes kernel memory while it runs (never the flash) and talks to the hypervisor. It was made for **firmware 4.93 CEX
with Cobra**, and it stops when it does not find that kernel. A test version can freeze the console, so you need to be able to
switch it off by hand. Use it at your own risk.

HEN on 4.93 is not tested. Its source has all the system calls that the port uses.

You also need webMAN MOD, which has to be running for discs in the drive.

## Install

No Sony files are included. You make `PORT.SELF` from the emulator of your own console:

1. Copy `/dev_flash/ps2emu/ps2_netemu.self` from your console and decrypt it to an ELF. The keys in older scetool / ps3tools
   releases stop at 3.65 or 4.25; for 4.93 you need a tool or key set that covers it (for example the keys used by
   ManaGunZ's 4.93 version). You must supply this file yourself: it is Sony's emulator, so it is not in this repository.
2. Get `make_self`, which is part of [PSL1GHT](https://github.com/ps3dev/PSL1GHT) and of the PS3 toolchains. You need Python 3, too.
   Linux and Windows both work: `make_self` is a Linux program, `make_self.exe` the one for Windows.
3. Clone this repository (or the folder of a release) and run
   `python tools/build.py ps2_netemu.elf copy-to-ps3/dev_hdd0/game/TESTHIM01/USRDIR --make-self <path of make_self>`
   (with `make_self` in the current folder: `--make-self ./make_self`).
   `port.elf`, `port.trap` and `copy-to-ps3` are in the repository, so a fresh clone builds.
4. Install `PS2GAMEOS.pkg`. The XMB then has the entry "PS2 in GameOS (test)".
5. Copy the folder `copy-to-ps3/dev_hdd0/game/TESTHIM01` to `/dev_hdd0/game/` on the console, into the one that is there.

### One package with everything

With a clone of this repository and a PS3 SDK (ps3dk with CMake files, plus CMake and Ninja) you can make one package that holds
the list, the port and your own emulator: run `python tools/package.py`, or double-click `tools/make-pkg.bat` on Windows. It asks
for the decrypted `ps2_netemu.elf`, the SDK's folder, the name, the version and the icon, and remembers the answers. The result is
`out/PS2GAMEOS-full-<version>.pkg`. It contains Sony's emulator, so it is for your own console only: do not publish it.

## Play

The entry opens a list of games. X starts the chosen one, circle goes back to the XMB.

- **From a disc:** put a PS2 DVD in and choose "Disc drive". Original pressed discs are not tested yet. PS2 CDs do not work.
- **From an image:** the list shows every `.iso` file in `/dev_hdd0/PS2ISO`.
- **Memory card:** every game gets its own, `/dev_hdd0/savedata/vmc/<name>.VM2`. The game offers to format it. For a game from a disc the name is
  the disc's number, such as `SLES_544.66.VM2`. Cards that you assign to a slot in the XMB are not used. To continue with a card that
  you already have, copy it to that name while no game runs (not tested yet).
- **Games with two discs:** changing the disc while a game runs does not work yet.
- **Controllers:** the first one to press a button is controller 1. The emulator's menu can change the numbers.
- **The PS button** opens and closes the emulator's menu. "Quit Game" there, or L1 + R1 + Select + Start for a second, goes back
  to the list.

## Known problems

- The console can freeze while the program loads when an XMB plugin keeps asking Cobra for the list of processes. The automatic PS1
  switch of CRT Toolset 1.7.0 (`crt_ps1_auto.sprx`) does this every 5 seconds. Without it 300 starts out of 300 worked.
- The busiest scenes of a video skip about one picture in five. The sound stays in time.

## Documents

- [docs/FEASIBILITY.md](docs/FEASIBILITY.md): what the emulator needs, what GameOS offers, effect on speed
- [docs/PLAN.md](docs/PLAN.md): the design and the tests that decided whether it can work
- [docs/CALLS.md](docs/CALLS.md): the emulator's calls and how the port answers them, with everything measured on the way

## Tools

Python 3, no dependencies. They need your own decrypted `ps2_netemu.elf`.

| Script | Shows |
|---|---|
| `tools/selfinfo.py <self>` | whether a SELF is a GameOS process or its own guest |
| `tools/memmap.py <elf>` | the emulator's built-in memory map and total memory need |
| `tools/highaddr.py <elf>` | where the code builds addresses above 4 GiB |
| `tools/eeaddr.py <file>` | which PS2 addresses a game or BIOS uses |
| `tools/fixedaddr.py <elf>` | which base register each fixed-address access could use |
| `tools/rebase.py <elf> <output>` | moves the fixed addresses to where a process can have them |
| `tools/ps2window.py <rebased elf> <output>` | moves the PS2 address spaces below 4 GiB |
| `tools/tables.py <windowed elf> <output>` | moves the lookup tables next to the code caches |
| `tools/vu0mem.py <elf from tables.py> <output>` | gives the vector unit's data memory a page a process can have |
| `tools/ram.py <elf from vu0mem.py> <output>` | gives back 24 MiB of memory |
| `tools/spuaddr.py <elf from ram.py> <output>` | moves the SPU addresses to where GameOS has raw SPUs |
| `tools/spudma.py <elf from spuaddr.py> <output>` | translates the transfer addresses inside the SPU programs |
| `tools/kcalls.py <elf from spudma.py> <output> <address>` | sends the emulator's kernel calls to the port |
| `tools/merge.py <elf from kcalls.py> <port elf> <output>` | joins both programs |
| `tools/build.py <elf> [folder]` | runs all of these steps and signs the result |
| `tools/package.py` | compiles the port and makes one package with everything, for your own console |
| `tools/release.py` | asks for everything and makes a release on GitHub, without Sony files |
| `tools/lockstep.py <original elf> <patched elf>` | where the patched code behaves differently from the original |
| `tools/window.py` | whether the PS2 address space fits in a smaller window |
| `tools/hvscan.py <elf>` | every kernel call and LV1 hypercall |
| `tools/lv2scan.py <elf>` | the GameOS calls of a normal process, such as `ps1_netemu` |
| `tools/privscan.py <elf>` | instructions a GameOS process may not execute |

No Sony files are included, and none may be committed.

## Credits

The list of games draws its text with FreeType. Portions of this software are copyright © The FreeType Project
([freetype.org](https://www.freetype.org)). All rights reserved.
