#include "index.h"

static Entry *identifier(Index *idx, size_t offset) {
    size_t i = token_before(idx, offset + 1);
    Entry *e = entry(idx, i);
    if (e->start == offset && e->kind != IDENT) e = entry(idx, i - 1);
    return e->kind == IDENT && e->end >= offset && e->decl ? e : NULL;
}

static Str selection(Document *doc, Entry *e) {
    return range_json(&doc->src, e->start, e->end);
}

static Str location(Document *doc, Entry *e) {
    return fmt("{\"uri\":%s,\"range\":%s}", quoted(doc->uri), selection(doc, e));
}

Str definition(Document *doc, size_t offset) {
    Entry *e = identifier(doc->index, offset);
    if (!e || !e->decl->id) return "null";
    return location(doc, entry(doc->index, e->decl->id));
}

Str references(Document *doc, size_t offset, bool include_declaration) {
    Index *idx = doc->index;
    Entry *target = identifier(idx, offset);
    if (!target) return "[]";
    Buf b = {0};
    append(&b, "[");
    for (size_t i = 1; i <= idx->count; i++) {
        Entry *e = entry(idx, i);
        if (e->decl != target->decl || (!include_declaration && i == target->decl->id)) continue;
        append(&b, "%s%s", b.len == 1 ? "" : ",", location(doc, e));
    }
    append(&b, "]");
    return b.data;
}

Str hover(Document *doc, size_t offset) {
    Entry *e = identifier(doc->index, offset);
    if (!e) return "null";
    Decl *d = e->decl;
    Str text = d->note ? fmt("%s\n%s", d->detail, d->note) : d->detail;
    return fmt("{\"contents\":{\"kind\":\"plaintext\",\"value\":%s},\"range\":%s}",
               quoted(text), selection(doc, e));
}

static void outline(Buf *b, Document *doc, Decl *d) {
    int kind = d->kind == FUNCTION ? 12 : d->kind == RECORD ? 23 : 8;
    append(b, "{\"name\":%s,\"detail\":%s,\"kind\":%d,\"range\":%s,\"selectionRange\":%s",
           quoted(d->name), quoted(d->detail), kind, range_json(&doc->src, d->start, d->end),
           selection(doc, entry(doc->index, d->id)));
    if (d->kind == RECORD) {
        append(b, ",\"children\":[");
        for (size_t i = 0; i < d->members.len; i++) {
            if (i) append(b, ",");
            outline(b, doc, d->members.items[i]);
        }
        append(b, "]");
    }
    append(b, "}");
}

Str symbols(Document *doc) {
    Buf b = {0};
    append(&b, "[");
    for (size_t i = 0; i < doc->index->names.len; i++) {
        Decl *d = doc->index->names.items[i];
        if (!d->id || (d->kind != FUNCTION && d->kind != RECORD)) continue;
        if (b.len > 1) append(&b, ",");
        outline(&b, doc, d);
    }
    append(&b, "]");
    return b.data;
}

static bool in_literal_or_comment(Document *doc, size_t offset) {
    Entry *e = entry(doc->index, token_before(doc->index, offset));
    if (e->kind == TEXT && offset < e->end) return true;
    // The lexer omits line comments. Inspect only the gap on the cursor line.
    Str s = doc->src.text;
    for (size_t i = offset; i > e->end && s[i - 1] != '\n'; i--) {
        if (s[i - 1] == '"' || (s[i - 1] == '/' && s[i] == '/')) return true;
    }
    return false;
}

static void candidate(Buf *b, Str label, int kind, Str detail) {
    append(b, "%s{\"label\":%s,\"kind\":%d,\"detail\":%s}",
           b->len == 1 ? "" : ",", quoted(label), kind, quoted(detail));
}

Str completion(Document *doc, size_t offset) {
    Index *idx = doc->index;
    if (in_literal_or_comment(doc, offset)) return "[]";
    size_t i = token_before(idx, offset);
    Entry *prev = entry(idx, i);
    if (prev->kind == IDENT && offset <= prev->end) i--;
    bool dotted = token_is(idx, i, ".");
    Vec choices = idx->names;
    if (dotted) {
        Decl *owner = member_owner(idx, i - 1);
        if (!owner) return "[]";
        choices = owner->members;
    }

    static const int kinds[] = {
        [FUNCTION] = 3, [FIELD] = 5, [PARAMETER] = 6, [VARIABLE] = 6,
        [MODULE] = 9, [RECORD] = 22, [PRIMITIVE] = 25
    };
    Buf b = {0};
    append(&b, "[");
    for (size_t j = 0; j < choices.len; j++) {
        Decl *d = choices.items[j];
        if (!dotted && lookup(idx, d->name, offset, ANY) != d) continue;
        candidate(&b, d->name, kinds[d->kind], d->detail);
    }
    if (!dotted) {
        for (size_t j = 0; z_keywords[j]; j++) candidate(&b, z_keywords[j], 14, "keyword");
    }
    append(&b, "]");
    return b.data;
}

Str signatures(Document *doc, size_t offset) {
    Index *idx = doc->index;
    if (in_literal_or_comment(doc, offset)) return "null";
    size_t active = 0;
    // Skip entire completed subexpressions, so commas in nested calls,
    // slices and record literals never advance the outer parameter.
    for (size_t i = token_before(idx, offset); i; i--) {
        Entry *e = entry(idx, i);
        if (e->match && e->match < i) { i = e->match; continue; }
        if (eq(e->text, ",")) active++;
        if (eq(e->text, ";") || eq(e->text, "{")) break;
        if (!eq(e->text, "(")) continue;
        Decl *d = entry(idx, i - 1)->decl;
        if (!d || d->kind != FUNCTION) continue;
        if (d->id == i - 1) break;
        Buf params = {0};
        append(&params, "[");
        for (size_t j = 0; j < d->members.len; j++) {
            Decl *param = d->members.items[j];
            append(&params, "%s{\"label\":%s}", j ? "," : "", quoted(param->detail));
        }
        append(&params, "]");
        return fmt("{\"signatures\":[{\"label\":%s,\"parameters\":%s}],"
                   "\"activeSignature\":0,\"activeParameter\":%zu}",
                   quoted(d->detail), params.data, active < d->members.len ? active : 0);
    }
    return "null";
}
