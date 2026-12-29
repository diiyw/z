#ifndef Z_LSP_INDEX_H
#define Z_LSP_INDEX_H

#include "lsp.h"

typedef enum { ANY, FUNCTION, RECORD, FIELD, PARAMETER, VARIABLE, MODULE, PRIMITIVE } DeclKind;
typedef struct Decl Decl;
struct Decl {
    DeclKind kind;
    Str name, detail, type, note;
    size_t id;             // declaration name token, zero for built-ins
    size_t start, end;     // full declaration range in source bytes
    size_t from, until;    // visibility in source bytes
    Vec members;           // parameters, record fields or module functions
    Decl *next;            // declarations in the same lookup bucket
};

typedef struct {
    TokenKind kind;
    Str text;              // empty for strings and sentinels
    size_t start, end, line;
    size_t parent, match;  // enclosing delimiter and paired delimiter
    Decl *decl;            // shared by the declaration and all its references
} Entry;

struct Index {
    Entry *items;          // one-based, zero means absent
    size_t count, length;
    Vec names;             // top-level declarations, locals and built-ins
    Decl **buckets;
    size_t bucket_count;
    Decl *sequence;        // pseudo-record for .len
};

static inline Entry *entry(Index *idx, size_t i) {
    return &idx->items[i <= idx->count ? i : 0];
}
static inline bool token_is(Index *idx, size_t i, Str text) {
    return eq(entry(idx, i)->text, text);
}

size_t token_before(Index *idx, size_t offset);
Decl *lookup(Index *idx, Str name, size_t offset, DeclKind kind);
Decl *member_owner(Index *idx, size_t receiver);

#endif
