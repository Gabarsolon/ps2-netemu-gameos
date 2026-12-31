/* Test 1: can a GameOS process obtain effective addresses at and above 4 GiB,
 * the way ps2_netemu's memory map needs (ee_ram at 0x1_00000000, jit at 0xd_00000000)?
 *
 * This only calls memory syscalls and records their return codes. It never reads or
 * writes an address the kernel did not hand back, so it cannot fault. It writes the
 * result to /dev_hdd0/tmp/mmtest.log and exits. GameOS keeps running throughout.
 */
#include <ppu-types.h>
#include <stdio.h>
#include <string.h>
#include <sys/process.h>
#include <sys/lv2_syscall.h>

SYS_PROCESS_PARAM(1001, 0x10000);

/* lv2 ABI, from psdevwiki + this firmware's kernel code */
static s64 mmapper_allocate_address(u64 size, u64 flags, u64 align, u64 *addr_out)
{
    lv2syscall4(330, size, flags, align, (u64)addr_out);
    return p1;
}
static s64 mmapper_allocate_shared_memory(u64 id, u64 size, u64 pageflags, u32 *mem_id_out)
{
    lv2syscall4(332, id, size, pageflags, (u64)mem_id_out);
    return p1;
}
static s64 mmapper_search_and_map(u64 start_addr, u32 mem_id, u64 flags, u64 *addr_out)
{
    lv2syscall4(337, start_addr, mem_id, flags, (u64)addr_out);
    return p1;
}
static s64 mmapper_free_address(u64 addr)
{
    lv2syscall1(331, addr);
    return p1;
}

static FILE *g;
static void log_line(const char *fmt, ...)
{
    char b[256]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    if (g) { fputs(b, g); fputc('\n', g); fflush(g); }
}

int main(void)
{
    g = fopen("/dev_hdd0/tmp/mmtest.log", "w");
    log_line("test1 high-memory probe start");

    /* 1. What address class does the kernel hand a normal process? */
    u64 addr = 0;
    s64 r = mmapper_allocate_address(0x100000, 0, 0x10000000, &addr);
    log_line("allocate_address(1MiB, align 256MiB): ret=0x%llx addr=0x%llx",
             (unsigned long long)(u64)r, (unsigned long long)addr);
    if (r == 0) mmapper_free_address(addr);

    /* 2. Make a 1 MiB shared-memory object to try mapping at high EAs. */
    u32 mem_id = 0;
    r = mmapper_allocate_shared_memory(0x400000000000000ULL, 0x100000, 0x200, &mem_id);
    log_line("allocate_shared_memory(1MiB): ret=0x%llx mem_id=0x%x",
             (unsigned long long)(u64)r, mem_id);

    /* 3. Ask to map it with the search starting at each EA the emulator needs. */
    static const u64 wanted[] = {
        0x0000000080000000ULL, /* 2 GiB, inside the normal window (control) */
        0x0000000100000000ULL, /* 4 GiB  = ee_ram */
        0x0000000400000000ULL, /* the one high window the kernel fault path allows */
        0x0000000d00000000ULL, /* ee_jit_code */
        0x0000000e00000000ULL, /* eeram_jit_lut */
    };
    for (unsigned i = 0; i < sizeof wanted / sizeof wanted[0]; i++) {
        if (mem_id == 0) { log_line("no mem_id, skip map tests"); break; }
        u64 got = 0;
        r = mmapper_search_and_map(wanted[i], mem_id, 0, &got);
        log_line("search_and_map(start=0x%llx): ret=0x%llx got=0x%llx",
                 (unsigned long long)wanted[i], (unsigned long long)(u64)r,
                 (unsigned long long)got);
    }

    log_line("test1 done");
    if (g) fclose(g);
    return 0;
}
