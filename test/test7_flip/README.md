# Test 7: which flip commands reach the TV?

Coloured pictures in 1280x720, one colour per way of flipping. The app opens the graphics chip with plain system calls, as
the port does, and prints the driver's page and labels. Log: `/dev_hdd0/tmp/port.log`, which has to exist.

Measured on the console on 2027-01-01:

| Way | TV |
|---|---|
| Chip opened by Sony's library, flips by system call (`0x103`, then `0x102`) | black |
| The same, flips in the queue (`0x4e944`, then `0x4e924`) | black |
| The library's `gcmSetFlip` | **picture** |
| The first two again, after one `gcmSetFlip` | **picture** |
| Chip opened by system calls (flags `0x200` and `0x820`), the words of `gcmSetFlip` in the queue | **picture** |

So one handshake is needed before plain flips work: queue a picture (`0x4e944`), clear the driver's label `0x30` through label
object `0x56616661`, wait in the queue until it is 1 again, switch back to `0x66616661`, then flip by number. The hypervisor
does not write that label (read), so the XMB most likely does (assumed).

In the port the same words block the queue when the emulator sends them in its own picture lists. The reason is not known. The
port does the handshake before the emulator starts and uses the short form afterwards.
