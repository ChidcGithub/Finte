#include <stdio.h>
#include <string.h>
#include <unistd.h>

struct finte_file_stream {
    int fd;
    int flags;
    int used;
    int unbuffered;
    int eof;
    int error;
    size_t pos;
    size_t len;
    char buffer[BUFSIZ];
};

static FILE file_pool[8];
static FILE stdin_object = {.fd = 0, .flags = O_RDONLY, .used = 1};
static FILE stdout_object = {
    .fd = 1, .flags = O_WRONLY, .used = 1, .unbuffered = 1
};
static FILE stderr_object = {
    .fd = 2, .flags = O_WRONLY, .used = 1, .unbuffered = 1
};
FILE *stdin = &stdin_object;
FILE *stdout = &stdout_object;
FILE *stderr = &stderr_object;

static FILE *stream_alloc(void)
{
    for (size_t i = 0; i < sizeof(file_pool) / sizeof(file_pool[0]); i++) {
        if (!file_pool[i].used) {
            memset(&file_pool[i], 0, sizeof(file_pool[i]));
            file_pool[i].used = 1;
            return &file_pool[i];
        }
    }
    return NULL;
}

static int stream_read_buffer(FILE *stream)
{
    long n = read(stream->fd, stream->buffer, sizeof(stream->buffer));
    stream->pos = 0;
    stream->len = n > 0 ? (size_t)n : 0;
    if (n == 0) {
        stream->eof = 1;
    } else if (n < 0) {
        stream->error = 1;
    }
    return n > 0 ? 0 : -1;
}

FILE *fopen(const char *path, const char *mode)
{
    if (!path || !mode || !mode[0] ||
        (mode[1] && (mode[1] != 'b' || mode[2]))) {
        return NULL;
    }
    int flags = 0;
    if (mode[0] == 'r') {
        flags = O_RDONLY;
    } else if (mode[0] == 'w') {
        flags = O_WRONLY | O_CREAT | O_TRUNC;
    } else {
        return NULL;
    }
    FILE *stream = stream_alloc();
    if (!stream) {
        return NULL;
    }
    int fd = open(path, flags);
    if (fd < 0) {
        stream->used = 0;
        return NULL;
    }
    stream->fd = fd;
    stream->flags = flags;
    return stream;
}

static int stream_flush_output(FILE *stream)
{
    if (!stream->used || !(stream->flags & O_WRONLY)) {
        return 0;
    }
    size_t written = 0;
    while (written < stream->len) {
        long n = write(stream->fd, stream->buffer + written,
                       stream->len - written);
        if (n <= 0) {
            stream->len -= written;
            memmove(stream->buffer, stream->buffer + written, stream->len);
            stream->error = 1;
            return EOF;
        }
        written += (size_t)n;
    }
    stream->len = 0;
    return 0;
}

int fflush(FILE *stream)
{
    if (!stream) {
        int rc = 0;
        if (stream_flush_output(stdout) != 0) {
            rc = EOF;
        }
        if (stream_flush_output(stderr) != 0) {
            rc = EOF;
        }
        for (size_t i = 0; i < sizeof(file_pool) / sizeof(file_pool[0]); i++) {
            FILE *file = &file_pool[i];
            if (stream_flush_output(file) != 0) {
                rc = EOF;
            }
        }
        return rc;
    }
    if (!stream->used) {
        return EOF;
    }
    return stream_flush_output(stream);
}

int fclose(FILE *stream)
{
    if (!stream || !stream->used) {
        return EOF;
    }
    int flush_rc = fflush(stream);
    int rc = close(stream->fd);
    stream->used = 0;
    return rc == 0 && flush_rc == 0 ? 0 : EOF;
}

size_t fread(void *ptr, size_t size, size_t count, FILE *stream)
{
    if (!stream || !stream->used || size == 0 || count == 0) {
        return 0;
    }
    if (!ptr || !(stream->flags & O_RDONLY) || count > (size_t)-1 / size) {
        stream->error = 1;
        return 0;
    }
    size_t total = size * count;
    size_t copied = 0;
    while (copied < total && !stream->eof) {
        if (stream->pos == stream->len && stream_read_buffer(stream) != 0) {
            break;
        }
        size_t available = stream->len - stream->pos;
        size_t take = available < total - copied ? available : total - copied;
        memcpy((char *)ptr + copied, stream->buffer + stream->pos, take);
        stream->pos += take;
        copied += take;
    }
    return copied / size;
}

