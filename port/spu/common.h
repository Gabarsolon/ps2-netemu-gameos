/* Transfers for the glue code. It leaves the program's own tag mask as it was. */
#include <spu_intrinsics.h>
#include <spu_mfcio.h>

#define SHADOW 0x7F000000u                  /* stands in for the local store of the sound and picture program */
#define SIGNAL 0x54000u                     /* line with its first signal register, at +0xc */
#define TAG 31

static inline void wait_for(unsigned tags)
{
    unsigned mask = spu_readch(MFC_RdTagMask);
    spu_writech(MFC_WrTagMask, tags);
    spu_writech(MFC_WrTagUpdate, MFC_TAG_UPDATE_ALL);
    (void)spu_readch(MFC_RdTagStat);
    spu_writech(MFC_WrTagMask, mask);
}

static inline void move(volatile void *here, unsigned there, unsigned size, unsigned command)
{
    spu_mfcdma32(here, there, size, TAG, command);
}

static volatile unsigned line[32] __attribute__((aligned(128)));

/* Changes the signal word in the shadow: adds bits, or takes them all and says which there were. */
static inline unsigned signal(unsigned add)
{
    unsigned old;
    for (;;) {
        spu_mfcdma32(line, SHADOW + SIGNAL, 128, 0, MFC_GETLLAR_CMD);
        (void)spu_readch(MFC_RdAtomicStat);
        old = line[3];
        if (!add && !old)
            return 0;
        line[3] = add ? old | add : 0;
        spu_mfcdma32(line, SHADOW + SIGNAL, 128, 0, MFC_PUTLLC_CMD);
        if (!(spu_readch(MFC_RdAtomicStat) & MFC_PUTLLC_STATUS))
            return old;
    }
}
