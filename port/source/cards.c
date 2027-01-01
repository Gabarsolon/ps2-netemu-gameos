/* Memory cards. The emulator keeps an image of each card in memory and writes it to its file one second after the last
 * change (0x128ccc, in its HDD task). Its settings name the files (0x12c110 opens them). They are the internal memory
 * cards of GameOS: a plain copy of the card with its check bytes. Every game gets its own in slot 1. */
#include <string.h>
#include <sys/file.h>
#include "emu.h"

enum { SIZE = 0x840000 };
#define FOLDER "/savedata/vmc/"                             /* another folder would make the card forget everything (0x12a528) */
#define PATHS 0xB46100 + 0x22E0                             /* settings: 256 bytes for each slot */
#define IMAGE(slot) (0xB5C510 + (slot) * 0x840140)          /* the card, then its file name, then its state */
#define STATE(slot) U32(IMAGE(slot) + 0x84013C)
enum { CHANGED = 0x10, WRITING = 0x20 };

/* A card as it comes from the factory: erased. The game offers to format it. */
static void create(const char *path)
{
    static u8 block[0x10000];
    s32 file;
    u64 done;
    s32 r = sysLv2FsOpen(path, SYS_O_WRONLY | SYS_O_CREAT | SYS_O_EXCL, &file, 0666, NULL, 0);
    LOG("new memory card %s: %x\n", path, (unsigned)r);
    if (r)
        return;
    memset(block, 0xFF, sizeof block);
    for (u32 i = 0; i < SIZE; i += sizeof block)
        sysLv2FsWrite(file, block, sizeof block, &done);
    sysLv2FsClose(file);
}

/* Name of the card: the name of the disc image up to a bracket or the ending. */
void cards_setup(const char *disc)
{
    static char path[256] = "/dev_hdd0" FOLDER;
    const char *name = strrchr(disc, '/');
    size_t at = strlen(path);
    sysFSStat stat;
    if (!name)
        return;
    sysLv2FsMkdir("/dev_hdd0/savedata", 0777);
    sysLv2FsMkdir("/dev_hdd0/savedata/vmc", 0777);
    size_t length = strcspn(++name, "([");
    if (!name[length] && strrchr(name, '.'))
        length = strrchr(name, '.') - name;
    while (length && name[length - 1] == ' ')
        length--;
    if (!length || length > 60)
        length = length ? 60 : strlen(name);
    memcpy(path + at, name, length);
    strcpy(path + at + length, ".VM2");
    if (sysLv2FsStat(path, &stat))
        create(path);
    strcpy((char *)(uintptr_t)(PATHS), path + strlen("/dev_hdd0"));
}

/* Before the process ends: what the emulator has not written yet. */
void cards_save(void)
{
    for (u32 slot = 0; slot < 2; slot++) {
        const char *name = (const char *)(uintptr_t)(IMAGE(slot) + SIZE);
        char path[300] = "/dev_hdd0";
        s32 file;
        u64 done = 0;
        if (!(STATE(slot) & (CHANGED | WRITING)) || strncmp(name, FOLDER, strlen(FOLDER)))
            continue;
        strncat(path, name, 255);
        if (!sysLv2FsOpen(path, SYS_O_WRONLY, &file, 0, NULL, 0)) {
            sysLv2FsWrite(file, (void *)(uintptr_t)IMAGE(slot), SIZE, &done);
            sysLv2FsClose(file);
        }
        LOG("memory card %u saved: %x bytes\n", (unsigned)slot + 1, (unsigned)done);
    }
}
