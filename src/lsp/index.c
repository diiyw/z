#include "index.h"

// Use the compiler's tokens even if there is no complete syntax tree yet.
// Brackets inside strings and comments never enter the delimiter stack.
static void delimiters(Index *idx, Document *doc) {
    size_t parent = 0;
    idx->items = alloc_zero((doc->tokens.len + 1) * sizeof(Entry));
    idx->items[0] = (Entry){.kind = END, .text = ""};
    for (size_t i = 0; i < doc->tokens.len; i++) {
        Token *t = doc->tokens.items[i];
        if (t->kind == END) break;
        size_t start = source_offset(&doc->src, t->pos);
        Entry *e = &idx->items[++idx->count];
        *e = (Entry){.kind = t->kind, .text = t->kind == TEXT ? "" : t->text,
                     .start = start, .end = start + t->length, .line = t->pos.line, .parent = parent};
        if (t->kind != SYMBOL) continue;
        char c = *t->text;
        if (strchr("([{", c)) parent = idx->count;
        else if (strchr(")]}", c)) {
            char open = c == ')' ? '(' : c == ']' ? '[' : '{';
            // Recover an outer block after an unfinished call in its body.
            while (parent && *idx->items[parent].text != open && !token_is(idx, parent, "{"))
                parent = idx->items[parent].parent;
            if (parent && *idx->items[parent].text == open) {
                idx->items[parent].match = idx->count;
                e->match = parent;
                parent = idx->items[parent].parent;
            }
            e->parent = parent;
        }
    }
}

// Last token starting strictly before offset.
size_t token_before(Index *idx, size_t offset) {
    size_t lo = 0, hi = idx->count + 1;
    while (lo + 1 < hi) {
        size_t mid = (lo + hi) / 2;
        if (idx->items[mid].start < offset) lo = mid;
        else hi = mid;
    }
    return lo;
}

static size_t bucket(Index *idx, Str name) {
    size_t hash = 0;
    for (; *name; name++) hash = hash * 31 + (unsigned char)*name;
    return hash % idx->bucket_count;
}

Decl *lookup(Index *idx, Str name, size_t offset, DeclKind kind) {
    for (Decl *d = idx->buckets[bucket(idx, name)]; d; d = d->next)
        if ((kind == ANY || kind == d->kind) && d->from <= offset && offset < d->until &&
            eq(d->name, name)) return d;
    return NULL;
}

static Decl *member(Decl *owner, Str name) {
    if (!owner) return NULL;
    for (size_t i = 0; i < owner->members.len; i++) {
        Decl *d = owner->members.items[i];
        if (eq(d->name, name)) return d;
    }
    return NULL;
}

static Decl *declare(Index *idx, Decl *owner, DeclKind kind, size_t id, Str name) {
    Decl *d = NEW(Decl);
    d->kind = kind;
    d->name = name;
    d->id = id;
    d->until = idx->length + 1;
    if (id) {
        Entry *e = entry(idx, id);
        e->decl = d;
        d->start = e->start;
        d->end = e->end;
    }
    if (owner) push(&owner->members, d);
    if (!owner || (kind == PARAMETER && id)) {
        size_t b = bucket(idx, name);
        d->next = idx->buckets[b];
        idx->buckets[b] = d;
        push(&idx->names, d);
    }
    return d;
}

static void builtin_fn(Index *idx, Decl *owner, Str name, Str result, Str first, Str second) {
    Decl *d = declare(idx, owner, FUNCTION, 0, name);
    d->type = result + (*result == '!');
    d->detail = fmt("%s%s%s(%s%s%s) -> %s", owner ? owner->name : "", owner ? "." : "",
                    name, first, second ? ", " : "", second ? second : "", result);
    declare(idx, d, PARAMETER, 0, first)->detail = first;
    if (second) declare(idx, d, PARAMETER, 0, second)->detail = second;
}

