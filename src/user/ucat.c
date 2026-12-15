/* Native cat utility: copy a file byte for byte to stdout. */
#include <stdio.h>

int main(int argc, char **argv)
{
    int from_stdin = argc <= 1;
    const char *path = from_stdin ? "stdin" : argv[1];
    if (argc > 2) {
        fputs("usage: ucat [path]\n", stderr);
        return 1;
    }
    FILE *file = from_stdin ? stdin : fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "ucat: %s: open failed\n", path);
        return 1;
    }
    unsigned char buffer[BUFSIZ];
    size_t count;
    while ((count = fread(buffer, 1, sizeof(buffer), file)) != 0) {
        if (fwrite(buffer, 1, count, stdout) != count) {
            break;
        }
    }
    int failed = ferror(file) || ferror(stdout);
    if ((!from_stdin && fclose(file) == EOF) || fflush(stdout) == EOF ||
        failed) {
        fprintf(stderr, "ucat: %s: I/O failed\n", path);
        return 1;
    }
    return 0;
}
