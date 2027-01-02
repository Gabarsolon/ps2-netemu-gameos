/* Runs in GameOS's kernel. lend.c copies it there.
 *
 * The kernel (LV2) decrypts programs and system libraries on an SPU of its own. The hypervisor gives that SPU no turn while a
 * program has the seventh one, and then the whole console freezes at the next program or library that is loaded (measured with
 * test/test9_seventh_spu). All of these jobs start with the kernel's function at 0x349d8. So that one comes here first, and the
 * seventh SPU goes back before the job begins. The program takes it again when nothing has been decrypted for a second.
 *
 * `change` is also a system call: 0 gives the seventh SPU back, 1 takes it, 3 makes SPU 5 a raw one. It answers 0 when it is done,
 * -1 for "not now".
 * It does what the kernel itself does in call 169, under the kernel's own lock. The record of the SPUs (see kernel.c) has words
 * for: normal ones, extra ones, in use, raw, threads, and a mask of those nobody has.
 *
 * With 6 raw SPUs the seventh one is the only SPU that is left for SPU threads. The kernel refuses to take the last one away from
 * them (0x38618), and a refusal here means a frozen console. So this does the kernel's steps without that question. The threads
 * then wait until the SPU comes back.
 *
 * The code may lie anywhere in the kernel's memory. r2 stays the kernel's. */
#define LAST 8                  /* time of the last job */
#define LENT 16                 /* how often the kernel has got the SPU back for a job */
#define FIRST 40                /* the hypervisor's first answer to our own request to remove the SPU. -6: it was gone already */
#define TRIES 48                /* how many more requests that took */
#define BUSY 56                 /* how often the SPU was still there after the kernel's request */
#define NEVER_RAN 64            /* how often the hypervisor did not run a new SPU in time */
#define DISABLED 72             /* the hypervisor's answer when the SPU was switched off before its removal */
#define BEFORE 80               /* the SPU's state before that, and after it: 3 means that it is on a real SPU */
#define AFTER 88
#define SECOND 0x4c1            /* upper half of 79.8 million, the clock's ticks in a second */
#define RECORD 0x3490a8
#define WAITER 0x3de000         /* the thread that waits for the kernel's own SPU, or 0 */

#define AT(r, a) oris r,28,(a)>>16; ori r,r,(a)&0xffff
#define KERNEL_CALL(a) AT(12,a); mtctr 12; bctrl
#define OBJECT (6*0x438+0x18)   /* in the record: what belongs to SPU 6. +8 the hypervisor's number, +24 the shadow registers */
#define STATE 0xf00             /* a shadow register */
#define NUMBER (6*0x438+0x20)   /* in the record: the hypervisor's number of SPU 6 */

    .section ".rodata.kernel_code","a"
    .align 4
    .globl lend_code, lend_hook, lend_change_entry, lend_remove, lend_return, lend_end
lend_code:
    .ascii "PS2LEND9"
    .quad 0, 0
    .quad 0, 0                  /* descriptor of `change` for the table of system calls: address, r2 */
    .quad 0, 0, 0, 0, 0, 0, 0
lend_hook:
    mflr 0
    std 0,16(1)
    stdu 1,-192(1)
    std 3,112(1)
    std 4,120(1)
    std 5,128(1)
    std 6,136(1)
    std 7,144(1)
    std 8,152(1)
    std 9,160(1)
    std 10,168(1)
    li 3,0
    bl lend_change_entry
    ld 3,112(1)
    ld 4,120(1)
    ld 5,128(1)
    ld 6,136(1)
    ld 7,144(1)
    ld 8,152(1)
    ld 9,160(1)
    ld 10,168(1)
    addi 1,1,192
    ld 0,16(1)
    mtlr 0
    stdu 1,-176(1)              /* the first instruction of 0x349d8 */
lend_return:
    b lend_return               /* lend.c makes this a branch to 0x349dc */

lend_change_entry:
#ifdef LEND_LOOK
    cmpwi 3,2
    beq look
#endif
    mflr 0
    std 0,16(1)
    stdu 1,-160(1)
    std 27,120(1)
    std 28,128(1)
    std 29,136(1)
    std 30,144(1)
    std 31,152(1)
    mr 31,3
    bcl 20,31,1f
