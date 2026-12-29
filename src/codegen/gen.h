#ifndef Z_GEN_H
#define Z_GEN_H
#include "../z.h"

// Correspond to the ABI assertions in runtime/z.c.
enum { METADATA = 128, RESOURCE_SIZE = 32, FRAME_ALIGN = 16 };

typedef struct { Type *type; Str ir; } Value;
typedef struct { Str ptr, len; bool writable; } View;
typedef struct { Type *type; Str addr; } Place;
typedef struct { Str name; Place place; bool mutable; } Local;
typedef struct { Function *callee; Pos pos; } Call;

typedef struct Scope Scope;
struct Scope {
    Scope *parent;
    Vec locals;    // Local*
    Vec resources; // Place*, in acquisition order
};

typedef struct Loop Loop;
struct Loop {
    Loop *outer;
    Scope *outside;
    Str step, end;
    bool breaks;
};

typedef struct {
    Program *program;
    Function *fn;
    Buf *ir;
    Buf body, layout;
    size_t offset, seq;
    Str current;
    Scope *scope;
    Loop *loop;
} Gen;

Function *lookup_function(Program *program, Str name);
Str fresh(Gen *g);
void emit(Gen *g, Str format, ...) PRINTF(2, 3);
Str temp(Gen *g, Str format, ...) PRINTF(2, 3);
void label(Gen *g, Str name);
void jump(Gen *g, Str target);
void branch(Gen *g, Str cond, Str yes, Str no);
Str constant_string(Gen *g, Str s);
void trap_if(Gen *g, Str condition, Str reason, Pos pos);
Str slot(Gen *g, size_t size, size_t align, Pos pos, Str owner);
void declare_local(Gen *g, Str name, Place place, bool mutable, Pos pos);
void bind(Gen *g, Str name, Value val, bool mutable, Pos pos);
Local *lookup_local(Gen *g, Str name);
Local *local(Gen *g, Expr *e);
Value load(Gen *g, Place p);
void store(Gen *g, Value v, Str addr);
bool gen_block(Gen *g, Vec body);
void gen_return(Gen *g, Str result);
void check_error(Gen *g, Scope *live);
Value acquire(Gen *g, Str binding, Expr *e);
Value gen_call(Gen *g, Expr *e, bool tried, Pos pos);

Str operand(Value v);
Value make_pair(Gen *g, Type *type, Str ptr, Str len);
View parts(Gen *g, Value v);
View view(Gen *g, Expr *e);
Place index_place(Gen *g, Expr *e, bool writing);
Field *require_field(Type *r, Str name, Pos pos);
Type *hint(Gen *g, Expr *e);
Value gen_expr(Gen *g, Expr *e, Type *suggestion);
Value expect_expr(Gen *g, Expr *e, Type *expected);
Value gen_binary(Gen *g, Str op, Value l, Value r, Pos pos);
Value cast_integer(Gen *g, Value x, Type *to, Pos pos);
#endif
