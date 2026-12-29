#include "z.h"
#include <setjmp.h>

// All allocations belong to the current arena. The single-threaded language
// server keeps separate lifetimes for each document and each request.
typedef struct Chunk {
    struct Chunk *prev;
    size_t used, capacity;
    max_align_t data[];
} Chunk;

static Chunk *arena;

Arena swap_arena(Arena next) {
    Arena previous = arena;
    arena = next;
    return previous;
}

void *alloc_zero(size_t size) {
    if (size > SIZE_MAX / 2) die("allocation too large");
    size = align_up(size ? size : 1, _Alignof(max_align_t));
    if (!arena || size > arena->capacity - arena->used) {
        size_t capacity = size > 65536 ? size : 65536;
        Chunk *c = calloc(1, sizeof(*c) + capacity);
        if (!c) die("out of memory");
        c->prev = arena;
        c->capacity = capacity;
        arena = c;
    }
    void *p = (unsigned char *)arena->data + arena->used;
    arena->used += size;
    return p;
}

void free_arena(void) {
    while (arena) {
        Chunk *prev = arena->prev;
        free(arena);
        arena = prev;
    }
}

void push(Vec *v, void *item) {
    if (v->len == v->cap) {
        if (v->cap > SIZE_MAX / 2 / sizeof(void *)) die("too many elements");
        v->cap = v->cap ? 2 * v->cap : 4;
        void **p = alloc_zero(v->cap * sizeof(*p));
        if (v->len) memcpy(p, v->items, v->len * sizeof(*p));
        v->items = p;
    }
    v->items[v->len++] = item;
}

Str copy_n(Str s, size_t n) {
    char *p = alloc_zero(n + 1);
    memcpy(p, s, n);
    return p;
}

static void reserve(Buf *b, size_t n) {
    if (n >= SIZE_MAX - b->len) die("buffer too large");
    size_t need = b->len + n + 1;
    if (need <= b->cap) return;
    size_t cap = b->cap ? b->cap * 2 : 64;
    if (need > cap) cap = need;
    char *p = alloc_zero(cap);
    if (b->len) memcpy(p, b->data, b->len);
    b->data = p;
    b->cap = cap;
}

void write_bytes(Buf *b, Str s, size_t n) {
    reserve(b, n);
    if (n) memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void appendv(Buf *b, Str format, va_list ap) {
    va_list size_args;
    va_copy(size_args, ap);
    int n = vsnprintf(NULL, 0, format, size_args);
    va_end(size_args);
    if (n < 0) die("formatting failed");
    reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, b->cap - b->len, format, ap);
    b->len += (size_t)n;
}

void append(Buf *b, Str format, ...) {
    va_list ap;
    va_start(ap, format);
    appendv(b, format, ap);
    va_end(ap);
}

Str fmt(Str format, ...) {
    Buf b = {0};
    va_list ap;
    va_start(ap, format);
    appendv(&b, format, ap);
    va_end(ap);
    return b.data;
}

static Str source_path, source_text;

typedef struct {
    jmp_buf jump;
    Diagnostic *diagnostic;
} ErrorHandler;
static ErrorHandler *handler;

// Only source diagnostics are recoverable. Fatal system errors still use die().
bool capture_error(void (*action)(void *), void *data, Diagnostic *diagnostic) {
    ErrorHandler *previous = handler;
    ErrorHandler current;
    current.diagnostic = diagnostic;
    handler = &current;
    if (setjmp(current.jump)) {
        handler = previous;
        return false;
    }
    action(data);
    handler = previous;
    return true;
}

void set_source(Str path, Str source) {
    source_path = path;
    source_text = source;
}

_Noreturn void die(Str format, ...) {
    va_list ap;
    va_start(ap, format);
    fputs("z: ", stderr);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(EXIT_FAILURE);
}

_Noreturn void error(Pos pos, Str format, ...) {
    va_list ap;
    va_start(ap, format);
    if (handler) {
        Buf message = {0};
        appendv(&message, format, ap);
        va_end(ap);
        *handler->diagnostic = (Diagnostic){pos, message.data};
        longjmp(handler->jump, 1);
    }
    fprintf(stderr, "%s:%zu:%zu: error: ", source_path, pos.line, pos.column);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fputc('\n', stderr);
    Str s = source_text;
    for (size_t i = 1; i < pos.line; i++) {
        s = strchr(s, '\n');
        if (!s) exit(EXIT_FAILURE);
        s++;
    }
    if (*s) {
        size_t width = strcspn(s, "\r\n");
        fputs("  ", stderr);
        fwrite(s, 1, width, stderr);
        fputs("\n  ", stderr);
        for (size_t i = 0; i < width && i + 1 < pos.column; i++) {
            if ((s[i] & 0xc0) != 0x80) fputc(s[i] == '\t' ? '\t' : ' ', stderr);
        }
        fputs("^\n", stderr);
    }
    exit(EXIT_FAILURE);
}
