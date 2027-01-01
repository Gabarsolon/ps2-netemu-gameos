# Agent notes

Goal: `ps2_netemu` runs as a GameOS process, like `ps1_netemu`, so the XMB, PS button, network and plugins stay
alive. Read [docs/FEASIBILITY.md](docs/FEASIBILITY.md) before making a claim about what is possible, and
[docs/PLAN.md](docs/PLAN.md) before choosing the next piece of work.

## Terms
- **LV1**: the hypervisor. **LV2**: the GameOS kernel. **GameOS**: LV2 plus the XMB and everything above it.
- **Effective address**: what an instruction uses. **Virtual address**: what the emulator's segment map turns it
  into, and what `tools/memmap.py` lists. Say which one you mean.
- **EE** / **IOP**: the PS2's main and I/O processors.
- **Guest**: a SELF of type 3 that runs in place of LV2. `ps2_netemu` is one today.
- **Process**: a SELF of type 4 that runs on LV2. This is the target.

## Evidence
- Label every finding **read** (seen in the binary), **measured** (seen on the console) or **assumed**.
- All emulator addresses are for the build named at the top of FEASIBILITY.md. Kernel addresses are 4.93 CEX.
- RPCS3 reimplements LV2, so it can show that a test program starts. Memory limits and address ranges count only
  when measured on the console.
- `tools/highaddr.py` misses constants that pass through memory, calls or generated code. Check a site in the
  disassembly before patching.
- When a website refuses access (403, login, bot check), give the user the full links and say what each is needed
  for. They paste the text.

## Files
- Decrypted emulator: `../ps2-disc-boot/elf/ps2_netemu_original.elf`.
- `local/` (ignored by git) holds the kernel dump, the Ghidra projects and `live.py`, which reads LV2 memory
  through webMAN. `ne_dump2.py` decompiles
  the whole emulator into `ne/` in about a minute, and `q.py` searches the result. Run them with `python -I`,
  because `local/dis.py` hides a standard module.
- Commit only our own code and notes. Sony files, dumps, decompiled output and console details (address, IDs)
  stay in `local/`.
- `../ps2-netemu-disc` is off limits by the user's order, its `AGENTS.md` included. The exceptions are `tools/`,
  `docs/AUTOMATION.md`, `docs/SERVO_POWER_BUTTON.md` and `pico-servo/README.md`. Never print the configuration of
  `ps3_power_manager.py`.

## Speed
The user wants short test cycles: "improve times without downgrading quality". These are the user's rules.
- **No power cycle and no restart between runs.** Use them only when the console is really frozen. A program must leave
  the console in order: stop the SPUs, close the audio port, give the graphics mappings back, close the context. When
  the XMB does not return after a run, find the cause first (`port.cut` ends the set-up before a given step).
- **Reload in place.** `local/go.sh` uploads a build while the old one still runs and drops a command file. The port then
  shuts down and executes its new version, without the XMB and webMAN. The cycle takes about 6 seconds.
  `/dev_hdd0/tmp/port.cmd`: `r` reload, `q` quit, `R` and `Q` save the dumps first.
- **Change settings with files, not with builds**: disc image, run time, last stage, cut point (`USRDIR/port.*`).
- **Never wait idle.** While the console boots, a build runs or a recording is made, do the next independent piece of
  work: read code, prepare the next test, write the notes.
- **No fixed sleeps.** Poll for the state you wait for and go on at once. Do not repeat a check that has just passed.
- **Look live before dumping.** One log line with the values in question every 2 seconds answers most questions. Dumps are
  40 MB.
- Run independent commands in parallel and put several questions into one run.
- Read files from the console over HTTP and upload over FTP. Do not break off an FTP read of a disc image. When FTP hangs,
  `/netstatus.ps3?stop-ftp` and `?start-ftp` restart it. After that check in the log that the new build really runs.
- `USRDIR/port.patch` changes words of the game in memory (address, old word, new word), for example to record values.
- Keep the plug off for 30 seconds when a power cycle is needed. Less is not proven to work.
- Do not ask for permission to start, reload or stop the port, and keep going until there is something for the user to
  test.

## Running something on the console
1. Take a screen grab with `ps3_auto.py grab`. `ps3_auto.py state` reports `xmb=True` even while a dialog covers
   the XMB. Close "The system was not turned off properly" with Back: `http://<console>/pad.ps3?circle`.
   After a power cut the console asks to set the time and date. Do not set it, just press X:
   `http://<console>/pad.ps3?cross`. Do all of this yourself with webMAN's virtual pad instead of asking the user.
2. Turn on automatic start after a power cut: `http://<console>/syscall.ps3?377|1`. It is cleared by every boot.
3. Sign the app with the output file already named `EBOOT.BIN`. The signature covers the file name, and any other
   name ends in error `80029533` at launch. RPCS3 does not check this.
4. Copy the app to `/dev_hdd0/game/<ID>/` over FTP and confirm that `USRDIR/EBOOT.BIN` is there. With an unknown
   ID, webMAN clicks an XMB item instead, which can start the disc in the drive.
5. The first start goes through webMAN, later ones through the reload described above. Open `http://<console>/play.ps3?<ID>`, read the app's log over FTP, and grab the screen again to confirm the
   XMB is back.
6. If the console hangs, cut and restore power with the Tapo plug through `ps3_auto.py`. Run `recover` and
   `restart` without a time limit: stopped halfway, they leave the plug off.

A hang loses files created shortly before it. Upload the log file first and let the app write into it, as
`local/console.sh` does. Open it without `O_TRUNC`. Resume a faulting thread only once it is parked, or LV2 panics.

One run per question. Before writing to `dev_flash`, get the user's agreement, back up the file, and compare
hashes after the write.
