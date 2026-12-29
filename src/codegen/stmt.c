#include "gen.h"

// Emit the scopes crossed by an edge, innermost first. The destination
// scope stays live. Emitting an edge never changes the compiler's scope stack.
static bool release(Gen *g, Scope *from, Scope *until) {
    bool can_fail = false;
    for (Scope *s = from; s != until; s = s->parent) {
        for (size_t i = s->resources.len; i; i--) {
            Place *r = s->resources.items[i - 1];
            if (r->type == &t_file) can_fail = true;
            emit(g, "call void @z_release(ptr %%ctx, ptr %s)", r->addr);
        }
    }
    return can_fail;
}

void gen_return(Gen *g, Str result) {
    emit(g, "call void @z_leave(ptr %%ctx, ptr %%base)");
    Type *ty = g->fn->result;
    if (ty == &t_void) emit(g, "ret void");
    else emit(g, "ret %s %s", ty->ir, result ? result : "zeroinitializer");
}

void check_error(Gen *g, Scope *live) {
    Str status = temp(g, "call i32 @z_failed(ptr %%ctx)");
    Str failed = temp(g, "icmp ne i32 %s, 0", status);
    Str err = fresh(g), ok = fresh(g);
    branch(g, failed, err, ok);
    label(g, err);
    release(g, live, NULL);
    gen_return(g, NULL);
    label(g, ok);
}

static void exit_to(Gen *g, Scope *target) {
    if (release(g, g->scope, target)) check_error(g, target);
}

static void binding(Gen *g, Stmt *s) {
    Type *ty = s->annotation;
    bool mutable = eq(s->op, "var");
    bool using = eq(s->op, "using");
    if (ty && ty->kind == T_ARRAY) {
        if (using || s->expr->kind != E_ZERO)
            error(s->pos, "initialize a local byte array with '= zero'");
        Str addr = slot(g, ty->size, 1, s->pos, fmt("%s: %s", s->name, ty->name));
        emit(g, "call void @llvm.memset.p0.i64(ptr %s, i8 0, i64 %zu, i1 false)", addr, ty->size);
        declare_local(g, s->name, (Place){ty, addr}, mutable, s->pos);
        s->resolved = ty;
        return;
    }
    Value v;
    if (using) {
        v = acquire(g, s->name, s->expr);
        if (ty && ty != v.type) error(s->pos, "expected %s, found %s", ty->name, v.type->name);
    } else {
        v = ty ? expect_expr(g, s->expr, ty) : gen_expr(g, s->expr, NULL);
    }
    bind(g, s->name, v, mutable, s->pos);
    s->resolved = v.type;
}

static Place target(Gen *g, Expr *e) {
    if (e->kind == E_NAME) {
        Local *l = local(g, e);
        if (!l->mutable || l->place.type->kind == T_ARRAY)
            error(e->pos, "cannot reassign '%s'", e->text);
        return l->place;
    }
    if (e->kind == E_INDEX) return index_place(g, e, true);
    if (e->kind == E_FIELD) {
        Place base = target(g, e->left);
        if (base.type->kind != T_RECORD) error(e->pos, "expected a mutable record");
        Field *field = require_field(base.type, e->text, e->pos);
        Str addr = temp(g, "getelementptr %s, ptr %s, i32 0, i32 %zu",
                        base.type->ir, base.addr, field->index);
        return (Place){field->type, addr};
    }
    error(e->pos, "invalid assignment target");
}

static void assignment(Gen *g, Stmt *s) {
    Place dst = target(g, s->expr);
    Value v;
    if (eq(s->op, "=")) {
        v = expect_expr(g, s->rhs, dst.type);
    } else {
        Value old = load(g, dst);
        Value rhs = expect_expr(g, s->rhs, dst.type);
        v = gen_binary(g, copy_n(s->op, 1), old, rhs, s->pos);
    }
    store(g, v, dst.addr);
}

static bool conditional(Gen *g, Stmt *s) {
    Value c = expect_expr(g, s->expr, &t_bool);
    Str yes = fresh(g), no = fresh(g), join = fresh(g);
    branch(g, c.ir, yes, no);
    label(g, yes);
    bool a = gen_block(g, s->body);
    if (a) jump(g, join);
    label(g, no);
    bool b = gen_block(g, s->otherwise);
    if (b) jump(g, join);
    if (a || b) label(g, join);
    return a || b;
}

