/* Shared-library validation: libfoo.so is loaded by musl's PT_INTERP from
 * the mounted disk, not by the kernel's main-image loader. */
#include <stdio.h>

extern int foo_value(void);

int main(void)
{
    printf("shared=%d\n", foo_value());
    return 0;
}