size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream)
{
    if (!stream || !stream->used || size == 0 || count == 0) {
        return 0;
    }
    if (!ptr || !(stream->flags & O_WRONLY) || count > (size_t)-1 / size) {
        stream->error = 1;
        return 0;
    }
    size_t total = size * count;
    size_t written = 0;
    while (written < total) {
        if (stream->unbuffered) {
            size_t chunk = total - written;
            if (chunk > 1024u * 1024u) {
                chunk = 1024u * 1024u;
            }
            long n = write(stream->fd, (const char *)ptr + written, chunk);
            if (n <= 0) {
                stream->error = 1;
                break;
            }
            written += (size_t)n;
            continue;
        }
        if (stream->len == sizeof(stream->buffer) &&
            stream_flush_output(stream) != 0) {
            break;
        }
        size_t space = sizeof(stream->buffer) - stream->len;
        size_t chunk = total - written;
        if (chunk > space) {
            chunk = space;
        }
        memcpy(stream->buffer + stream->len,
               (const char *)ptr + written, chunk);
        stream->len += chunk;
        written += chunk;
    }
    return written / size;
}

int fgetc(FILE *stream)
{
    unsigned char c;
    return fread(&c, 1, 1, stream) == 1 ? c : EOF;
}

int fputc(int c, FILE *stream)
{
    unsigned char ch = (unsigned char)c;
    return fwrite(&ch, 1, 1, stream) == 1 ? ch : EOF;
}

char *fgets(char *s, int size, FILE *stream)
{
    if (!s || size <= 0 || !stream || !stream->used) {
        return NULL;
    }
    if (size == 1) {
        *s = 0;
        return s;
    }
    int n = 0;
    while (n + 1 < size) {
        int c = fgetc(stream);
        if (c == EOF) {
            if (!feof(stream)) {
                return NULL;
            }
            break;
        }
        s[n++] = (char)c;
        if (c == '\n') {
            break;
        }
    }
    if (n == 0) {
        return NULL;
    }
    s[n] = 0;
    return s;
}

int fputs(const char *s, FILE *stream)
{
    if (!s) {
        return EOF;
    }
    size_t n = strlen(s);
    return fwrite(s, 1, n, stream) == n ? 0 : EOF;
}

int feof(FILE *stream)
{
    return stream && stream->eof;
}

int ferror(FILE *stream)
{
    return stream && stream->error;
}

void clearerr(FILE *stream)
{
    if (stream) {
        stream->eof = 0;
        stream->error = 0;
    }
}

typedef struct sink {
    char *buf;
    size_t cap;
    size_t len;
    FILE *stream;
    size_t pending;
    int failed;
} sink_t;

static void sink_flush(sink_t *out)
{
    if (!out->failed && out->pending) {
        out->failed = fwrite(out->buf, 1, out->pending, out->stream) !=
                      out->pending;
        out->pending = 0;
    }
}

static void sink_char(sink_t *out, char c)
{
    if (out->stream) {
        if (!out->failed) {
            out->buf[out->pending++] = c;
            if (out->pending == out->cap) {
                sink_flush(out);
            }
        }
    } else if (out->cap && out->len + 1 < out->cap) {
        out->buf[out->len] = c;
    }
    out->len++;
}

static void sink_repeat(sink_t *out, char c, int count)
{
    while (count-- > 0) {
        sink_char(out, c);
    }
}

static char *sink_digits(char *end, unsigned long long value, int base,
                         int upper)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (value == 0) {
        *--end = '0';
        return end;
    }
    while (value) {
        *--end = digits[value % (unsigned)base];
        value /= (unsigned)base;
    }
    return end;
}

static void sink_number(sink_t *out, unsigned long long value, int negative,
                        int base, int upper, int left, int zero, int width,
                        int precision, const char *prefix)
{
    char tmp[64];
    char *end = tmp + sizeof(tmp);
    char *digits = value == 0 && precision == 0 && !prefix
        ? end : sink_digits(end, value, base, upper);
    size_t dlen = (size_t)(end - digits);
    int zeros = precision > (int)dlen ? precision - (int)dlen : 0;
    size_t plen = prefix ? strlen(prefix) : 0;
    size_t total = dlen + (size_t)zeros + plen + (negative ? 1u : 0u);
    int pad = width > (int)total ? width - (int)total : 0;
    zero = zero && precision < 0;
    if (!left && !zero) {
        sink_repeat(out, ' ', pad);
    }
    if (prefix) {
        while (*prefix) {
            sink_char(out, *prefix++);
        }
    }
    if (negative) {
        sink_char(out, '-');
    }
    if (!left && zero) {
        sink_repeat(out, '0', pad);
    }
    sink_repeat(out, '0', zeros);
    for (size_t i = 0; i < dlen; i++) {
        sink_char(out, digits[i]);
    }
    if (left) {
        sink_repeat(out, ' ', pad);
    }
}

