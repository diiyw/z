#include "gen.h"

static void check_try(Gen *g, bool fallible, bool tried, Pos pos) {
    if (tried && !fallible) error(pos, "try requires a fallible call");
    if (!tried && fallible) error(pos, "fallible call requires 'try'");
    if (tried && !g->fn->throws) error(pos, "try requires a function returning !T");
}

static bool resource_call(Str name) {
    return eq(name, "file.open") || eq(name, "mem.temp") || eq(name, "mem.alloc");
}

Value acquire(Gen *g, Str binding, Expr *e) {
    check_try(g, true, true, e->pos);
    if (e->kind != E_UNARY || !eq(e->text, "try")) error(e->pos, "expected 'using name = try ...'");
    Expr *call = e->left;
    if (call->kind != E_CALL || !resource_call(call->text))
        error(e->pos, "using requires file.open, mem.temp or mem.alloc");
    if (call->args.len != 1) error(e->pos, "expected one resource argument");

    Place *resource = NEW(Place);
    Str owner = fmt("%s: %s resource", binding, call->text);
    Str addr = slot(g, RESOURCE_SIZE, 8, e->pos, owner);
    resource->addr = addr;
    Expr *arg = call->args.items[0];
    if (eq(call->text, "file.open")) {
        Value path = expect_expr(g, arg, &t_str);
        View v = parts(g, path);
        emit(g, "call void @z_open(ptr %%ctx, ptr %s, ptr %s)", addr, v.ptr);
        resource->type = &t_file;
    } else {
        Value n = expect_expr(g, arg, &t_usize);
        emit(g, "call void @z_alloc(ptr %%ctx, ptr %s, %s, i32 %d)",
             addr, operand(n), eq(call->text, "mem.temp"));
        resource->type = &t_buffer;
    }
    // Only the success edge owns a cleanup entry. Aliases never register one.
    check_error(g, g->scope);
    push(&g->scope->resources, resource);
    return (Value){resource->type, addr};
}

static void print_value(Gen *g, Value v, Pos pos) {
    Type *t = v.type;
    if (t == &t_bool) {
        Str b = temp(g, "zext %s to i32", operand(v));
        emit(g, "call void @z_print_bool(i32 %s)", b);
    } else if (t == &t_str || t->kind == T_SLICE) {
        View bytes = parts(g, v);
        emit(g, "call void @z_print_bytes(ptr %s, i64 %s)", bytes.ptr, bytes.len);
    } else {
        if (!integer(t)) error(pos, "cannot print %s", t->name);
        Str n = v.ir;
        if (t->size != 8) n = temp(g, "%s %s to i64", t->is_signed ? "sext" : "zext", operand(v));
        emit(g, "call void @z_print_int(i64 %s, i32 %d)", n, t->is_signed);
    }
}

static Value user_call(Gen *g, Function *f, Expr *e, Pos pos) {
    Buf args = {0};
    append(&args, "ptr %%ctx");
    for (size_t i = 0; i < f->params.len; i++) {
        Field *param = f->params.items[i];
        Value arg = expect_expr(g, e->args.items[i], param->type);
        append(&args, ", %s", operand(arg));
    }
    Call *edge = NEW(Call);
    *edge = (Call){f, pos};
    push(&g->fn->calls, edge);
    Str call = fmt("call %s @z.fn.%s(%s)", f->result->ir, f->name, args.data);
    if (f->result != &t_void) return (Value){f->result, temp(g, "%s", call)};
    emit(g, "%s", call);
    return (Value){&t_void, ""};
}

Value gen_call(Gen *g, Expr *e, bool tried, Pos pos) {
    Str name = e->text;
    Function *f = lookup_function(g->program, name);
    Type *cast = builtin(name);
    if (resource_call(name)) error(pos, "resource creation requires 'using'");
    bool fallible = f ? f->throws : eq(name, "file.read") || eq(name, "args.get");
    if (!f && !integer(cast) && !fallible && !eq(name, "print") && !eq(name, "mem.bytes"))
        error(pos, "unknown function '%s'", name);
    check_try(g, fallible, tried, pos);
    size_t count = f ? f->params.len : eq(name, "file.read") ? 2 : 1;
    if (e->args.len != count)
        error(pos, "%s expects %zu argument(s), got %zu", name, count, e->args.len);

    Value result;
    if (f) {
        result = user_call(g, f, e, pos);
    } else if (eq(name, "print")) {
        print_value(g, gen_expr(g, e->args.items[0], NULL), pos);
        return (Value){&t_void, ""};
    } else if (eq(name, "mem.bytes")) {
        Value b = expect_expr(g, e->args.items[0], &t_buffer);
        Str ptr = temp(g, "call ptr @z_data(%s)", operand(b));
        Str len = temp(g, "call i64 @z_size(%s)", operand(b));
        return make_pair(g, &t_mut_bytes, ptr, len);
    } else if (eq(name, "file.read")) {
        Value file = expect_expr(g, e->args.items[0], &t_file);
        Value dst = expect_expr(g, e->args.items[1], &t_mut_bytes);
        View v = parts(g, dst);
        Str n = temp(g, "call i64 @z_read(ptr %%ctx, %s, ptr %s, i64 %s)", operand(file), v.ptr, v.len);
        result = (Value){&t_usize, n};
    } else if (eq(name, "args.get")) {
        Value i = expect_expr(g, e->args.items[0], &t_usize);
        Str ptr = temp(g, "call ptr @z_arg(ptr %%ctx, %s)", operand(i));
        check_error(g, g->scope);
        Str len = temp(g, "call i64 @strlen(ptr %s)", ptr);
        return make_pair(g, &t_str, ptr, len);
    } else {
        Value v = gen_expr(g, e->args.items[0], cast);
        return cast_integer(g, v, cast, pos);
    }
    if (fallible) check_error(g, g->scope);
    return result;
}
