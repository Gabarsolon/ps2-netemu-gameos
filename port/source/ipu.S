/* The PS2's video decoder, seen from the main CPU. In the emulator the decoder is an SPU program, and six small routines at
 * 0x125bc8 to 0x125fa8 stand in for reads and writes of its registers. Every command there is a message to the SPU and back.
 * Sony's video library reads the padding between pictures, and whole pictures that it skips, byte by byte with command 4 ("read
 * n bits"), tens of thousands of times for each picture.
 *
 * So the decoder now sends the next 64 bits of the stream and its position along with each result of command 4 (see look_ahead
 * in spu/video.c). As long as no other message has gone to it since, the next commands 4 and all reads of the registers are
 * answered here, without the SPU. Only the sum of the bits is kept. The next command that needs the SPU takes them along, or
 * "flush" sends them first as one command.
 *
 * tools/merge.py copies this block into the emulator, to the address in its head, and puts the branches there. So branches
 * inside are relative, and those into the emulator absolute. r12 is the emulator's base register. Its record of the decoder:
 * 6000(r12) number of the last message, 6004 state (1 and 5: command 3 or 4 sent, 2 and 6: its result has been read),
 * 6008 control register, 6016 last result, 6032 a message is still unanswered, 6440 to 6464 room for r1 to r4. -1708(r12) is
 * the decoder's memory: command at 0x10, number of the last answer at 0x70, result of command 4 at 0xa0, its position at 0x90.
 * The routines may change cr0 and nothing else but their result. */
#define NUMBER 0                /* of the message that the bits came with */
#define CURRENT 4               /* 32 bits: the result of that message */
#define AHEAD 8                 /* 64 bits: what follows it in the stream */
#define SKIPPED 16              /* how many bits have been read here since then */
#define LOW 20                  /* the 32 bits after those: the result of the last command 4 */
#define POSITION 24             /* the position register at that message */
#define LINK 32

    .section ".data"
    .balign 128
    .globl ipu_ahead
ipu_ahead:
    .long -1                    /* NUMBER: no message yet */
    .space 124

    .section ".rodata.emu_code","a"
    .align 4
    .ascii "EMUCODE1"           /* head: where it goes, size, number of branches, then from and to for each */
    .long 0x17000, code_end-code, 6, 0
    .long 0x125bc8, read_control-code
    .long 0x125c78, read_result-code
    .long 0x125d84, read_top-code
    .long 0x125e04, read_position-code
    .long 0x125e78, write_command-code
    .long 0x125f44, write_control-code

    .macro ENTER
    std 1,6440(12)
    std 2,6448(12)
    std 3,6456(12)
    lis 3,ipu_ahead@ha
    addi 3,3,ipu_ahead@l
    .endm
    .macro FLUSH
    mflr 1
    std 1,LINK(3)
    bl flush
    ld 1,LINK(3)
    mtlr 1
    .endm
    .macro FLUSH_IF_SKIPPED
    lwz 2,SKIPPED(3)
    cmpwi 2,0
    beq+ 1f
    FLUSH
1:
    .endm
    .macro ENTER_READ here      /* goes on at "here" if the answer is known */
    ENTER
    lwz 1,6000(12)
    lwz 2,NUMBER(3)
    cmpw 1,2
    beq \here
    FLUSH_IF_SKIPPED
    .endm
    .macro LEAVE
    ld 1,6440(12)
    ld 2,6448(12)
    ld 3,6456(12)
    blr
    .endm

code:
/* 0x10002010, result in r15 */
read_control:
    ENTER_READ 2f
    ba 0x125bd4
2:  ba 0x125bd4                 /* its fill level changes while the game waits for data: no copy, but no need to flush either */

/* 0x10002000, result in r15 */
read_result:
    ENTER_READ 3f
    lwz 1,6004(12)
    cmpwi 1,5
    beq 4f
    ba 0x125c84
3:  lwz 15,LOW(3)
    LEAVE
4:  li 1,0
    stw 1,6032(12)
    lwz 3,-1708(12)
    lwz 1,6000(12)
    clrldi 1,1,57
