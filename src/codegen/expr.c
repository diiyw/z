#include "gen.h"
#include <inttypes.h>

Value expect_expr(Gen *g, Expr *e, Type *expected) {
    Value x = gen_expr(g, e, expected);
    if (x.type == &t_mut_bytes && expected == &t_bytes) x.type = expected;
    if (x.type != expected)
        error(e->pos, "expected %s, found %s", expected->name, x.type->name);
    return x;
}

// Type information from a peer gives context to literals without evaluating
// the peer early. This matters for calls with side effects and short circuits.
Type *hint(Gen *g, Expr *e) {
    switch (e->kind) {
    case E_NAME: {
        Local *l = lookup_local(g, e->text);
        return l ? l->place.type : NULL;
    }
    case E_INDEX: return &t_u8;
    case E_INIT: return e->record;
    case E_FIELD: {
        Type *base = hint(g, e->left);
        if (base && base->kind == T_RECORD) {
            Field *field = find_field(base, e->text);
            return field ? field->type : NULL;
        }
        return eq(e->text, "len") ? &t_usize : NULL;
    }
    case E_UNARY: return hint(g, e->left);
    case E_CALL: {
        Type *ty = builtin(e->text);
        if (ty) return ty;
        Function *f = lookup_function(g->program, e->text);
        if (f) return f->result;
        return eq(e->text, "file.read") ? &t_usize : NULL;
    }
    case E_BINARY:
        if (strchr("+-*/%", e->text[0])) {
            Type *t = hint(g, e->left);
            return t ? t : hint(g, e->right);
        }
        return NULL;
    default: return NULL;
    }
}

static uint64_t max_positive(Type *t) {
    return UINT64_MAX >> (64 - t->size * 8 + t->is_signed);
}

static Value literal(Expr *e, bool negative, Type *suggestion, Pos pos) {
    Type *ty = suggestion && suggestion->kind == T_INT ? suggestion : &t_i32;
    uint64_t limit = max_positive(ty);
    if (negative) limit = ty->is_signed ? limit + 1 : 0;
    Str ir = fmt("%s%" PRIu64, negative && e->number ? "-" : "", e->number);
    if (e->number > limit) error(pos, "literal %s is out of range for %s", ir, ty->name);
    return (Value){ty, ir};
}

Value cast_integer(Gen *g, Value x, Type *to, Pos pos) {
    if (!integer(x.type)) error(pos, "expected integer argument");
    uint64_t max = max_positive(to);
    Str min = to->is_signed ? fmt("-%" PRIu64, max + 1) : "0";
    Str wide = temp(g, "%s %s to i128", x.type->is_signed ? "sext" : "zext", operand(x));
    Str small = temp(g, "icmp slt i128 %s, %s", wide, min);
    Str big = temp(g, "icmp sgt i128 %s, %" PRIu64, wide, max);
    trap_if(g, temp(g, "or i1 %s, %s", small, big), "integer conversion out of range", pos);
    return (Value){to, temp(g, "trunc i128 %s to %s", wide, to->ir)};
}

Value gen_binary(Gen *g, Str op, Value l, Value r, Pos pos) {
    Type *t = l.type;
    if ((eq(op, "==") || eq(op, "!=")) && (integer(t) || t == &t_bool)) {
        Str pred = eq(op, "==") ? "eq" : "ne";
        return (Value){&t_bool, temp(g, "icmp %s %s, %s", pred, operand(l), r.ir)};
    }
    if (!integer(t)) error(pos, "operator '%s' is not defined for %s", op, t->name);
    char sign = t->is_signed ? 's' : 'u';
    if (strchr("+-*", *op)) {
        Str inst = *op == '+' ? "add" : (*op == '-' ? "sub" : "mul");
        Str pair = fmt("{ %s, i1 }", t->ir);
        Str result = temp(g, "call %s @llvm.%c%s.with.overflow.%s(%s, %s)",
                          pair, sign, inst, t->ir, operand(l), operand(r));
        trap_if(g, temp(g, "extractvalue %s %s, 1", pair, result), "integer overflow", pos);
        return (Value){t, temp(g, "extractvalue %s %s, 0", pair, result)};
    }
    if (*op == '/' || *op == '%') {
        trap_if(g, temp(g, "icmp eq %s, 0", operand(r)), "division by zero", pos);
        if (t->is_signed) {
            Str min = temp(g, "icmp eq %s, -%" PRIu64, operand(l), max_positive(t) + 1);
            Str neg = temp(g, "icmp eq %s, -1", operand(r));
            trap_if(g, temp(g, "and i1 %s, %s", min, neg), "integer overflow", pos);
        }
        Str inst = *op == '/' ? "div" : "rem";
        return (Value){t, temp(g, "%c%s %s, %s", sign, inst, operand(l), r.ir)};
    }
    Str pred = eq(op, "<") ? "lt" : eq(op, "<=") ? "le" : eq(op, ">") ? "gt" : "ge";
    return (Value){&t_bool, temp(g, "icmp %c%s %s, %s", sign, pred, operand(l), r.ir)};
}

