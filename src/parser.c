#include "lexer.h"

typedef struct {
    Vec tokens;
    size_t at, depth;
    Program program;
} Parser;

static Token *peek(Parser *p) { return p->tokens.items[p->at]; }

static Token *take(Parser *p) {
    Token *t = peek(p);
    if (t->kind != END) p->at++;
    return t;
}

static bool same_line(Parser *p) {
    if (!p->at) return false;
    Token *prev = p->tokens.items[p->at - 1];
    return prev->pos.line == peek(p)->pos.line;
}

static bool is(Parser *p, Str text) {
    Token *t = peek(p);
    return (t->kind == SYMBOL || t->kind == IDENT) && eq(t->text, text);
}

static bool eat(Parser *p, Str text) {
    if (!is(p, text)) return false;
    take(p);
    return true;
}

static void expect(Parser *p, Str text) {
    if (!eat(p, text)) error(peek(p)->pos, "expected '%s', found '%s'", text, peek(p)->text);
}

const Str z_keywords[] = {
    "fn", "let", "struct", "var", "using", "if", "else", "return", "true", "false",
    "for", "in", "loop", "while", "fail", "try", "break", "continue", "mut", "zero", NULL
};

static Str name(Parser *p) {
    Token *t = take(p);
    if (t->kind != IDENT) error(t->pos, "expected an identifier");
    for (size_t i = 0; z_keywords[i]; i++)
        if (eq(t->text, z_keywords[i])) error(t->pos, "expected an identifier");
    return t->text;
}

static Type *parse_type(Parser *p) {
    Pos pos = peek(p)->pos;
    bool writable = eat(p, "mut");
    if (eat(p, "[")) {
        Type *ty;
        if (eat(p, "]")) {
            ty = writable ? &t_mut_bytes : &t_bytes;
        } else {
            uint64_t size = parse_number(take(p));
            if (!size || size > INT64_MAX || writable) error(pos, "invalid fixed array type");
            expect(p, "]");
            ty = NEW(Type);
            ty->kind = T_ARRAY;
            ty->size = size;
            ty->align = 1;
            ty->name = fmt("[%zu]u8", ty->size);
            ty->ir = fmt("[%zu x i8]", ty->size);
        }
        expect(p, "u8");
        return ty;
    }
    if (writable) error(pos, "expected a slice after 'mut'");
    Str id = name(p);
    Type *ty = builtin(id);
    if (!ty) ty = find_record(p->program.records, id);
    if (!ty) error(pos, "unknown type '%s'", id);
    return ty;
}

static Field *declaration(Parser *p, size_t index) {
    Field *f = NEW(Field);
    f->index = index;
    f->name = name(p);
    expect(p, ":");
    f->type = parse_type(p);
    return f;
}

static void field_separator(Parser *p) {
    if (!eat(p, ",") && same_line(p) && !is(p, "}"))
        error(peek(p)->pos, "expected a comma or newline after field");
}

static void record(Parser *p) {
    Pos pos = peek(p)->pos;
    Type *r = NEW(Type);
    r->kind = T_RECORD;
    r->name = name(p);
    r->ir = fmt("%%record.%zu", p->program.records.len);
    r->align = 1;
    if (builtin(r->name) || find_record(p->program.records, r->name))
        error(pos, "duplicate type '%s'", r->name);
    expect(p, "{");
    while (!eat(p, "}")) {
        Pos at = peek(p)->pos;
        Field *f = declaration(p, r->fields.len);
        if (find_field(r, f->name)) error(at, "duplicate field '%s'", f->name);
        Type *ty = f->type;
        if (scoped(ty) || ty == &t_void || ty->kind == T_ARRAY)
            error(at, "fields must be scalar values or other records");
        if (r->align < ty->align) r->align = ty->align;
        r->size = align_up(r->size, ty->align);
        if (r->size > INT64_MAX || ty->size > INT64_MAX - r->size)
            error(at, "record exceeds address space");
        r->size += ty->size;
        push(&r->fields, f);
        field_separator(p);
    }
    if (!r->fields.len) error(pos, "expected at least one field");
    r->size = align_up(r->size, r->align);
    if (r->size > INT64_MAX) error(pos, "record exceeds address space");
    push(&p->program.records, r);
}

