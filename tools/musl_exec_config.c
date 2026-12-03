/* Non-PIE dynamic executable plus configured shared-library path. */
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

extern int bar_value(void);

int main(void)
{
    int v = bar_value();
    int forked = 0;
    pid_t pid = fork();
    if (pid == 0) {
        _exit(7);
    }
    if (pid > 0) {
        int status = 0;
        if (waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
            WEXITSTATUS(status) == 7) {
            forked = 1;
        }
    }
    printf("configured=%d fork=%d\n", v, forked);
    return (v == 77 && forked) ? 0 : 1;
}
