/* Linux fork, wait4 and signal delivery fixture. */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t got_signal;

static void handler(int sig)
{
    got_signal = sig;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction(SIGUSR1, &sa, 0) != 0) {
        printf("sigaction failed\n");
        return 1;
    }

    pid_t child = fork();
    if (child < 0) {
        printf("fork failed\n");
        return 1;
    }
    if (child == 0) {
        if (kill(getppid(), SIGUSR1) != 0) {
            _exit(2);
        }
        _exit(7);
    }

    int status = 0;
    pid_t waited = waitpid(child, &status, 0);
    printf("fork child=%d waited=%d exited=%d code=%d sig=%d\n",
           (int)child, (int)waited, WIFEXITED(status),
           WIFEXITED(status) ? WEXITSTATUS(status) : -1,
           (int)got_signal);
    if (waited != child || !WIFEXITED(status) || WEXITSTATUS(status) != 7 ||
        got_signal != SIGUSR1) {
        printf("fork/wait/signal mismatch\n");
        return 1;
    }

    got_signal = 0;
    if (raise(SIGUSR1) != 0) {
        printf("raise failed\n");
        return 1;
    }
    printf("raise sig=%d\n", (int)got_signal);
    if (got_signal != SIGUSR1) {
        return 1;
    }
    printf("fork/signal: OK\n");
    return 0;
}
