# test1_highmem

Measures what a GameOS process gets, for [ps2-netemu-gameos](../../README.md): main memory, free 256 MiB address
ranges, and whether memory can be mapped in the highest of them. It does not try addresses above 4 GiB.

The result is written to `/dev_hdd0/tmp/mmtest.log`. The screen stays black for a few seconds, then the XMB returns.

## Build
```
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PS3DK/cmake/ps3-ppu-toolchain.cmake
cmake --build build
```
Needs PS3DK v0.26.0 (set `PS3DK`, `PS3DEV`, `PSL1GHT`).

## Run
Copy `EBOOT.BIN`, `PARAM.SFO` and `ICON0.PNG` to `/dev_hdd0/game/TESTHIM01/` (EBOOT.BIN in `USRDIR`) and open
`http://<console>/play.ps3?TESTHIM01` in webMAN MOD. Check that the folder exists first: with an unknown ID webMAN
clicks an XMB item instead.
