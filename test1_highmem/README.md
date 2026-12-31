# test1_highmem

Go/no-go test 1 for [ps2-netemu-gameos](../README.md): can a GameOS process get effective addresses at and
above 4 GiB, which `ps2_netemu`'s memory map needs?

It calls `sys_mmapper` for each address the emulator needs and logs the return code to
`/dev_hdd0/tmp/mmtest.log`. It never touches an address the kernel did not return, so it cannot fault the
system; at worst the app exits.

## Build
```
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PS3DK/cmake/ps3-ppu-toolchain.cmake
cmake --build build
```
Needs PS3DK v0.26.0 (set `PS3DK`, `PS3DEV`, `PSL1GHT`). The installable package is `../deliverables/TestHighmem.pkg`.

## Run
Install the package on a CFW console, launch "Test Highmem" from the XMB, then read
`/dev_hdd0/tmp/mmtest.log` over FTP.
