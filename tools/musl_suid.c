/* Setuid/setgid target. The test driver runs this as uid/gid 1000 after
 * exec'ing a 06755 root-owned file. Escalation must give euid/egid 0 while
 * the real IDs stay 1000; opening a 0600 root file must succeed, and after
 * dropping back with setuid(1000) the same open must fail with EACCES. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    int ru = (int)getuid();
    int eu = (int)geteuid();
    int rg = (int)getgid();
    int eg = (int)getegid();

    int fd = open("/root-only-suid.txt", O_RDWR);
    int root_open = fd >= 0;
    if (fd >= 0) {
        close(fd);
    }

    int gdrop = setgid(1000);
    int udrop = setuid(1000);
    errno = 0;
    int denied_fd = open("/root-only-suid.txt", O_WRONLY);
    int denied = denied_fd < 0 && errno == EACCES;
    if (denied_fd >= 0) {
        close(denied_fd);
    }
    int reesc = setuid(0);

    printf("suid real_uid=%d euid=%d real_gid=%d egid=%d root_open=%d "
           "setgid=%d setuid=%d denied=%d reesc=%d\n",
           ru, eu, rg, eg, root_open, gdrop, udrop, denied, reesc);
    return ru == 1000 && eu == 0 && rg == 1000 && eg == 0 && root_open &&
                   gdrop == 0 && udrop == 0 && denied && reesc < 0
               ? 0
               : 1;
}
