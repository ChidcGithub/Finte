#ifndef FINTE_USER_STDLIB_H
#define FINTE_USER_STDLIB_H

#include <stddef.h>

void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);

int atoi(const char *s);
unsigned long strtoul(const char *s, char **end, int base);

#endif /* FINTE_USER_STDLIB_H */