5:  ld 15,0xa0(3)
    rldicl 2,15,16,56
    cmpd 1,2
    bne 5b
    rldicl 2,15,5,63            /* 0x08000000 in the control value: the next bits are there */
    cmpwi 2,0
    beq 7f
    lwz 2,0x90(3)
    ld 1,0xa8(3)
    lis 3,ipu_ahead@ha
    addi 3,3,ipu_ahead@l
    std 1,AHEAD(3)
    stw 2,POSITION(3)
    stw 15,CURRENT(3)
    stw 15,LOW(3)
    lwz 1,6000(12)
    stw 1,NUMBER(3)
    li 2,1
    sldi 2,2,59
    andc 15,15,2
7:  std 15,6016(12)
    rldicl 15,15,1,31           /* bit 63 says busy, the low half is the result */
    rotldi 15,15,63
    li 1,6
    stw 1,6004(12)
    LEAVE

/* 0x10002030, result in r15 */
read_top:
    ENTER_READ 3b
    ba 0x125d90

/* 0x10002020, result in r15 */
read_position:
    ENTER_READ 2f
    ba 0x125e10
2:  lwz 2,-1708(12)             /* the fill level in it changes, too, so only the bits read here are added */
5:  lwz 15,0x70(2)
    cmpw 15,1
    bne 5b
    lwz 15,0x50(2)
    lwz 1,SKIPPED(3)
    add 15,15,1
    LEAVE

/* 0x10002000, value in r0 */
write_command:
    ENTER
    rlwinm 1,0,4,28,31
    cmpwi 1,4
    bne 5f
    lwz 1,6000(12)
    lwz 2,NUMBER(3)
    cmpw 1,2
    bne 4f
    /* Here as long as one more command of this size can still go to the SPU together with these bits (it takes 63 at most), and
     * the position stays in the same 16 bytes of the stream: at their end other parts of the registers change too. */
    lwz 2,SKIPPED(3)
    clrlwi 1,0,26
    add 2,2,1
    add 1,2,1
    cmpwi 1,63
    bgt 4f
    lwz 1,POSITION(3)
    clrlwi 1,1,25
    add 1,1,2
    cmpwi 1,127
    bgt 4f
    stw 2,SKIPPED(3)
    cmpwi 2,32
    blt 2f
    ld 1,AHEAD(3)
    addi 2,2,-32
    b 3f
2:  ld 1,CURRENT(3)
3:  sld 1,1,2
    srdi 1,1,32
    stw 1,LOW(3)
    li 0,2                      /* r0 holds the address of the PS2 memory, for the next access of the generated code */
    sldi 0,0,29
    LEAVE
4:  lwz 2,SKIPPED(3)            /* goes to the SPU, with the bits read here */
    clrlwi 1,0,26
    add 1,1,2
    cmpwi 1,63
    bgt 5f
    add 0,0,2
    li 2,0
    stw 2,SKIPPED(3)
    ba 0x125e84
5:  FLUSH_IF_SKIPPED
    ba 0x125e84

/* 0x10002010, value in r0. The emulator's routine has saved r1 and r2 */
write_control:
    stw 0,6008(12)
    std 3,6456(12)
    lis 3,ipu_ahead@ha
    addi 3,3,ipu_ahead@l
    FLUSH_IF_SKIPPED
    ba 0x125f4c

/* Sends the bits read here to the SPU as one command 4 and waits until it is done. r3: ipu_ahead. Changes r1 and r2 */
flush:
    std 4,6464(12)
    lwz 2,-1708(12)
    lwz 1,6000(12)
1:  lwz 4,0x70(2)
    cmpw 4,1
    bne 1b
    lwz 4,SKIPPED(3)
    oris 4,4,0x4000
    sldi 4,4,32
    std 4,0x10(2)
    addi 1,1,1
    stw 1,6000(12)
    li 4,0
    stw 4,SKIPPED(3)
    stw 4,6032(12)
    stw 4,6004(12)
2:  lwz 4,0x70(2)
    cmpw 4,1
    bne 2b
    ld 4,6464(12)
    blr
code_end:
