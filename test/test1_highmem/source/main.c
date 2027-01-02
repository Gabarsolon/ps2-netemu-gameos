/* Test 1: what address space and memory does a GameOS process get, for ps2_netemu's memory map?
 *
 * Only memory syscalls, plus one write/read to an address the kernel itself returned.
 * Result goes to /dev_hdd0/tmp/mmtest.log, then the app exits.
 * LV2 takes and returns user addresses as 32-bit values.
 */
#include <ppu-types.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/process.h>
#include <sys/lv2_syscall.h>

SYS_PROCESS_PARAM(1001, 0x10000);

#define SEGMENT 0x10000000u            /* 256 MiB, the unit of an address reservation */
#define NO_SHM_KEY 0xFFFF000000000000ULL
#define PAGE_64K 0x200
#define MAP_RW 0x40000
#define PTR(p) ((u64)(uintptr_t)(p))

static s32 reserve(u32 size, u32 *addr)
{
    lv2syscall4(330, size, PAGE_64K, SEGMENT, PTR(addr));
    return (s32)p1;
}
static s32 release(u32 addr)
{
    lv2syscall1(331, addr);
    return (s32)p1;
}
static s32 shm_create(u32 size, u32 *id)
{
    lv2syscall4(332, NO_SHM_KEY, size, PAGE_64K, PTR(id));
    return (s32)p1;
}
static s32 shm_destroy(u32 id)
{
    lv2syscall1(333, id);
    return (s32)p1;
}
static s32 search_and_map(u32 start, u32 id, u32 *addr)
{
    lv2syscall4(337, start, id, MAP_RW, PTR(addr));
    return (s32)p1;
}
static s32 unmap(u32 addr, u32 *id)
{
    lv2syscall2(335, addr, PTR(id));
    return (s32)p1;
}
static s32 memory_info(u32 *info)
{
    lv2syscall1(352, PTR(info));
    return (s32)p1;
}

int main(void)
{
    FILE *log = fopen("/dev_hdd0/tmp/mmtest.log", "w");
    if (!log)
        return 1;
    fprintf(log, "test1 start\n");

    u32 info[2] = {0, 0};
    s32 r = memory_info(info);
    fprintf(log, "user memory: ret=0x%x total=0x%x available=0x%x\n", (unsigned)r, (unsigned)info[0], (unsigned)info[1]);

    u32 ranges[16];
    int count = 0;
    while (count < 16) {
        u32 addr = 0;
        r = reserve(SEGMENT, &addr);
        fprintf(log, "reserve 256MiB #%d: ret=0x%x addr=0x%x\n", count, (unsigned)r, (unsigned)addr);
        if (r)
            break;
        ranges[count++] = addr;
    }
    fprintf(log, "free 256MiB ranges: %d\n", count);
    fflush(log);

    if (count) {
        u32 id = 0, addr = 0;
        r = shm_create(0x100000, &id);
        fprintf(log, "shared memory 1MiB: ret=0x%x id=0x%x\n", (unsigned)r, (unsigned)id);
        if (!r) {
            r = search_and_map(ranges[count - 1], id, &addr);
            fprintf(log, "map in last range: ret=0x%x addr=0x%x\n", (unsigned)r, (unsigned)addr);
            fflush(log);
            if (!r) {
                volatile u32 *word = (volatile u32 *)(uintptr_t)addr;
                *word = 0x12345678;
                fprintf(log, "write/read: 0x%x\n", (unsigned)*word);
                u32 old = 0;
                unmap(addr, &old);
            }
            shm_destroy(id);
        }
    }
    while (count)
        release(ranges[--count]);
    fprintf(log, "test1 done\n");
    fclose(log);
    return 0;
}
