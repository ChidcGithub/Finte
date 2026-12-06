#include <unistd.h>

extern int main(void);

void _start(void)
{
    int rc = main();
    _exit(rc);
    for (;;) {
    }
}
