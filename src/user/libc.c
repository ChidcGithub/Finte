/* Native user-library smoke test: strings, formatting, malloc and files. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int verify(const char *name, int ok)
{
    if (!ok) {
        printf("[libc] %s=FAIL\n", name);
    }
    return ok;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int ok = 1;
    ok &= verify("strlen", strlen("finte") == 5);
    ok &= verify("strcmp", strcmp("alpha", "alpha") == 0 &&
                           strcmp("alpha", "beta") < 0);
    ok &= verify("memcmp", memcmp("abcd", "abce", 4) < 0);
    ok &= verify("strchr", strchr("finte", 'n') != NULL &&
                           strrchr("finte", 'e') != NULL);
    ok &= verify("strstr", strstr("finte-library", "library") != NULL);

    char fmt[64];
    int n = snprintf(fmt, sizeof(fmt), "%s:%d:%u:0x%x",
                     "lib", 42, 7u, 0x2Au);
    ok &= verify("snprintf", n == 13 && strcmp(fmt, "lib:42:7:0x2a") == 0);
    ok &= verify("atoi", atoi("-42") == -42);
    ok &= verify("strtoul", strtoul("0x2a", NULL, 16) == 42);

    char *block = (char *)malloc(24);
    ok &= verify("malloc", block != NULL);
    if (block) {
        for (int i = 0; i < 24; i++) {
            block[i] = (char)('A' + i);
        }
        block = (char *)realloc(block, 64);
        ok &= verify("realloc", block != NULL);
        if (block) {
            int preserved = 1;
            for (int i = 0; i < 24; i++) {
                if (block[i] != (char)('A' + i)) {
                    preserved = 0;
                }
            }
            ok &= verify("realloc-copy", preserved);
        }
    }

    unsigned char *zeros = (unsigned char *)calloc(16, 4);
    ok &= verify("calloc", zeros != NULL);
    if (zeros) {
        int all_zero = 1;
        for (int i = 0; i < 64; i++) {
            if (zeros[i] != 0) {
                all_zero = 0;
            }
        }
        ok &= verify("calloc-zero", all_zero);
        free(zeros);
    }
    free(block);

    int fd = open("hello.txt", O_RDONLY);
    ok &= verify("open", fd >= 0);
    if (fd >= 0) {
        char buf[8];
        long got = read(fd, buf, 5);
        close(fd);
        ok &= verify("read", got == 5 && buf[0] == 'H' && buf[4] == 'o');
    }
    ok &= verify("getpid", getpid() > 0);

    if (ok) {
        printf("[libc] string=OK format=OK malloc=OK file=OK\n");
        return 0;
    }
    printf("[libc] FAILED\n");
    return 1;
}
