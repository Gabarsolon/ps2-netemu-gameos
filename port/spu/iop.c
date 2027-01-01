/* In the I/O program: signals for the sound and picture program go into the shadow. */
#include "common.h"

extern volatile unsigned argument[4];       /* where the program has the bits that it wants to send */

void tell(void)
{
    wait_for(1u << 0 | 1u << 20 | 1u << 23);    /* the data comes before the signal, as with sndsigb */
    signal(*(volatile unsigned *)(argument[0] & 0x3FFFC));
}
