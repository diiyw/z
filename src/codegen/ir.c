#include "gen.h"

Str fresh(Gen *g) { return fmt("v%zu", ++g->seq); }

void emit(Gen *g, Str format, ...) {
    va_list ap;
    va_start(ap, format);
    write_bytes(&g->body, "  ", 2);
    appendv(&g->body, format, ap);
    write_bytes(&g->body, "\n", 1);
    va_end(ap);
}

Str temp(Gen *g, Str format, ...) {
    Str id = fmt("%%%s", fresh(g));
    va_list ap;
    va_start(ap, format);
    append(&g->body, "  %s = ", id);
    appendv(&g->body, format, ap);
    write_bytes(&g->body, "\n", 1);
    va_end(ap);
    return id;
}

void label(Gen *g, Str name) {
    append(&g->body, "%s:\n", name);
    g->current = name;
}
void jump(Gen *g, Str target) { emit(g, "br label %%%s", target); }
void branch(Gen *g, Str cond, Str yes, Str no) {
    emit(g, "br i1 %s, label %%%s, label %%%s", cond, yes, no);
}

Str constant_string(Gen *g, Str s) {
    Str id = fmt("@.%s.%s", g->fn->name, fresh(g));
    append(g->ir, "%s = private unnamed_addr constant [%zu x i8] c\"", id, strlen(s) + 1);
    for (; *s; s++) append(g->ir, "\\%02X", (unsigned char)*s);
    append(g->ir, "\\00\"\n");
    return id;
}

void trap_if(Gen *g, Str condition, Str reason, Pos pos) {
    Str bad = fresh(g), ok = fresh(g);
    branch(g, condition, bad, ok);
    label(g, bad);
    Str msg = constant_string(g, reason);
    emit(g, "call void @z_panic(ptr %s, i64 %zu)", msg, pos.line);
    emit(g, "unreachable");
    label(g, ok);
}

Str slot(Gen *g, size_t size, size_t align, Pos pos, Str owner) {
    size_t off = align_up(g->offset, align);
    if (off > INT64_MAX || size > INT64_MAX - off) error(pos, "frame exceeds address space");
    g->offset = off + size;
    append(&g->layout, "  +%-8zu %8zu  %s (line %zu)\n", off, size, owner, pos.line);
    return temp(g, "getelementptr i8, ptr %%base, i64 %zu", off);
}

void declare_local(Gen *g, Str name, Place place, bool mutable, Pos pos) {
    Vec *locals = &g->scope->locals;
    for (size_t i = 0; i < locals->len; i++) {
        Local *prev = locals->items[i];
        if (eq(name, prev->name)) error(pos, "duplicate binding '%s'", name);
    }
    Local *l = NEW(Local);
    *l = (Local){name, place, mutable};
    push(locals, l);
}

void bind(Gen *g, Str name, Value val, bool mutable, Pos pos) {
    Type *t = val.type;
    if (t == &t_void || t->kind == T_ARRAY) error(pos, "expected a value. Use a slice for array data");
    if (mutable && scoped(t)) error(pos, "scoped handles and views require an immutable 'let' binding");
    Str addr = slot(g, t->size, t->align, pos, fmt("%s: %s", name, t->name));
    store(g, val, addr);
    declare_local(g, name, (Place){t, addr}, mutable, pos);
}

Local *lookup_local(Gen *g, Str name) {
    for (Scope *scope = g->scope; scope; scope = scope->parent) {
        for (size_t i = 0; i < scope->locals.len; i++) {
            Local *l = scope->locals.items[i];
            if (eq(l->name, name)) return l;
        }
    }
    return NULL;
}

Local *local(Gen *g, Expr *e) {
    Local *l = lookup_local(g, e->text);
    if (!l) error(e->pos, "unknown variable '%s'", e->text);
    return l;
}

Str operand(Value v) { return fmt("%s %s", v.type->ir, v.ir); }

Value load(Gen *g, Place p) {
    return (Value){p.type, temp(g, "load %s, ptr %s", p.type->ir, p.addr)};
}

void store(Gen *g, Value v, Str addr) { emit(g, "store %s, ptr %s", operand(v), addr); }