1:  mflr 30
    addi 30,30,lend_code-1b
    lis 28,-32768
    sldi 28,28,32               /* 0x8000000000000000 */
    KERNEL_CALL(0x4ad8c)        /* lock */
    AT(29, RECORD)
    ld 29,0(29)
    cmpwi 31,3
    beq spare
    cmpwi 31,0
    bne take

    mftb 0                      /* give */
    std 0,LAST(30)
    li 31,0
    lwz 0,0(29)
    cmpwi 0,7
    bne out
    li 0,6
    stw 0,0(29)
    li 0,1
    stw 0,4(29)
    lwz 5,12(29)
    cmpwi 5,6
    bne 5f
    ld 3,-28656(2)              /* the scheduler of SPU threads */
    li 4,1
    li 5,0x40
    KERNEL_CALL(0x2702b0)       /* takes number 6 from it */
    mr 3,29
    li 4,6
    KERNEL_CALL(0x38300)        /* and from the hypervisor */
    li 0,6
    stw 0,8(29)
    li 0,0
    stw 0,16(29)
    b lent
5:  mr 3,29
    li 4,6
    KERNEL_CALL(0x38328)        /* 6 SPUs in use: takes number 6 from its threads and from the hypervisor */
    mr 31,3
    cmpwi 3,0
    bne have_seven
lent:
    ld 9,LENT(30)
    addi 9,9,1
    std 9,LENT(30)
    /* The kernel ignores the hypervisor's answer (0x35d98). So ask again until the SPU is gone, at most 200 times, 1 ms apart. */
    li 27,0
ask:
    ld 3,NUMBER(29)
    li 11,54
    sc 1
    cmpwi 27,0
    bne 2f
    std 3,FIRST(30)
2:  cmpwi 3,-6
    beq gone
    addi 27,27,1
    cmpwi 27,200
    bge gone
    mftb 9
3:  mftb 0
    subf 0,9,0
    cmpldi 0,0xffff
    blt 3b
    b ask
gone:
    std 27,TRIES(30)
    cmpwi 27,0
    beq out
    ld 9,BUSY(30)
    addi 9,9,1
    std 9,BUSY(30)
    b out

take:
    li 31,-1
    mftb 0
    ld 9,LAST(30)
    subf 0,9,0
    lis 10,SECOND
    cmpld 0,10
    blt out
    AT(9, WAITER)
    ld 0,0(9)
    cmpdi 0,0
    bne out
    lwz 0,0(29)
    cmpwi 0,6
    bne out
    lwz 0,4(29)
    cmpwi 0,1
    bne out
    /* The hypervisor makes SPU 6. The kernel's own function for this (0x38314) then waits without end until the SPU runs, and
     * keeps the lock. Sometimes it never runs (measured). So this waits 50 ms at most, removes the SPU again and answers "not now". */
    addi 27,29,OBJECT
    mr 3,27
    li 4,6
    KERNEL_CALL(0x3568c)
    mftb 9
4:  ld 10,24(27)
    ld 0,STATE(10)
    cmpdi 0,3
    beq 5f
    mftb 0
    subf 0,9,0
    lis 10,0x3d
    cmpld 0,10
    blt 4b
    ld 9,NEVER_RAN(30)
    addi 9,9,1
    std 9,NEVER_RAN(30)
    ld 3,8(27)
    li 4,0
    li 11,65                    /* lv1_disable_logical_spe */
    sc 1
    AT(9, 0x348b10)
    ld 9,0(9)
    ld 3,0(9)
    ld 4,24(27)
    li 5,4096
    KERNEL_CALL(0x763b0)        /* its shadow registers are the only part of it in the kernel's memory so far */
    ld 3,8(27)
    li 11,54                    /* lv1_destruct_logical_spe */
    sc 1
    b out
5:  mr 3,27
    KERNEL_CALL(0x358c4)
    lwz 0,20(29)
    ori 0,0,0x40
    stw 0,20(29)
    li 0,7
    stw 0,0(29)
    li 0,0
    stw 0,4(29)
    mr 3,29
    li 4,7
    lwz 5,12(29)
    KERNEL_CALL(0x38328)        /* 7 SPUs in use: number 6 goes to the scheduler */
    mr 31,3
    cmpwi 3,0
    beq out
    lwz 0,20(29)                /* not possible: back */
    rlwinm 0,0,0,26,24
    stw 0,20(29)
    li 0,6
    stw 0,0(29)
    li 0,1
    stw 0,4(29)
    mr 3,29
    li 4,6
    KERNEL_CALL(0x38300)
    b out

    /* Number 5 goes from the SPU threads to the raw SPUs. Call 169 can do this too, but for 7 SPUs the kernel uses 0x270178, which
     * stops one thread and then takes SPU 5, without a look whether that thread was on it. With two threads at work the console
     * froze at once (measured with test9, mode 41). 0x2702b0 stops all of them first. */