static Value short_circuit(Gen *g, Expr *e) {
    Value l = expect_expr(g, e->left, &t_bool);
    Str from = g->current, right = fresh(g), join = fresh(g);
    bool either = eq(e->text, "||");
    branch(g, l.ir, either ? join : right, either ? right : join);
    label(g, right);
    Value r = expect_expr(g, e->right, &t_bool);
    // Checked operations on the right may have changed the predecessor.
    right = g->current;
    jump(g, join);
    label(g, join);
    return (Value){&t_bool, temp(g, "phi i1 [ %s, %%%s ], [ %s, %%%s ]",
                                 either ? "true" : "false", from, r.ir, right)};
}

Value make_pair(Gen *g, Type *type, Str ptr, Str len) {
    Str first = temp(g, "insertvalue { ptr, i64 } poison, ptr %s, 0", ptr);
    return (Value){type, temp(g, "insertvalue { ptr, i64 } %s, i64 %s, 1", first, len)};
}

View parts(Gen *g, Value v) {
    Str ptr = temp(g, "extractvalue %s, 0", operand(v));
    Str len = temp(g, "extractvalue %s, 1", operand(v));
    return (View){ptr, len, v.type == &t_mut_bytes};
}

View view(Gen *g, Expr *e) {
    if (e->kind == E_NAME) {
        Local *l = local(g, e);
        if (l->place.type->kind == T_ARRAY)
            return (View){l->place.addr, fmt("%zu", l->place.type->size), l->mutable};
    }
    Value v = gen_expr(g, e, NULL);
    if (v.type->kind != T_SLICE)
        error(e->pos, "expected an array or byte slice, found %s", v.type->name);
    return parts(g, v);
}

Place index_place(Gen *g, Expr *e, bool writing) {
    View v = view(g, e->left);
    if (writing && !v.writable) error(e->pos, "cannot write through a read-only slice or array");
    Value index = expect_expr(g, e->right, &t_usize);
    trap_if(g, temp(g, "icmp uge i64 %s, %s", index.ir, v.len), "index out of bounds", e->pos);
    return (Place){&t_u8, temp(g, "getelementptr i8, ptr %s, i64 %s", v.ptr, index.ir)};
}

static Value slice(Gen *g, Expr *e) {
    View v = view(g, e->left);
    Str lo = e->right ? expect_expr(g, e->right, &t_usize).ir : "0";
    Str hi = e->end ? expect_expr(g, e->end, &t_usize).ir : v.len;
    Str first = temp(g, "icmp ugt i64 %s, %s", lo, hi);
    Str last = temp(g, "icmp ugt i64 %s, %s", hi, v.len);
    trap_if(g, temp(g, "or i1 %s, %s", first, last), "slice out of bounds", e->pos);
    Str ptr = temp(g, "getelementptr i8, ptr %s, i64 %s", v.ptr, lo);
    Str len = temp(g, "sub i64 %s, %s", hi, lo);
    return make_pair(g, v.writable ? &t_mut_bytes : &t_bytes, ptr, len);
}

