// 64-bit Z runtime. Shared accounting, with OS-specific mapping and I/O.
#define _GNU_SOURCE
#if (defined(Z_LINUX) && (!defined(__linux__) || defined(__ANDROID__))) || \
    (defined(Z_ANDROID) && !defined(__ANDROID__)) || \
    (defined(Z_MACOS) && !defined(__APPLE__)) || \
    (defined(Z_WINDOWS) && !defined(_WIN32)) || \
    (defined(Z_ARM64) && !defined(__aarch64__) && !defined(_M_ARM64)) || \
    (defined(Z_X64) && !defined(__x86_64__) && !defined(_M_X64))
#error The runtime C compiler does not match the requested Z target
#endif
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

_Static_assert(sizeof(void *) == 8 && sizeof(size_t) == 8, "64-bit target required");

static void *map_pages(uint64_t size) {
#ifdef _WIN32
    return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}

static int free_pages(void *p, uint64_t size) {
#ifdef _WIN32
    (void)size;
    return VirtualFree(p, 0, MEM_RELEASE) ? 0 : -1;
#else
    return munmap(p, size);
#endif
}

static uint64_t page_size(void) {
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwPageSize;
#else
    long n = sysconf(_SC_PAGESIZE);
    return n > 0 ? (uint64_t)n : 0;
#endif
}

typedef struct {
    uint64_t used, peak;
    uint64_t temp_capacity, temp_used, temp_peak;
    uint64_t dynamic_limit, dynamic_used, dynamic_peak;
    uint64_t live, page_size, argc;
    char **argv;
    const char *error;
    unsigned char reserved[24];
} Context;

enum Kind { FREE, FILE_HANDLE, TEMP, DYNAMIC };
typedef struct {
    void *data;
    uint64_t size;
    uint64_t capacity;
    enum Kind kind;
    int fd;
} Resource;

_Static_assert(sizeof(Context) == 128, "metadata layout mismatch");
_Static_assert(sizeof(Resource) == 32, "resource layout mismatch");

extern const uint64_t z_frame_bytes;
extern void z_entry(Context *);

void z_fail(Context *ctx, const char *error) {
    if (!ctx->error) ctx->error = error;
}

int z_failed(Context *ctx) { return ctx->error != NULL; }

_Noreturn void z_panic(const char *msg, uint64_t line) {
    fprintf(stderr, "Z panic at line %" PRIu64 ": %s\n", line, msg);
    exit(2);
}

static unsigned char *frames(Context *ctx) { return (unsigned char *)(ctx + 1); }

void *z_enter(Context *ctx, uint64_t size) {
    if (size > z_frame_bytes - ctx->used) z_panic("fixed memory plan exceeded", 0);
    void *base = frames(ctx) + ctx->used;
    ctx->used += size;
    if (ctx->used > ctx->peak) ctx->peak = ctx->used;
    return base;
}

void z_leave(Context *ctx, unsigned char *base) {
    ctx->used = (uint64_t)(base - frames(ctx));
}

void z_open(Context *ctx, Resource *r, const char *path) {
    int fd;
#ifdef _WIN32
    wchar_t wide[32768];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 32768)) {
        z_fail(ctx, "OpenFailed");
        return;
    }
    fd = _wopen(wide, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
#else
    do { fd = open(path, O_RDONLY | O_CLOEXEC); } while (fd < 0 && errno == EINTR);
#endif
    if (fd < 0) {
        z_fail(ctx, errno == ENOENT ? "FileNotFound" : "OpenFailed");
        return;
    }
    *r = (Resource){ .kind = FILE_HANDLE, .fd = fd };
    ctx->live++;
}

uint64_t z_read(Context *ctx, Resource *r, void *dst, uint64_t n) {
#ifdef _WIN32
    int count = _read(r->fd, dst, (unsigned int)(n > INT_MAX ? INT_MAX : n));
#else
    ssize_t count;
    do { count = read(r->fd, dst, n); } while (count < 0 && errno == EINTR);
#endif
    if (count < 0) {
        z_fail(ctx, "ReadFailed");
        return 0;
    }
    return (uint64_t)count;
}

static uint64_t round_up(uint64_t n, uint64_t alignment) {
    if (n > UINT64_MAX - (alignment - 1)) return 0;
    return (n + alignment - 1) / alignment * alignment;
}

void z_alloc(Context *ctx, Resource *r, uint64_t size, int prefer_temp) {
    if (!size) {
        z_fail(ctx, "InvalidSize");
        return;
    }
    // Temporary blocks contain bytes only. LIFO cleanup needs no free list.
    if (prefer_temp && size <= ctx->temp_capacity - ctx->temp_used) {
        unsigned char *p = frames(ctx) + z_frame_bytes + ctx->temp_used;
        *r = (Resource){ .kind = TEMP, .data = p, .size = size, .capacity = size };
        memset(p, 0, size);
        ctx->temp_used += size;
        if (ctx->temp_used > ctx->temp_peak) ctx->temp_peak = ctx->temp_used;
    } else {
        uint64_t capacity = round_up(size, ctx->page_size);
        if (!capacity || capacity > ctx->dynamic_limit - ctx->dynamic_used) {
            z_fail(ctx, "OutOfMemory");
            return;
        }
        void *p = map_pages(capacity);
        if (!p) {
            z_fail(ctx, "OutOfMemory");
            return;
        }
        *r = (Resource){ .kind = DYNAMIC, .data = p, .size = size, .capacity = capacity };
        ctx->dynamic_used += capacity;
        if (ctx->dynamic_used > ctx->dynamic_peak) ctx->dynamic_peak = ctx->dynamic_used;
    }
    ctx->live++;
}

