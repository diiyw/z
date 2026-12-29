#ifndef Z_LSP_H
#define Z_LSP_H

#include "json.h"
#include "../lexer.h"

typedef struct {
    Str text;
    size_t length, count;
    size_t *lines;
} Source;

typedef struct Document Document;
typedef struct Index Index;
struct Document {
    Document *next;
    Arena arena;
    Str uri;
    int version;
    Source src;
    Vec tokens;
    Index *index;
    Diagnostic diagnostic;
};

Source source_from(Str text);
size_t source_offset(const Source *src, Pos pos);
bool offset_at(const Source *src, Json *position, size_t *offset);
Str range_json(const Source *src, size_t start, size_t end);
Document *document(Str uri, Str text, int version);
void dispose(Document *doc);
Str apply_changes(Document *doc, Json *changes);
Str diagnostics(Document *doc);

void index_document(Document *doc, Program *program);
Str symbols(Document *doc);
Str hover(Document *doc, size_t offset);
Str definition(Document *doc, size_t offset);
Str completion(Document *doc, size_t offset);
Str references(Document *doc, size_t offset, bool include_declaration);
Str signatures(Document *doc, size_t offset);

#endif
