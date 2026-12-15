#ifndef FINTE_USER_STDIO_H
#define FINTE_USER_STDIO_H

#include <stdarg.h>
#include <stddef.h>

typedef struct finte_file_stream FILE;

#define EOF (-1)
#define BUFSIZ 256

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

FILE *fopen(const char *path, const char *mode);
int fclose(FILE *stream);
int fflush(FILE *stream);
size_t fread(void *ptr, size_t size, size_t count, FILE *stream);
size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream);
int fgetc(FILE *stream);
int fputc(int c, FILE *stream);
char *fgets(char *s, int size, FILE *stream);
int fputs(const char *s, FILE *stream);
int feof(FILE *stream);
int ferror(FILE *stream);
void clearerr(FILE *stream);
int fprintf(FILE *stream, const char *format, ...);
int vfprintf(FILE *stream, const char *format, va_list args);
int printf(const char *format, ...);
int snprintf(char *buf, size_t cap, const char *format, ...);
int vsnprintf(char *buf, size_t cap, const char *format, va_list args);
int puts(const char *s);
int putchar(int c);

#endif /* FINTE_USER_STDIO_H */
