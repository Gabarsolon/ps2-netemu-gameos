/* The XMB starts this program, and this program starts the port. The XMB refuses to start the port itself (80010006, the
 * reason is not known), but another process can. */
#include <sys/process.h>

int main(void)
{
    sysProcessExitSpawn2("/dev_hdd0/game/TESTHIM01/USRDIR/PORT.SELF", NULL, NULL, 0, 0, 1001, SYS_PROCESS_SPAWN_STACK_SIZE_64K);
    return 0;
}