static bool while_loop(Gen *g, Stmt *s) {
    Str head = fresh(g), run = fresh(g), end = fresh(g);
    jump(g, head);
    label(g, head);
    if (s->expr) {
        Value cond = expect_expr(g, s->expr, &t_bool);
        branch(g, cond.ir, run, end);
        label(g, run);
    }
    Loop loop = {g->loop, g->scope, head, end, false};
    g->loop = &loop;
    if (gen_block(g, s->body)) jump(g, head);
    g->loop = loop.outer;
    if (!loop.breaks && !s->expr) return false;
    label(g, end);
    return true;
}

static void for_loop(Gen *g, Stmt *s) {
    Value first, last;
    Str ptr = NULL;
    if (s->rhs) {
        first = gen_expr(g, s->expr, hint(g, s->rhs));
        if (!integer(first.type)) error(s->pos, "range requires integer bounds");
        last = expect_expr(g, s->rhs, first.type);
    } else {
        View v = view(g, s->expr);
        first = (Value){&t_usize, "0"};
        last = (Value){&t_usize, v.len};
        ptr = v.ptr;
    }
    Type *ty = first.type;
    s->resolved = ptr ? &t_u8 : ty;
    Str owner = ptr ? fmt("index of %s", s->name) : fmt("%s: %s", s->name, ty->name);
    Place counter = {ty, slot(g, ty->size, ty->align, s->pos, owner)};
    store(g, first, counter.addr);
    Str head = fresh(g), run = fresh(g), step = fresh(g), end = fresh(g);
    jump(g, head);
    label(g, head);
    Value i = load(g, counter);
    Value test = gen_binary(g, "<", i, last, s->pos);
    branch(g, test.ir, run, end);
    label(g, run);
    Scope vars = {.parent = g->scope};
    g->scope = &vars;
    if (ptr) {
        Str addr = temp(g, "getelementptr i8, ptr %s, %s", ptr, operand(i));
        bind(g, s->name, load(g, (Place){&t_u8, addr}), false, s->pos);
    } else {
        declare_local(g, s->name, counter, false, s->pos);
    }
    Loop loop = {g->loop, g->scope, step, end, false};
    g->loop = &loop;
    if (gen_block(g, s->body)) jump(g, step);
    g->loop = loop.outer;
    g->scope = vars.parent;
    label(g, step);
    // The upper bound is exclusive. The increment cannot overflow.
    Str next = temp(g, "add %s, 1", operand(i));
    store(g, (Value){ty, next}, counter.addr);
    jump(g, head);
    label(g, end);
}

static bool gen_stmt(Gen *g, Stmt *s) {
    switch (s->kind) {
    case S_BIND: binding(g, s); break;
    case S_ASSIGN: assignment(g, s); break;
    case S_EVAL:
        if (s->expr->kind != E_CALL && s->expr->kind != E_UNARY)
            error(s->pos, "expected a statement or call");
        gen_expr(g, s->expr, NULL);
        break;
    case S_BLOCK: return gen_block(g, s->body);
    case S_IF: return conditional(g, s);
    case S_WHILE: return while_loop(g, s);
    case S_FOR: for_loop(g, s); break;
    case S_BREAK:
    case S_CONTINUE:
        if (!g->loop) error(s->pos, "expected an enclosing loop");
        if (s->kind == S_BREAK) g->loop->breaks = true;
        exit_to(g, g->loop->outside);
        jump(g, s->kind == S_BREAK ? g->loop->end : g->loop->step);
        return false;
    case S_RETURN: {
        Type *type = g->fn->result;
        if (!s->expr && type != &t_void) error(s->pos, "return requires a %s value", type->name);
        Str result = s->expr ? expect_expr(g, s->expr, type).ir : NULL;
        release(g, g->scope, NULL);
        gen_return(g, result);
        return false;
    }
    case S_FAIL:
        if (!g->fn->throws) error(s->pos, "fail requires a function returning !T");
        emit(g, "call void @z_fail(ptr %%ctx, ptr %s)", constant_string(g, s->name));
        release(g, g->scope, NULL);
        gen_return(g, NULL);
        return false;
    }
    return true;
}

// True means that execution can reach the end of this block.
bool gen_block(Gen *g, Vec body) {
    Scope scope = {.parent = g->scope};
    g->scope = &scope;
    bool falls = true;
    for (size_t i = 0; i < body.len; i++) {
        Stmt *s = body.items[i];
        if (!falls) error(s->pos, "unreachable statement");
        falls = gen_stmt(g, s);
    }
    if (falls) exit_to(g, scope.parent);
    g->scope = scope.parent;
    return falls;
}