static Expr *expression(Parser *p);
static Stmt *statement(Parser *p);

static void descend(Parser *p) {
    if (++p->depth > 512) error(peek(p)->pos, "syntax nesting too deep");
}

// Bound both parser recursion and the height of left-associated trees visited later.
static void include_child(Expr *parent, Expr *child) {
    if (child && parent->height <= child->height) parent->height = child->height + 1;
    if (parent->height > 512) error(parent->pos, "expression nesting too deep");
}

static Expr *node(ExprKind kind, Token *t, Expr *left, Expr *right) {
    Expr *e = NEW(Expr);
    e->kind = kind;
    e->pos = t->pos;
    e->text = t->text;
    e->left = left;
    e->right = right;
    e->height = 1;
    include_child(e, left);
    include_child(e, right);
    return e;
}

static Expr *primary(Parser *p) {
    Token *t = take(p);
    if (t->kind == TEXT) return node(E_STR, t, NULL, NULL);
    if (t->kind == NUMBER) {
        Expr *e = node(E_NUM, t, NULL, NULL);
        e->number = parse_number(t);
        return e;
    }
    if (t->kind == SYMBOL && eq(t->text, "(")) {
        Expr *e = expression(p);
        expect(p, ")");
        return e;
    }
    if (t->kind != IDENT) error(t->pos, "expected an expression");
    if (eq(t->text, "true") || eq(t->text, "false")) return node(E_BOOL, t, NULL, NULL);
    if (eq(t->text, "zero")) return node(E_ZERO, t, NULL, NULL);
    Expr *e = node(E_NAME, t, NULL, NULL);
    if (is(p, ".") && p->at + 2 < p->tokens.len) {
        Token *after = p->tokens.items[p->at + 2];
        if (after->kind == SYMBOL && eq(after->text, "(")) {
            take(p);
            e->text = fmt("%s.%s", t->text, name(p));
        }
    }
    Type *ty = find_record(p->program.records, e->text);
    if (ty && eat(p, "{")) {
        e->kind = E_INIT;
        e->record = ty;
        while (!eat(p, "}")) {
            Initializer *item = NEW(Initializer);
            item->name = name(p);
            expect(p, ":");
            item->value = expression(p);
            include_child(e, item->value);
            push(&e->args, item);
            field_separator(p);
        }
    } else if (eat(p, "(")) {
        e->kind = E_CALL;
        while (!eat(p, ")")) {
            Expr *arg = expression(p);
            include_child(e, arg);
            push(&e->args, arg);
            if (!eat(p, ",")) { expect(p, ")"); break; }
        }
    }
    return e;
}

static Expr *unary(Parser *p) {
    descend(p);
    Expr *e;
    if (is(p, "-") || is(p, "!") || is(p, "try")) {
        Token *op = take(p);
        e = node(E_UNARY, op, unary(p), NULL);
    } else {
        e = primary(p);
        while (same_line(p)) {
            Token *t = peek(p);
            if (eat(p, "[")) {
                Expr *lo = is(p, "..") ? NULL : expression(p);
                if (eat(p, "..")) {
                    e = node(E_SLICE, t, e, lo);
                    if (!is(p, "]")) e->end = expression(p);
                    include_child(e, e->end);
                } else {
                    e = node(E_INDEX, t, e, lo);
                }
                expect(p, "]");
            } else if (eat(p, ".")) {
                e = node(E_FIELD, t, e, NULL);
                e->text = name(p);
            } else break;
        }
    }
    p->depth--;
    return e;
}

