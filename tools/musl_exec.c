/* Validation of the Linux execve path: replace this image with the musl
 * hello fixture and pass a distinctive argv[0]. */
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    char *argv[] = {"exec-child", "extra", NULL};
    char *envp[] = {NULL};
    execve("/musl_hello.elf", argv, envp);
    perror("execve");
    return 1;
}
