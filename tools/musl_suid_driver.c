/* Drop to uid/gid 1000, then exec the root-owned 06755 target. */
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    if (setgid(1000) != 0 || setuid(1000) != 0) {
        perror("suid driver drop");
        return 2;
    }
    char *argv[] = { (char *)"/suid-root.elf", NULL };
    char *envp[] = { NULL };
    execve(argv[0], argv, envp);
    perror("suid driver execve");
    return 3;
}