static void builtins(Index *idx) {
    static const Str types[] = {"void", "bool", "str", "File", "Buffer", "i8", "i16", "i32", "i64",
                                "u8", "u16", "u32", "u64", "usize"};
    for (size_t i = 0; i < COUNT(types); i++) {
        Type *t = builtin(types[i]);
        Decl *d = declare(idx, NULL, PRIMITIVE, 0, t->name);
        d->type = t->name;
        d->detail = fmt("%s (%zu bytes)", t->name, t->size);
    }
    Decl *file = declare(idx, NULL, MODULE, 0, "file");
    Decl *mem = declare(idx, NULL, MODULE, 0, "mem");
    Decl *args = declare(idx, NULL, MODULE, 0, "args");
    file->detail = "module file";
    mem->detail = "module mem";
    args->detail = "module args";
    builtin_fn(idx, NULL, "print", "void", "value", NULL);
    builtin_fn(idx, file, "open", "!File", "path: str", NULL);
    builtin_fn(idx, file, "read", "!usize", "file: File", "dst: mut []u8");
    builtin_fn(idx, mem, "temp", "!Buffer", "size: usize", NULL);
    builtin_fn(idx, mem, "alloc", "!Buffer", "size: usize", NULL);
    builtin_fn(idx, mem, "bytes", "mut []u8", "block: Buffer", NULL);
    builtin_fn(idx, args, "get", "!str", "index: usize", NULL);
    idx->sequence = NEW(Decl);
    Decl *len = declare(idx, idx->sequence, FIELD, 0, "len");
    len->detail = "len: usize";
    len->type = "usize";
}

// Return the last token of a type annotation. Incomplete types are skipped.
static size_t annotation(Index *idx, size_t i, Str *type) {
    if (token_is(idx, i, "mut") && token_is(idx, i + 1, "[") &&
        token_is(idx, i + 2, "]") && token_is(idx, i + 3, "u8")) {
        *type = "mut []u8";
        return i + 3;
    }
    if (token_is(idx, i, "[")) {
        size_t close = entry(idx, i)->match;
        if (close && token_is(idx, close + 1, "u8")) {
            *type = close == i + 1 ? "[]u8" : fmt("[%s]u8", entry(idx, i + 1)->text);
            return close + 1;
        }
    } else if (entry(idx, i)->kind == IDENT) {
        *type = entry(idx, i)->text;
        return i;
    }
    return i - 1;
}

static void scope(Index *idx, Decl *d, size_t block) {
    Entry *open = entry(idx, block);
    d->from = block ? open->end : idx->length + 1;
    if (open->match) d->until = entry(idx, open->match)->start + 1;
}

static void top_level(Index *idx, size_t i, bool function) {
    Entry *name = entry(idx, i + 1);
    if (name->kind != IDENT) return;
    Decl *d = declare(idx, NULL, function ? FUNCTION : RECORD, i + 1, name->text);
    d->start = entry(idx, i)->start;
    size_t open = i + 2, after = open;
    if (token_is(idx, open, function ? "(" : "{")) {
        size_t close = entry(idx, open)->match;
        for (size_t j = open + 1; j <= idx->count && j != close; j++) {
            Entry *e = entry(idx, j);
            if (e->parent != open || token_is(idx, j, "{")) break;
            if (e->kind != IDENT || !token_is(idx, j + 1, ":")) continue;
            Decl *item = declare(idx, d, function ? PARAMETER : FIELD, j, e->text);
            j = annotation(idx, j + 2, &item->type);
            item->end = entry(idx, j)->end;
            item->detail = fmt("%s: %s", item->name, item->type ? item->type : "?");
        }
        if (function && close) after = close + 1;
    }
    if (function) {
        bool throws = token_is(idx, after, "->") && token_is(idx, after + 1, "!");
        if (token_is(idx, after, "->"))
            after = annotation(idx, after + 1 + throws, &d->type) + 1;
        Buf label = {0};
        append(&label, "fn %s(", d->name);
        for (size_t j = 0; j < d->members.len; j++) {
            Decl *param = d->members.items[j];
            append(&label, "%s%s", j ? ", " : "", param->detail);
            scope(idx, param, token_is(idx, after, "{") ? after : 0);
        }
        append(&label, ")");
        if (d->type) append(&label, " -> %s%s", throws ? "!" : "", d->type);
        else d->type = "void";
        d->detail = label.data;
    } else {
        d->type = d->name;
        d->detail = fmt("struct %s", d->name);
    }
    if (token_is(idx, after, "{")) {
        size_t close = entry(idx, after)->match;
        d->end = close ? entry(idx, close)->end : idx->length;
    } else d->end = entry(idx, after - 1)->end;
}

