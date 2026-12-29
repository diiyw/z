#include "lexer.h"

#include <ctype.h>
#include <errno.h>

// Read source as UTF-8 regardless of the host's locale or Windows code page.
static size_t decode_utf8(Str s, Pos pos, uint32_t *value) {
    unsigned char lead = (unsigned char)s[0];
    if (lead < 0xc2 || lead > 0xf4) error(pos, "invalid UTF-8");
    size_t n = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    uint32_t cp = lead & (0x7fu >> n);
    for (size_t i = 1; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c & 0xc0) != 0x80) error(pos, "invalid UTF-8");
        cp = (cp << 6) | (c & 0x3f);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) error(pos, "invalid UTF-8");
    *value = cp;
    return n;
}

static bool unicode_space(uint32_t cp) {
    return cp == 0x85 || cp == 0xa0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200a) ||
           cp == 0x2028 || cp == 0x2029 || cp == 0x202f || cp == 0x205f || cp == 0x3000;
}

static bool word(char ch) {
    unsigned char c = (unsigned char)ch;
    return c == '_' || (c < 128 && isalnum(c));
}

static bool pair(char a, char b) {
    return (a == '-' && b == '>') || (a == '.' && b == '.') ||
           (a == '&' && b == '&') || (a == '|' && b == '|') ||
           (b == '=' && strchr("=!<>+-*/%", a));
}

static Str string_literal(Str *cursor, Pos pos) {
    Buf b = {0};
    Str s = *cursor + 1;
    while (*s != '"') {
        if (!*s || *s == '\n') error(pos, "unterminated string");
        char c = *s++;
        if (c == '\\') {
            switch (*s++) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            default: error(pos, "invalid string escape");
            }
        }
        write_bytes(&b, &c, 1);
    }
    *cursor = s + 1;
    return b.len ? b.data : "";
}

void lex_into(Str source, Vec *tokens) {
    Pos at = {1, 1};
    for (Str p = source; *p;) {
        uint32_t cp;
        size_t n = (unsigned char)*p < 128 ? 1 : decode_utf8(p, at, &cp);
        if (*p == '\n') { at.line++; at.column = 1; }
        else at.column += n;
        p += n;
    }
    Str s = source, line = source;
    size_t lineno = 1;
    while (*s) {
        Pos pos = {lineno, (size_t)(s - line) + 1};
        if (*s == '\n') {
            lineno++;
            line = ++s;
            continue;
        }
        if (isspace((unsigned char)*s)) { s++; continue; }
        if (*s == '/' && s[1] == '/') {
            s += strcspn(s, "\n");
            continue;
        }
        if ((unsigned char)*s >= 128) {
            uint32_t cp;
            size_t n = decode_utf8(s, pos, &cp);
            if (!unicode_space(cp)) error(pos, "unexpected character '%.*s'", (int)n, s);
            s += n;
            continue;
        }
        Token *t = NEW(Token);
        t->pos = pos;
        Str start = s;
        if (*s == '"') {
            t->kind = TEXT;
            t->text = string_literal(&s, pos);
        } else if (word(*s)) {
            t->kind = isdigit((unsigned char)*s) ? NUMBER : IDENT;
            do { s++; } while (word(*s));
        } else if (strchr("()[]{},:;.!+-*/%=<>&|", *s)) {
            t->kind = SYMBOL;
            s += pair(s[0], s[1]) ? 2 : 1;
        } else {
            error(pos, "unexpected character '%c'", *s);
        }
        t->length = (size_t)(s - start);
        if (!t->text) t->text = copy_n(start, t->length);
        push(tokens, t);
    }
    Token *end = NEW(Token);
    *end = (Token){END, {lineno + (s != line), 1}, "<end>", 0};
    push(tokens, end);
}

Vec lex(Str source) {
    Vec tokens = {0};
    lex_into(source, &tokens);
    return tokens;
}

uint64_t parse_number(Token *token) {
    Str s = token->text;
    char *digits = alloc_zero(strlen(s) + 1);
    size_t n = 0;
    for (; *s; s++) if (*s != '_') digits[n++] = *s;
    bool hex = !strncmp(digits, "0x", 2);
    char *end;
    errno = 0;
    unsigned long long value = strtoull(digits, &end, hex ? 16 : 10);
    if (token->kind != NUMBER || n <= (hex ? 2u : 0u) || *end || errno)
        error(token->pos, "expected a valid unsigned integer literal");
    return value;
}