static void format_to(sink_t *sink, const char *format, va_list args)
{
    sink_t out = *sink;
    for (const char *p = format; *p; p++) {
        if (*p != '%') {
            sink_char(&out, *p);
            continue;
        }
        p++;
        if (*p == '%') {
            sink_char(&out, '%');
            continue;
        }
        int left = 0;
        int zero = 0;
        while (*p == '-' || *p == '0' || *p == '+' || *p == ' ') {
            if (*p == '-') {
                left = 1;
            } else if (*p == '0') {
                zero = 1;
            }
            p++;
        }
        int width = 0;
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            if (width > 999) {
                width = 999;
            }
            p++;
        }
        int precision = -1;
        if (*p == '.') {
            p++;
            precision = 0;
            while (*p >= '0' && *p <= '9') {
                precision = precision * 10 + (*p - '0');
                if (precision > 999) {
                    precision = 999;
                }
                p++;
            }
        }
        int length = 0;
        while (*p == 'l' || *p == 'z') {
            if (*p == 'l') {
                length++;
            } else {
                length = 2;
            }
            p++;
        }
        char spec = *p;
        if (spec == 0) {
            break;
        }
        if (spec == 's') {
            const char *s = va_arg(args, const char *);
            if (!s) {
                s = "(null)";
            }
            size_t n = precision < 0 ? strlen(s) : strnlen(s, (size_t)precision);
            int pad = width > (int)n ? width - (int)n : 0;
            if (!left) {
                sink_repeat(&out, ' ', pad);
            }
            for (size_t i = 0; i < n; i++) {
                sink_char(&out, s[i]);
            }
            if (left) {
                sink_repeat(&out, ' ', pad);
            }
        } else if (spec == 'c') {
            int c = va_arg(args, int);
            int pad = width > 1 ? width - 1 : 0;
            if (!left) {
                sink_repeat(&out, ' ', pad);
            }
            sink_char(&out, (char)c);
            if (left) {
                sink_repeat(&out, ' ', pad);
            }
        } else if (spec == 'd' || spec == 'i') {
            long long value;
            if (length >= 2) {
                value = va_arg(args, long long);
            } else if (length == 1) {
                value = va_arg(args, long);
            } else {
                value = va_arg(args, int);
            }
            int neg = value < 0;
            unsigned long long mag = neg
                ? (unsigned long long)(-(value + 1)) + 1ull
                : (unsigned long long)value;
            sink_number(&out, mag, neg, 10, 0, left, zero, width, precision,
                        NULL);
        } else if (spec == 'u' || spec == 'x' || spec == 'X' ||
                   spec == 'o' || spec == 'p') {
            unsigned long long value;
            if (spec == 'p') {
                value = (unsigned long long)(unsigned long)
                    va_arg(args, void *);
            } else if (length >= 2) {
                value = va_arg(args, unsigned long long);
            } else if (length == 1) {
                value = va_arg(args, unsigned long);
            } else {
                value = va_arg(args, unsigned int);
            }
            int base = spec == 'o' ? 8 : (spec == 'u' ? 10 : 16);
            int upper = spec == 'X';
            const char *prefix = spec == 'p' ? "0x" : NULL;
            sink_number(&out, value, 0, base, upper, left, zero, width,
                        precision, prefix);
        } else {
            sink_char(&out, '%');
            sink_char(&out, spec);
        }
    }
    *sink = out;
}

int vsnprintf(char *buf, size_t cap, const char *format, va_list args)
{
    sink_t out = {.buf = buf, .cap = cap};
    format_to(&out, format, args);
    if (cap) {
        size_t end = out.len < cap - 1u ? out.len : cap - 1u;
        buf[end] = 0;
    }
    return (int)out.len;
}

int vfprintf(FILE *stream, const char *format, va_list args)
{
    if (!stream || !stream->used || !(stream->flags & O_WRONLY)) {
        if (stream && stream->used) {
            stream->error = 1;
        }
        return EOF;
    }
    char buffer[BUFSIZ];
    sink_t out = {.buf = buffer, .cap = sizeof(buffer), .stream = stream};
    format_to(&out, format, args);
    sink_flush(&out);
    return out.failed ? EOF : (int)out.len;
}

int fprintf(FILE *stream, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vfprintf(stream, format, args);
    va_end(args);
    return n;
}

int snprintf(char *buf, size_t cap, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buf, cap, format, args);
    va_end(args);
    return n;
}

int printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vfprintf(stdout, format, args);
    va_end(args);
    return n;
}

int puts(const char *s)
{
    if (fputs(s, stdout) == EOF) {
        return -1;
    }
    return fputc('\n', stdout) == EOF ? -1 : 0;
}

int putchar(int c)
{
    return fputc(c, stdout);
}
