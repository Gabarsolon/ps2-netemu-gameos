/* The seventh SPU, lent to GameOS whenever it decrypts something. See lend.S. */
#pragma once
#include <ppu-types.h>

int lend_install(void);                     /* 0: the kernel has the code and call LEND_CALL works */
void lend_remove_call(void);                /* the rest stays until the console is turned off. It does nothing then */
s32 lend_change(u32 take);                  /* 1: take the SPU, 0: give it back. 0: done, -1: not now */
u64 lend_count(void);                       /* how often GameOS has got it back for a job */
u64 lend_word(u32 n);                       /* word n of the block in lend.S, for the log */
