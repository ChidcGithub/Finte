#ifndef FINTE_USER_STDIO_H
#define FINTE_USER_STDIO_H

#include <stdarg.h>
#include <stddef.h>

int printf(const char *format, ...);
int snprintf(char *buf, size_t cap, const char *format, ...);
int vsnprintf(char *buf, size_t cap, const char *format, va_list args);
int puts(const char *s);
int putchar(int c);

#endif /* FINTE_USER_STDIO_H */
