/* Exec capability inheritance helper: send on the inherited reply cap in
 * Flow slot 1, proving the cap survived exec alongside the Flow. Raw syscall
 * keeps this helper small for the 192 KiB initrd window. */
#include "syscall.h"

#define SYS_EXIT 60
#define SYS_IPC_SEND 210

void _start(void)
{
    long n = fuser_syscall(SYS_IPC_SEND, 1, (long)"exe!", 4);
    fuser_syscall(SYS_EXIT, n == 4 ? 0 : 1, 0, 0);
    for (;;) {
    }
}
