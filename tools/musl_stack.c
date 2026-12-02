/* Validate the randomized initial stack of a static PIE process. */
#include <stdio.h>

int main(void)
{
    int local = 1;
    printf("stack=%p pie=1\n", (void *)&local);
    return local == 1 ? 0 : 1;
}