spare:
    li 31,-1
    lwz 0,0(29)
    cmpwi 0,7
    bne out
    lwz 0,12(29)
    cmpwi 0,5
    bne out
    lwz 0,16(29)
    cmpwi 0,2
    bne out
    li 3,1
    KERNEL_CALL(0x49648)        /* does a group of threads need more than one SPU? */
    cmpwi 3,0
    bne out
    ld 3,-28656(2)
    li 4,1
    li 5,0x20
    KERNEL_CALL(0x2702b0)
    li 0,6
    stw 0,12(29)
    li 0,1
    stw 0,16(29)
    mr 3,29
    KERNEL_CALL(0x38098)
    lwz 0,8728(29)              /* the raw SPUs that nobody has */
    ori 0,0,0x20
    stw 0,8728(29)
    mr 3,29
    KERNEL_CALL(0x38064)
    li 31,0
    b out

have_seven:
    li 0,7
    stw 0,0(29)
    li 0,0
    stw 0,4(29)
out:
    KERNEL_CALL(0x4ad80)        /* unlock */
    mr 3,31
    ld 27,120(1)
    ld 28,128(1)
    ld 29,136(1)
    ld 30,144(1)
    ld 31,152(1)
    addi 1,1,160
    ld 0,16(1)
    mtlr 0
    blr

    /* The kernel jumps here (0x38310) when it removes SPU 6. It would only destroy it. Linux switches an SPU off first. */
lend_remove:
    mflr 0
    std 0,16(1)
    stdu 1,-144(1)
    std 30,128(1)
    std 31,136(1)
    mr 31,3
    bcl 20,31,1f
1:  mflr 30
    addi 30,30,lend_code-1b
    ld 9,24(31)
    ld 0,STATE(9)
    std 0,BEFORE(30)
    ld 3,8(31)
    li 4,0
    li 11,65                    /* lv1_disable_logical_spe */
    sc 1
    std 3,DISABLED(30)
    mftb 10
2:  ld 9,24(31)
    ld 0,STATE(9)
    std 0,AFTER(30)
    cmpdi 0,3
    bne 3f
    mftb 0
    subf 0,10,0
    lis 9,0xc                   /* 10 ms */
    cmpld 0,9
    blt 2b
3:  mr 3,31
    ld 30,128(1)
    ld 31,136(1)
    addi 1,1,144
    ld 0,16(1)
    mtlr 0
    lis 12,-32768
    sldi 12,12,32
    oris 12,12,3
    ori 12,12,0x5d14            /* the kernel's function that was meant */
    mtctr 12
    bctr

#ifdef LEND_LOOK
    /* For tests: 2 as the argument copies the state of the kernel's own SPU from its shadow registers, for a dump after a hang */
look:
    mflr 0
    std 0,16(1)
    stdu 1,-160(1)
    std 30,144(1)
    bcl 20,31,1f
1:  mflr 30
    addi 30,30,seen-1b
    lis 11,-32768
    sldi 11,11,32
    oris 11,11,0xd00f
    ori 11,11,0xf000
    .set at,0
    .irp register,0x140,0x148,0x150,0x610,0x618,0x620,0x800,0x808,0x810,0xc00,0xf00
    ld 0,\register(11)
    std 0,at(30)
    .set at,at+8
    .endr
    mftb 0
    std 0,at(30)
    .irp class,0,1,2                /* the hypervisor's view of its interrupts: lv1_get_spe_interrupt_status */
    lis 11,-32768
    sldi 11,11,32
    oris 11,11,0x3d
    ori 11,11,0xdf50
    ld 3,0(11)
    li 4,\class
    li 11,67
    sc 1
    .set at,at+8
    std 3,at(30)
    .set at,at+8
    std 4,at(30)
    .endr
    ld 30,144(1)
    addi 1,1,160
    ld 0,16(1)
    mtlr 0
    li 3,0
    blr
    .align 3
    .ascii "OWN_SPU:"
seen:
    .fill 18,8,0
#endif
    .align 3
lend_end:
