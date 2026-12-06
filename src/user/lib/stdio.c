#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct sink {
    char *buf;
    size_t cap;
    size_t len;
} sink_t;

static void sink_char(sink_t *out, char c)
{
    if (out->cap && out->len + 1 < out->cap) {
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
    char *digits = sink_digits(end, value, base, upper);
    size_t dlen = (size_t)(end - digits);
    while (precision > (int)dlen) {
        *--digits = '0';
        dlen++;
    }
    size_t plen = prefix ? strlen(prefix) : 0;
    size_t total = dlen + plen + (negative ? 1u : 0u);
    int pad = width > (int)total ? width - (int)total : 0;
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
    for (size_t i = 0; i < dlen; i++) {
        sink_char(out, digits[i]);
    }
    if (left) {
        sink_repeat(out, ' ', pad);
    }
}

int vsnprintf(char *buf, size_t cap, const char *format, va_list args)
{
    sink_t out;
    out.buf = buf;
    out.cap = cap;
    out.len = 0;
    if (cap) {
        buf[0] = 0;
    }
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
            size_t n = strlen(s);
            if (precision >= 0 && n > (size_t)precision) {
                n = (size_t)precision;
            }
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
    if (cap) {
        size_t end = out.len < cap - 1u ? out.len : cap - 1u;
        buf[end] = 0;
    }
    return (int)out.len;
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
    char buf[1024];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(buf, sizeof(buf), format, args);
    va_end(args);
    if (n < 0) {
        return n;
    }
    size_t len = (size_t)n;
    if (len >= sizeof(buf)) {
        len = sizeof(buf) - 1u;
    }
    return (int)write(1, buf, len);
}

int puts(const char *s)
{
    size_t n = strlen(s);
    if (write(1, s, n) < 0) {
        return -1;
    }
    return write(1, "\n", 1) < 0 ? -1 : 0;
}

int putchar(int c)
{
    char ch = (char)c;
    return write(1, &ch, 1) == 1 ? c : -1;
}