static void binding(Index *idx, size_t i) {
    Entry *name = entry(idx, i + 1);
    if (name->kind != IDENT) return;
    Decl *d = declare(idx, NULL, VARIABLE, i + 1, name->text);
    size_t j = i + 2;
    if (token_is(idx, i, "for")) {
        while (j <= idx->count && !token_is(idx, j, "{") && !token_is(idx, j, "}")) j++;
        scope(idx, d, token_is(idx, j, "{") ? j : 0);
        return;
    }
    scope(idx, d, name->parent);
    if (token_is(idx, j, ":")) j = annotation(idx, j + 1, &d->type) + 1;
    // A shadowed name in the initializer still denotes the outer binding.
    if (token_is(idx, j, "=")) j++;
    while (j <= idx->count && !token_is(idx, j, ";") && !token_is(idx, j, "}")) {
        Entry *e = entry(idx, j);
        if (e->match > j) j = e->match;
        if (entry(idx, j + 1)->line != entry(idx, j)->line) break;
        j++;
    }
    d->from = j <= idx->count ? entry(idx, j)->end : idx->length + 1;
}

static void resolved_types(Document *doc, Vec body) {
    for (size_t i = 0; i < body.len; i++) {
        Stmt *s = body.items[i];
        if (s->resolved) {
            size_t offset = source_offset(&doc->src, s->pos);
            Decl *d = entry(doc->index, token_before(doc->index, offset + 1) + 1)->decl;
            if (d && d->name == s->name) {
                Str type = s->resolved->name;
                d->type = copy_n(type, strlen(type));
            }
        }
        resolved_types(doc, s->body);
        resolved_types(doc, s->otherwise);
    }
}

Decl *member_owner(Index *idx, size_t receiver) {
    Entry *e = entry(idx, receiver);
    // A closing parenthesis can finish a call or a grouped expression.
    while (eq(e->text, ")") && e->match) {
        Entry *callee = entry(idx, e->match - 1);
        if (callee->decl && callee->decl->kind == FUNCTION) {
            e = callee;
            break;
        }
        e = entry(idx, --receiver);
    }
    if (e->kind == TEXT) return idx->sequence;
    if (eq(e->text, "]") && e->match) {
        for (size_t i = e->match + 1; i < receiver; i++) {
            if (token_is(idx, i, "..")) return idx->sequence;
            size_t close = entry(idx, i)->match;
            if (close > i) i = close;
        }
    }
    if (eq(e->text, "}") && e->match)
        e = entry(idx, e->match - 1);
    if (!e->decl) return NULL;
    if (e->decl->kind == MODULE) return e->decl;
    Str type = e->decl->type;
    if (!type) return NULL;
    if (*type == '[' || eq(type, "mut []u8") || eq(type, "str")) return idx->sequence;
    return lookup(idx, type, e->start, RECORD);
}