static unsigned precedence(Token *t) {
    if (t->kind != SYMBOL) return 0;
    Str op = t->text;
    if (eq(op, "||")) return 1;
    if (eq(op, "&&")) return 2;
    if (eq(op, "==") || eq(op, "!=")) return 3;
    if (eq(op, "<") || eq(op, ">") || eq(op, "<=") || eq(op, ">=")) return 4;
    if (eq(op, "+") || eq(op, "-")) return 5;
    if (eq(op, "*") || eq(op, "/") || eq(op, "%")) return 6;
    return 0;
}

static Expr *binary(Parser *p, unsigned min) {
    Expr *e = unary(p);
    while (same_line(p)) {
        unsigned prec = precedence(peek(p));
        if (prec < min) break;
        Token *op = take(p);
        e = node(E_BINARY, op, e, binary(p, prec + 1));
    }
    return e;
}

static Expr *expression(Parser *p) { return binary(p, 1); }

static Vec block(Parser *p) {
    Vec body = {0};
    expect(p, "{");
    while (!eat(p, "}")) {
        if (peek(p)->kind == END) error(peek(p)->pos, "unterminated block");
        push(&body, statement(p));
        if (!eat(p, ";") && !is(p, "}") && same_line(p))
            error(peek(p)->pos, "expected a newline after statement");
    }
    return body;
}

static Stmt *statement(Parser *p) {
    descend(p);
    Stmt *s = NEW(Stmt);
    s->pos = peek(p)->pos;
    if (is(p, "let") || is(p, "var") || is(p, "using")) {
        s->kind = S_BIND;
        s->op = take(p)->text;
        s->name = name(p);
        if (eat(p, ":")) s->annotation = parse_type(p);
        expect(p, "=");
        s->expr = expression(p);
    } else if (is(p, "{")) {
        s->kind = S_BLOCK;
        s->body = block(p);
    } else if (eat(p, "if")) {
        s->kind = S_IF;
        s->expr = expression(p);
        s->body = block(p);
        if (eat(p, "else")) {
            if (is(p, "if")) push(&s->otherwise, statement(p));
            else s->otherwise = block(p);
        }
    } else if (is(p, "while") || is(p, "loop")) {
        s->kind = S_WHILE;
        if (eq(take(p)->text, "while")) s->expr = expression(p);
        s->body = block(p);
    } else if (eat(p, "for")) {
        s->kind = S_FOR;
        s->name = name(p);
        expect(p, "in");
        s->expr = expression(p);
        if (eat(p, "..")) s->rhs = expression(p);
        s->body = block(p);
    } else if (eat(p, "return")) {
        s->kind = S_RETURN;
        if (same_line(p) && !is(p, "}") && !is(p, ";")) s->expr = expression(p);
    } else if (eat(p, "fail")) {
        s->kind = S_FAIL;
        s->name = name(p);
    } else if (eat(p, "break")) {
        s->kind = S_BREAK;
    } else if (eat(p, "continue")) {
        s->kind = S_CONTINUE;
    } else {
        s->kind = S_EVAL;
        s->expr = expression(p);
        if (same_line(p) && (is(p, "=") || is(p, "+=") || is(p, "-=") ||
                             is(p, "*=") || is(p, "/=") || is(p, "%="))) {
            s->kind = S_ASSIGN;
            s->op = take(p)->text;
            s->rhs = expression(p);
        }
    }
    p->depth--;
    return s;
}

static Function *function(Parser *p) {
    Function *f = NEW(Function);
    f->pos = peek(p)->pos;
    expect(p, "fn");
    f->name = name(p);
    expect(p, "(");
    while (!eat(p, ")")) {
        push(&f->params, declaration(p, f->params.len));
        if (!eat(p, ",")) { expect(p, ")"); break; }
    }
    f->result = &t_void;
    if (eat(p, "->")) {
        f->throws = eat(p, "!");
        f->result = parse_type(p);
    }
    f->body = block(p);
    return f;
}

Program parse_tokens(Vec tokens) {
    Parser p = {.tokens = tokens};
    while (peek(&p)->kind != END) {
        if (eat(&p, "struct")) record(&p);
        else push(&p.program.funcs, function(&p));
    }
    return p.program;
}

Program parse(Str source) {
    return parse_tokens(lex(source));
}
