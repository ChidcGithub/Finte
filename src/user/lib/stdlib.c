#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK_MAGIC 0x46494E54424C4B31ull
#define BLOCK_SIZE  32u
#define HEAP_CHUNK  65536u

typedef struct block {
    size_t size;
    struct block *next;
    int free;
    unsigned pad;
    unsigned long magic;
} block_t;

_Static_assert(sizeof(block_t) == BLOCK_SIZE, "block header size");

static block_t *g_free;

static block_t *find_block(size_t size)
{
    for (block_t *b = g_free; b; b = b->next) {
        if (!b->free || b->size < size) {
            continue;
        }
        if (b->size >= size + BLOCK_SIZE + 16u) {
            block_t *split = (block_t *)((char *)b + BLOCK_SIZE + size);
            split->size = b->size - size - BLOCK_SIZE;
            split->next = b->next;
            split->free = 1;
            split->pad = 0;
            split->magic = BLOCK_MAGIC;
            b->next = split;
            b->size = size;
        }
        b->free = 0;
        return b;
    }
    return NULL;
}

void *malloc(size_t size)
{
    if (size == 0) {
        size = 1;
    }
    size = (size + 15u) & ~(size_t)15u;
    block_t *b = find_block(size);
    if (b) {
        return (char *)b + BLOCK_SIZE;
    }
    size_t chunk = size + BLOCK_SIZE;
    if (chunk < HEAP_CHUNK) {
        chunk = HEAP_CHUNK;
    }
    void *p = mmap(NULL, chunk, 3);
    if (!p) {
        return NULL;
    }
    b = (block_t *)p;
    b->size = chunk - BLOCK_SIZE;
    b->next = g_free;
    b->free = 1;
    b->pad = 0;
    b->magic = BLOCK_MAGIC;
    g_free = b;
    b = find_block(size);
    return b ? (char *)b + BLOCK_SIZE : NULL;
}

void free(void *ptr)
{
    if (!ptr) {
        return;
    }
    block_t *b = (block_t *)((char *)ptr - BLOCK_SIZE);
    if (b->magic != BLOCK_MAGIC) {
        return;
    }
    b->free = 1;
}

void *calloc(size_t count, size_t size)
{
    if (count == 0 || size == 0) {
        return malloc(0);
    }
    if (count > (size_t)-1 / size) {
        return NULL;
    }
    size_t total = count * size;
    void *p = malloc(total);
    if (p) {
        memset(p, 0, total);
    }
    return p;
}

void *realloc(void *ptr, size_t size)
{
    if (!ptr) {
        return malloc(size);
    }
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    block_t *b = (block_t *)((char *)ptr - BLOCK_SIZE);
    size_t old = b->magic == BLOCK_MAGIC ? b->size : 0;
    void *fresh = malloc(size);
    if (!fresh) {
        return NULL;
    }
    if (old) {
        size_t copy = old < size ? old : size;
        memcpy(fresh, ptr, copy);
    }
    free(ptr);
    return fresh;
}

static int digit_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    const char *start = s;
    while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') {
        s++;
    }
    int neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if (base == 0) {
        base = 10;
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            base = 16;
            s += 2;
        }
    } else if (base == 16 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
    }
    unsigned long value = 0;
    int any = 0;
    for (;;) {
        int d = digit_value(*s);
        if (d < 0 || d >= base) {
            break;
        }
        value = value * (unsigned long)base + (unsigned long)d;
        s++;
        any = 1;
    }
    if (end) {
        *end = (char *)(any ? s : start);
    }
    return neg ? (unsigned long)(-(long)value) : value;
}

int atoi(const char *s)
{
    return (int)strtoul(s, NULL, 10);
}
