#include <unistd.h>
#include <stdio.h>

extern int main(int argc, char **argv);

void __libc_start_main(int argc, char **argv)
{
    int status = main(argc, argv);
    if (fflush(NULL) == EOF && status == 0) {
        status = 1;
    }
    _exit(status);
}

#if defined(__aarch64__)
__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile(
        "mov x29, xzr\n"
        "mov x30, xzr\n"
        "ldr x0, [sp]\n"
        "add x1, sp, #8\n"
        "bl __libc_start_main\n"
        "b .\n"
        ::: "memory");
}
#else
__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile(
        "xor %%rbp, %%rbp\n"
        "mov (%%rsp), %%rdi\n"
        "lea 8(%%rsp), %%rsi\n"
        "and $-16, %%rsp\n"
        "call __libc_start_main\n"
        "hlt\n"
        ::: "memory");
}
#endif
