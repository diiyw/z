#ifndef Z_H
#define Z_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__MINGW32__) && !defined(__clang__)
#define PRINTF(a, b) __attribute__((format(gnu_printf, a, b)))
#else
#define PRINTF(a, b) __attribute__((format(printf, a, b)))
#endif
#define NEW(T) ((T *)alloc_zero(sizeof(T)))
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef const char *Str;
typedef struct { size_t line, column; } Pos;
typedef struct { void **items; size_t len, cap; } Vec;
typedef struct { char *data; size_t len, cap; } Buf;

static inline bool eq(Str a, Str b) { return strcmp(a, b) == 0; }
static inline size_t align_up(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }

void *alloc_zero(size_t size);
typedef struct Chunk *Arena;
Arena swap_arena(Arena next);
void free_arena(void);
void push(Vec *v, void *item);
Str copy_n(Str s, size_t n);
Str fmt(Str format, ...) PRINTF(1, 2);
void append(Buf *b, Str format, ...) PRINTF(2, 3);
void appendv(Buf *b, Str format, va_list ap) PRINTF(2, 0);
void write_bytes(Buf *b, Str s, size_t n);
void set_source(Str path, Str source);
typedef struct { Pos pos; Str message; } Diagnostic;
bool capture_error(void (*action)(void *), void *data, Diagnostic *diagnostic);
_Noreturn void die(Str format, ...) PRINTF(1, 2);
_Noreturn void error(Pos pos, Str format, ...) PRINTF(2, 3);

typedef enum {
    T_VOID, T_BOOL, T_INT, T_STR, T_SLICE, T_ARRAY, T_FILE, T_BUFFER, T_RECORD
} TypeKind;

typedef struct {
    TypeKind kind;
    Str name, ir;
    size_t size, align;
    bool is_signed;
    Vec fields;
} Type;

typedef struct { Str name; Type *type; size_t index; } Field;
extern Type t_void, t_bool, t_i32, t_u8, t_usize, t_str, t_bytes, t_mut_bytes, t_file, t_buffer;
Type *builtin(Str name);
Type *find_record(Vec records, Str name);
Field *find_field(Type *record, Str name);
bool scoped(Type *type);
static inline bool integer(Type *t) { return t && t->kind == T_INT; }

typedef enum {
    E_NUM, E_STR, E_BOOL, E_ZERO, E_NAME, E_CALL, E_UNARY, E_BINARY, E_INDEX,
    E_SLICE, E_FIELD, E_INIT
} ExprKind;

typedef struct Expr Expr;
struct Expr {
    Pos pos;
    ExprKind kind;
    Str text;                  // identifier, operator or string contents
    uint64_t number;
    Expr *left, *right, *end;  // slice: base, optional lower and upper bounds
    Vec args;                  // Expr* for calls, Initializer* for records
    Type *record;
    unsigned height;
};
typedef struct { Str name; Expr *value; } Initializer;

typedef enum {
    S_BIND, S_ASSIGN, S_EVAL, S_BLOCK, S_IF, S_WHILE, S_FOR, S_RETURN,
    S_FAIL, S_BREAK, S_CONTINUE
} StmtKind;
typedef struct {
    Pos pos;
    StmtKind kind;
    Str name, op;
    Type *annotation, *resolved;
    Expr *expr, *rhs;
    Vec body, otherwise;
} Stmt;

typedef struct Function Function;
struct Function {
    Pos pos;
    Str name;
    Vec params; // Field*
    Type *result;
    bool throws;
    Vec body;   // Stmt*

    // Computed while lowering the function and planning the call graph.
    Vec calls;
    size_t frame, peak;
    Function *peak_child;
    enum { UNSEEN, ACTIVE, DONE } visit;
};
typedef struct { Vec funcs, records; } Program;
typedef struct { Buf ir, layout, report; } Module;
Program parse(Str source);
Program parse_tokens(Vec tokens);

extern const char z_prelude[], z_runtime[];

#endif