Field *require_field(Type *r, Str name, Pos pos) {
    Field *f = find_field(r, name);
    if (!f) error(pos, "unknown field '%s' on %s", name, r->name);
    return f;
}

static Value init_record(Gen *g, Expr *e) {
    Type *r = e->record;
    bool *seen = alloc_zero(r->fields.len * sizeof(*seen));
    Str ir = "poison";
    for (size_t i = 0; i < e->args.len; i++) {
        Initializer *item = e->args.items[i];
        Field *field = require_field(r, item->name, item->value->pos);
        if (seen[field->index]) error(item->value->pos, "duplicate field '%s'", item->name);
        seen[field->index] = true;
        Value value = expect_expr(g, item->value, field->type);
        ir = temp(g, "insertvalue %s %s, %s, %zu", r->ir, ir, operand(value), field->index);
    }
    for (size_t i = 0; i < r->fields.len; i++) {
        Field *f = r->fields.items[i];
        if (!seen[i]) error(e->pos, "missing field '%s'", f->name);
    }
    return (Value){r, ir};
}

static Value field_expr(Gen *g, Expr *e) {
    bool length = eq(e->text, "len");
    if (length && e->left->kind == E_NAME) {
        Type *t = local(g, e->left)->place.type;
        if (t->kind == T_ARRAY) return (Value){&t_usize, fmt("%zu", t->size)};
    }
    Value v = gen_expr(g, e->left, NULL);
    if (v.type->kind == T_RECORD) {
        Field *f = require_field(v.type, e->text, e->pos);
        return (Value){f->type, temp(g, "extractvalue %s, %zu", operand(v), f->index)};
    }
    if (length && (v.type == &t_str || v.type->kind == T_SLICE))
        return (Value){&t_usize, parts(g, v).len};
    error(e->pos, "unknown field '%s' on %s", e->text, v.type->name);
}

Value gen_expr(Gen *g, Expr *e, Type *suggestion) {
    switch (e->kind) {
    case E_NUM: return literal(e, false, suggestion, e->pos);
    case E_BOOL: return (Value){&t_bool, e->text};
    case E_STR: {
        Str ptr = constant_string(g, e->text);
        return make_pair(g, &t_str, ptr, fmt("%zu", strlen(e->text)));
    }
    case E_ZERO:
        if (!suggestion || !(integer(suggestion) || suggestion == &t_bool || suggestion->kind == T_RECORD))
            error(e->pos, "zero requires an explicit number, bool, record or array type");
        return (Value){suggestion, "zeroinitializer"};
    case E_NAME: {
        Place p = local(g, e)->place;
        if (p.type->kind == T_ARRAY)
            error(e->pos, "use array[..] for a slice or array[index] for a byte");
        return load(g, p);
    }
    case E_CALL: return gen_call(g, e, false, e->pos);
    case E_INIT: return init_record(g, e);
    case E_FIELD: return field_expr(g, e);
    case E_INDEX: return load(g, index_place(g, e, false));
    case E_SLICE: return slice(g, e);
    case E_UNARY: {
        Expr *inner = e->left;
        if (eq(e->text, "try")) {
            if (inner->kind != E_CALL) error(e->pos, "try requires a fallible call");
            return gen_call(g, inner, true, e->pos);
        }
        if (eq(e->text, "!")) {
            Value x = expect_expr(g, inner, &t_bool);
            return (Value){&t_bool, temp(g, "xor i1 %s, true", x.ir)};
        }
        if (inner->kind == E_NUM) return literal(inner, true, suggestion, e->pos);
        Value x = gen_expr(g, inner, suggestion);
        if (!x.type->is_signed) error(e->pos, "negation requires a signed integer");
        return gen_binary(g, "-", (Value){x.type, "0"}, x, e->pos);
    }
    case E_BINARY: {
        if (eq(e->text, "&&") || eq(e->text, "||")) return short_circuit(g, e);
        Type *peer = hint(g, e->right);
        Value l = gen_expr(g, e->left, integer(peer) ? peer : suggestion);
        Value r = expect_expr(g, e->right, l.type);
        return gen_binary(g, e->text, l, r, e->pos);
    }
    }
    die("internal error: invalid expression");
}