void *z_data(Resource *r) { return r->data; }
uint64_t z_size(Resource *r) { return r->size; }

void z_release(Context *ctx, Resource *r) {
    switch (r->kind) {
    case FILE_HANDLE:
#ifdef _WIN32
        if (_close(r->fd) < 0) z_fail(ctx, "CloseFailed");
#else
        if (close(r->fd) < 0) z_fail(ctx, "CloseFailed");
#endif
        break;
    case TEMP:
        if (r->size > ctx->temp_used ||
            r->data != frames(ctx) + z_frame_bytes + ctx->temp_used - r->size)
            z_panic("temporary blocks released out of order", 0);
        ctx->temp_used -= r->size;
        break;
    case DYNAMIC:
        if (free_pages(r->data, r->capacity) != 0) z_panic("buffer release failed", 0);
        ctx->dynamic_used -= r->capacity;
        break;
    default:
        z_panic("invalid resource release", 0);
    }
    r->kind = FREE;
    ctx->live--;
}

const char *z_arg(Context *ctx, uint64_t index) {
    if (index >= ctx->argc) {
        z_fail(ctx, "MissingArgument");
        return NULL;
    }
    return ctx->argv[index];
}

void z_print_int(uint64_t n, int is_signed) {
    if (is_signed) printf("%" PRId64 "\n", (int64_t)n);
    else printf("%" PRIu64 "\n", n);
}
void z_print_bool(int value) { puts(value ? "true" : "false"); }
void z_print_bytes(const void *p, uint64_t len) {
    fwrite(p, 1, len, stdout);
    putchar('\n');
}

static uint64_t setting(const char *key, uint64_t fallback) {
    const char *s = getenv(key);
    if (!s) return fallback;
    char *end;
    errno = 0;
    uint64_t n = strtoull(s, &end, 10);
    uint64_t scale = 1;
    if (!strcmp(end, "KiB")) scale = 1024;
    else if (!strcmp(end, "MiB")) scale = 1024 * 1024;
    else if (*end) scale = 0;
    if (*s < '0' || *s > '9' || errno || !scale || n > INT64_MAX / scale) {
        fprintf(stderr, "Z: invalid %s (expected bytes, KiB or MiB)\n", key);
        exit(1);
    }
    return n * scale;
}

#ifdef _WIN32
// Windows passes UTF-16. Reserve the UTF-8 argument table after the temporary
// pool in the same startup mapping, outside the program's fixed frames.
int wmain(int argc, wchar_t **argv) {
    _setmode(_fileno(stdout), _O_BINARY);
    uint64_t arg_bytes = 0;
    for (int i = 1; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, NULL, 0, NULL, NULL);
        if (!n) { fprintf(stderr, "Z: invalid command argument\n"); return 1; }
        arg_bytes += sizeof(char *) + (uint64_t)n;
    }
#else
int main(int argc, char **argv) {
    uint64_t arg_bytes = 0;
#endif
    uint64_t temp = setting("Z_TEMP_INITIAL", 64 * 1024);
    uint64_t limit = setting("Z_DYNAMIC_LIMIT", 16 * 1024 * 1024);
    uint64_t fixed = sizeof(Context) + z_frame_bytes;
    uint64_t pages = page_size();
    if (!pages) { fprintf(stderr, "Z: cannot determine page size\n"); return 1; }
    if (arg_bytes) arg_bytes += round_up(temp, sizeof(char *)) - temp;
    if (temp > INT64_MAX - fixed || arg_bytes > INT64_MAX - fixed - temp) {
        fprintf(stderr, "Z: startup memory exceeds address space\n");
        return 1;
    }
    uint64_t startup = fixed + temp + arg_bytes;
    Context *ctx = map_pages(startup);
    if (!ctx) {
        fprintf(stderr, "Z: startup allocation failed\n");
        return 1;
    }
    ctx->temp_capacity = temp;
    ctx->dynamic_limit = limit;
    ctx->page_size = pages;
    ctx->argc = argc > 0 ? (uint64_t)(argc - 1) : 0;
#ifdef _WIN32
    if (arg_bytes) {
        ctx->argv = (char **)((unsigned char *)ctx + fixed + round_up(temp, sizeof(char *)));
        char *cursor = (char *)(ctx->argv + ctx->argc);
        for (int i = 1; i < argc; i++) {
            ctx->argv[i - 1] = cursor;
            int left = (int)((char *)ctx + startup - cursor);
            int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, cursor, left, NULL, NULL);
            if (!n) z_panic("argument conversion failed", 0);
            cursor += n;
        }
    }
#else
    ctx->argv = argv + 1;
#endif
    z_entry(ctx);
    if (ctx->error) fprintf(stderr, "Z error: %s\n", ctx->error);
    const char *stats = getenv("Z_STATS");
    if (stats && !strcmp(stats, "1")) {
        fprintf(stderr,
            "Z stats: fixed=%" PRIu64 " startup=%" PRIu64 " frames_peak=%" PRIu64
            " temp_peak=%" PRIu64 " dynamic_peak=%" PRIu64 " frames_live=%" PRIu64
            " temp_live=%" PRIu64 " dynamic_live=%" PRIu64 " resources_live=%" PRIu64 "\n",
            fixed, startup, ctx->peak, ctx->temp_peak, ctx->dynamic_peak,
            ctx->used, ctx->temp_used, ctx->dynamic_used, ctx->live);
    }
    if (ctx->used || ctx->live || ctx->temp_used || ctx->dynamic_used)
        z_panic("unbalanced frames or resources", 0);
    int status = z_failed(ctx);
    free_pages(ctx, startup);
    return status;
}
