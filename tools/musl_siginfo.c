/* Linux SA_SIGINFO, sigaltstack and signal-mask fixture. */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char altstack[16384] __attribute__((aligned(16)));
static volatile int seen;
static volatile int info_ok;
static volatile int alt_ok;
static volatile int mask_ok;

static void handler(int sig, siginfo_t *si, void *uc)
{
    char local;
    seen = sig;
    info_ok = si != NULL && si->si_signo == sig && uc != NULL;
    alt_ok = &local >= altstack && &local < altstack + sizeof(altstack);
    sigset_t cur;
    if (sigprocmask(SIG_BLOCK, NULL, &cur) == 0) {
        mask_ok = sigismember(&cur, SIGUSR1) &&
                  sigismember(&cur, SIGUSR2);
    }
}

int main(void)
{
    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = altstack;
    ss.ss_size = sizeof(altstack);
    if (sigaltstack(&ss, NULL) != 0) {
        printf("sigaltstack failed\n");
        return 1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGUSR2);
    if (sigaction(SIGUSR1, &sa, NULL) != 0) {
        printf("sigaction failed\n");
        return 1;
    }

    sigset_t block;
    sigset_t old;
    sigemptyset(&block);
    sigaddset(&block, SIGUSR2);
    if (sigprocmask(SIG_BLOCK, &block, &old) != 0) {
        printf("sigprocmask failed\n");
        return 1;
    }
    if (raise(SIGUSR1) != 0) {
        printf("raise failed\n");
        return 1;
    }

    sigset_t cur;
    if (sigprocmask(SIG_BLOCK, NULL, &cur) != 0) {
        printf("sigprocmask query failed\n");
        return 1;
    }
    int restored = sigismember(&cur, SIGUSR2) &&
                   !sigismember(&cur, SIGUSR1);
    printf("siginfo sig=%d info=%d alt=%d mask=%d restored=%d\n",
           (int)seen, info_ok, alt_ok, mask_ok, restored);
    if (seen != SIGUSR1 || !info_ok || !alt_ok || !mask_ok || !restored) {
        printf("siginfo/sigaltstack mismatch\n");
        return 1;
    }
    printf("siginfo/sigaltstack: OK\n");
    return 0;
}
