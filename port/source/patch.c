/* Changes to the PS2 game in its memory, from the file port.patch: address, old word, new word, and so on. They go in
 * together, as soon as all the old words are there, which means that the program is loaded. Code that the emulator has
 * translated before that does not change. Test help, and the way for fixes that one game needs. */
#include <sys/file.h>
#include "emu.h"

enum { MOST = 256 };
static struct { u32 at, old, new; } change[MOST];
static u32 changes;

void patch_load(void)
{
    s32 file;
    u64 got = 0;
    if (sysLv2FsOpen("/dev_hdd0/game/TESTHIM01/USRDIR/port.patch", SYS_O_RDONLY, &file, 0, NULL, 0))
        return;
    sysLv2FsRead(file, change, sizeof change, &got);
    sysLv2FsClose(file);
    changes = (u32)(got / sizeof *change);
    LOG("game patch: %u words\n", (unsigned)changes);
}

/* Called a few times per second until the program is there. PS2 memory has the other byte order. */
void patch_game(void)
{
    if (!changes)
        return;
    for (u32 i = 0; i < changes; i++)
        if (__builtin_bswap32(U32(EE_BASE + change[i].at)) != change[i].old)
            return;
    for (u32 i = 0; i < changes; i++)
        U32(EE_BASE + change[i].at) = __builtin_bswap32(change[i].new);
    LOG("game patch is in\n");
    changes = 0;
}