static Decl *resolve(Index *idx, size_t i) {
    Entry *e = entry(idx, i);
    if (token_is(idx, i - 1, ".")) return member(member_owner(idx, i - 2), e->text);
    if (token_is(idx, i + 1, ":") && token_is(idx, e->parent, "{")) {
        Entry *record = entry(idx, e->parent - 1);
        return member(lookup(idx, record->text, e->start, RECORD), e->text);
    }
    if (token_is(idx, i - 1, "fail")) return NULL;
    // Qualified calls use the module namespace even in file.read(file, ...).
    if (token_is(idx, i + 1, ".")) {
        Decl *module = lookup(idx, e->text, e->start, MODULE);
        if (module && token_is(idx, i + 3, "(")) return module;
        Decl *value = lookup(idx, e->text, e->start, ANY);
        if (module && value && value->type &&
            (eq(value->type, "File") || eq(value->type, "Buffer"))) return module;
    }
    if (token_is(idx, i + 1, "(")) {
        Decl *f = lookup(idx, e->text, e->start, FUNCTION);
        if (f) return f;
    }
    if (token_is(idx, i + 1, "{") || token_is(idx, i - 1, ":") ||
        token_is(idx, i - 1, "->") || token_is(idx, i - 1, "!")) {
        Decl *r = lookup(idx, e->text, e->start, RECORD);
        if (r) return r;
    }
    return lookup(idx, e->text, e->start, ANY);
}

// A syntax error elsewhere can prevent lowering. Preserve useful completion
// for simple initializers (including "try file.open" and record literals).
static Str fallback_type(Index *idx, size_t id) {
    if (!token_is(idx, id + 1, "=")) return NULL;
    size_t i = id + 2;
    if (token_is(idx, i, "try")) i++;
    Entry *e = entry(idx, i);
    if (e->kind == TEXT) return "str";
    if (e->kind == NUMBER) return "i32";
    if (token_is(idx, i, "true") || token_is(idx, i, "false")) return "bool";
    Decl *d = lookup(idx, e->text, e->start, ANY);
    if (d && d->kind == MODULE && token_is(idx, i + 1, "."))
        d = member(d, entry(idx, i + 2)->text);
    return d ? d->type : NULL;
}

void index_document(Document *doc, Program *program) {
    Index *idx = doc->index = NEW(Index);
    idx->length = doc->src.length;
    delimiters(idx, doc);
    idx->bucket_count = 64 + idx->count / 4;
    idx->buckets = alloc_zero(idx->bucket_count * sizeof(Decl *));
    builtins(idx);
    for (size_t i = 1; i <= idx->count; i++) {
        Entry *e = entry(idx, i);
        if (e->kind != IDENT) continue;
        if (!e->parent && (eq(e->text, "fn") || eq(e->text, "struct")))
            top_level(idx, i, eq(e->text, "fn"));
        if (e->parent && (eq(e->text, "let") || eq(e->text, "var") ||
                          eq(e->text, "using") || eq(e->text, "for"))) binding(idx, i);
    }

    // Only copy values from the short-lived compiler arena.
    for (size_t i = 0; i < program->funcs.len; i++) {
        Function *f = program->funcs.items[i];
        Decl *d = lookup(idx, f->name, 0, FUNCTION);
        if (d && f->visit == DONE)
            d->note = fmt("Frame: %zu bytes, peak frames: %zu bytes", f->frame, f->peak);
        resolved_types(doc, f->body);
    }
    for (size_t i = 0; i < program->records.len; i++) {
        Type *r = program->records.items[i];
        Decl *d = lookup(idx, r->name, 0, RECORD);
        if (d) d->note = fmt("Size: %zu bytes, alignment: %zu", r->size, r->align);
    }
    for (size_t i = 1; i <= idx->count; i++) {
        Entry *e = entry(idx, i);
        if (e->kind != IDENT) continue;
        if (!e->decl) e->decl = resolve(idx, i);
        else if (e->decl->kind == VARIABLE) {
            Decl *d = e->decl;
            if (!d->type) d->type = fallback_type(idx, i);
            d->detail = fmt("%s %s: %s", entry(idx, i - 1)->text, d->name, d->type ? d->type : "?");
        }
    }
}
