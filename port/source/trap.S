/* Where every stub of tools/kcalls.py arrives. The caller's r1 is 0x500 above r1, r0, LR and CTR are in the frame.
 * Everything a C function may change is saved, so the emulator sees only what the call is meant to change. */
    /* a function that C code can call: descriptor and code */
#define FUNCTION(name) \
    .section ".opd","aw"; .align 2; .globl name; name: .long .L.##name, .TOC.; .type name, @function; \
    .section ".text.port_trap","ax"; .L.##name:
    .section ".text.port_trap","ax"
    .globl port_trap
port_trap:
    .irp n,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    std \n,0x118+8*\n(1)
    .endr
    mfcr 0
    std 0,0x218(1)
    mfxer 0
    std 0,0x220(1)
    mflr 0                      /* in the stub, just after its bl */
    std 0,0x228(1)
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13
    stfd \n,0x230+8*\n(1)
    .endr
    mffs 0
    stfd 0,0x2a0(1)
    li 4,0x2b0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19
    stvx \n,4,1
    addi 4,4,16
    .endr
    lis 5,port_state@h
    ori 5,5,port_state@l
    ld 2,0(5)                   /* the port's own table of contents */
    ld 6,24(5)                  /* the main CPU thread is known by its stack */
    ld 7,32(5)
    ld 13,8(5)
    cmpld 1,6
    blt 1f
    cmpld 1,7
    bge 1f
    ld 13,16(5)
1:  mr 3,1
    bl port_dispatch
    nop
    li 4,0x2b0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19
    lvx \n,4,1
    addi 4,4,16
    .endr
    lfd 0,0x2a0(1)
    mtfsf 0xff,0
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13
    lfd \n,0x230+8*\n(1)
    .endr
    ld 0,0x110(1)
    mtctr 0
    ld 0,0x220(1)
    mtxer 0
    ld 0,0x218(1)
    mtcr 0
    ld 0,0x228(1)
    mtlr 0                      /* back into the stub, which restores r0, LR and r1 */
    .irp n,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ld \n,0x118+8*\n(1)
    .endr
    ld 0,0x108(1)
    blr

/* u64 emu_call(u64 code, const u64 args[8]): runs one of the emulator's functions with its own table of contents. */
    FUNCTION(emu_call)
    mflr 0
    std 0,16(1)
    mfcr 0
    std 0,8(1)
    stdu 1,-0x140(1)
    std 2,0x70(1)
    .irp n,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    std \n,0x78+8*(\n-13)(1)
    .endr
    ld 0,64(4)                  /* args[8]: where to keep r1 for emu_leave, or 0 */
    cmpdi 0,0,0
    beq 1f
    mr 11,0
    std 1,0(11)
1:  mtctr 3
    mr 11,4
    ld 3,0(11)
    ld 4,8(11)
    ld 5,16(11)
    ld 6,24(11)
    ld 7,32(11)
    ld 8,40(11)
    ld 9,48(11)
    ld 10,56(11)
    lis 2,0x75
    ori 2,2,0x1280
    lis 12,0x75
    bctrl
.Lemu_call_ends:
    ld 2,0x70(1)
    .irp n,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ld \n,0x78+8*(\n-13)(1)
    .endr
    addi 1,1,0x140
    ld 0,8(1)
    mtcr 0
    ld 0,16(1)
    mtlr 0
    blr

/* void emu_leave(u64 sp): ends the emu_call that stored this sp, from anywhere below it. */
    FUNCTION(emu_leave)
    mr 1,3
    b .Lemu_call_ends

/* void task_switch(u64 *save_sp, u64 new_sp): leaves one task's stack and continues another one where it left. */
    FUNCTION(task_switch)
    mflr 0
    std 0,16(1)
    mfcr 0
    std 0,8(1)
    stdu 1,-0x2a0(1)
    .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    std \n,0x70+8*(\n-14)(1)
    stfd \n,0x100+8*(\n-14)(1)
    .endr
    li 5,0x1a0
    .irp n,20,21,22,23,24,25,26,27,28,29,30,31
    stvx \n,5,1
    addi 5,5,16
    .endr
    std 1,0(3)
    mr 1,4
    li 5,0x1a0
    .irp n,20,21,22,23,24,25,26,27,28,29,30,31
    lvx \n,5,1
    addi 5,5,16
    .endr
    .irp n,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    ld \n,0x70+8*(\n-14)(1)
    lfd \n,0x100+8*(\n-14)(1)
    .endr
    addi 1,1,0x2a0
    ld 0,8(1)
    mtcr 0
    ld 0,16(1)
    mtlr 0
    blr
