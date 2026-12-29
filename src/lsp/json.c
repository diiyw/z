#include "json.h"
#include <errno.h>
#include <limits.h>

// The tree and all decoded strings live in the request arena.
typedef struct { Str p; } Reader;

static void spaces(Reader *r) {
    r->p += strspn(r->p, " \t\r\n");
}

static bool eat(Reader *r, char c) {
    if (*r->p != c) return false;
    r->p++;
    return true;
}

static bool hex4(Reader *r, unsigned *value) {
    unsigned x = 0;
    for (unsigned i = 0; i < 4; i++) {
        char c = *r->p;
        x *= 16;
        if (c >= '0' && c <= '9') x += (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') x += (unsigned)(c - 'a') + 10;
        else if (c >= 'A' && c <= 'F') x += (unsigned)(c - 'A') + 10;
        else return false;
        r->p++;
    }
    *value = x;
    return true;
}

static bool unicode_escape(Reader *r, Buf *s) {
    unsigned cp;
    if (!hex4(r, &cp) || !cp) return false; // Z source and URIs are NUL-free
    if (cp >= 0xd800 && cp <= 0xdbff) {
        unsigned low;
        if (!eat(r, '\\') || !eat(r, 'u') || !hex4(r, &low) || low < 0xdc00 || low > 0xdfff)
            return false;
        cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
    } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
    char bytes[4];
    size_t n = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    for (size_t i = n - 1; i; i--) {
        bytes[i] = (char)(0x80 | (cp & 63));
        cp >>= 6;
    }
    bytes[0] = (char)(cp | (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0));
    write_bytes(s, bytes, n);
    return true;
}

static Str read_string(Reader *r) {
    if (!eat(r, '"')) return NULL;
    Buf result = {0};
    while (!eat(r, '"')) {
        if ((unsigned char)*r->p < 32) return NULL;
        if (eat(r, '\\')) {
            if (eat(r, 'u')) {
                if (!unicode_escape(r, &result)) return NULL;
            } else {
                Str escapes = "\"\\/bfnrt";
                Str match = strchr(escapes, *r->p);
                if (!*r->p || !match) return NULL;
                Str decoded = "\"\\/\b\f\n\r\t";
                write_bytes(&result, &decoded[match - escapes], 1);
                r->p++;
            }
        } else {
            Str start = r->p;
            while ((unsigned char)*r->p >= 32 && *r->p != '"' && *r->p != '\\') r->p++;
            write_bytes(&result, start, (size_t)(r->p - start));
        }
    }
    return result.len ? result.data : "";
}

static bool digits(Reader *r) {
    size_t n = strspn(r->p, "0123456789");
    r->p += n;
    return n != 0;
}

static Json *read_value(Reader *r, unsigned depth) {
    if (depth > 96) return NULL;
    spaces(r);
    Json *j = NEW(Json);
    if (*r->p == '{' || *r->p == '[') {
        bool object = *r->p++ == '{';
        j->kind = object ? J_OBJECT : J_ARRAY;
        char end = object ? '}' : ']';
        spaces(r);
        if (eat(r, end)) return j;
        do {
            spaces(r);
            Str key = NULL;
            if (object) {
                key = read_string(r);
                spaces(r);
                if (!key || !eat(r, ':')) return NULL;
            }
            Json *child = read_value(r, depth + 1);
            if (!child) return NULL;
            child->key = key;
            push(&j->children, child);
            spaces(r);
        } while (eat(r, ','));
        return eat(r, end) ? j : NULL;
    }
    if (*r->p == '"') {
        j->kind = J_STRING;
        j->text = read_string(r);
        return j->text ? j : NULL;
    }
    static Str literals[] = {"null", "true", "false"};
    for (size_t i = 0; i < COUNT(literals); i++) {
        size_t n = strlen(literals[i]);
        if (!strncmp(r->p, literals[i], n)) {
            r->p += n;
            j->kind = i ? J_BOOL : J_NULL;
            j->text = literals[i];
            return j;
        }
    }
    Str start = r->p;
    eat(r, '-');
    if (!eat(r, '0') && !digits(r)) return NULL;
    if (eat(r, '.') && !digits(r)) return NULL;
    if (eat(r, 'e') || eat(r, 'E')) {
        if (!eat(r, '-')) eat(r, '+');
        if (!digits(r)) return NULL;
    }
    j->kind = J_NUMBER;
    j->text = copy_n(start, (size_t)(r->p - start));
    return j;
}

Json *parse_json(Str input) {
    Reader r = {input};
    Json *value = read_value(&r, 0);
    spaces(&r);
    return *r.p ? NULL : value;
}

Json *get(const Json *obj, Str key) {
    if (obj && obj->kind == J_OBJECT) {
        for (size_t i = 0; i < obj->children.len; i++) {
            Json *child = obj->children.items[i];
            if (eq(child->key, key)) return child;
        }
    }
    return NULL;
}

Str string_of(const Json *obj) {
    return obj && obj->kind == J_STRING ? obj->text : NULL;
}

bool int_of(const Json *obj, int *value) {
    if (!obj || obj->kind != J_NUMBER) return false;
    char *end;
    errno = 0;
    long n = strtol(obj->text, &end, 10);
    if (errno || *end || n < INT_MIN || n > INT_MAX) return false;
    *value = (int)n;
    return true;
}

Str quoted(Str text) {
    Buf b = {0};
    append(&b, "\"");
    for (Str s = text; *s; s++) {
        if (*s == '"' || *s == '\\') append(&b, "\\%c", *s);
        else if ((unsigned char)*s < 32) append(&b, "\\u%04x", (unsigned char)*s);
        else write_bytes(&b, s, 1);
    }
    append(&b, "\"");
    return b.data;
}
