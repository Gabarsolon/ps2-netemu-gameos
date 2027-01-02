# Test 6: which set-up lets a picture reach the TV?

Colour bars in a 1920x1080 picture, in the mode the TV already has. The app opens the graphics chip with Sony's library and
then shows the same picture in several ways, 4 seconds each. Log: `/dev_hdd0/tmp/port.log`, which has to exist.

| Run on the console on 2027-01-01 | TV |
|---|---|
| Plain system calls, flip by address (attribute `0x102`), context flags `0x820`, `0x828`, `0x830`, `0xf900000` bytes of memory | black |
| The same plus attribute `0x10a`, attribute `0x104`, call 677, or all three | black |
| The library opens the chip, flip by address | black |
| The same after the library's `gcmSetFlipMode` and `gcmSetDisplayBuffer` | black |
| The library's `gcmSetFlip` | **bars** |

All calls answered 0 in every row. The flip by number through attribute `0x102` was tried with context 0 only, which is the XMB's.
