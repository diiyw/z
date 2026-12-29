#include "lsp.h"
#include "../target.h"

Source source_from(Str text) {
    Source src = {.text = text, .length = strlen(text), .count = 1};
    for (Str p = text; *p; p++) if (*p == '\n') src.count++;
    src.lines = alloc_zero(src.count * sizeof(*src.lines));
    size_t n = 1;
    for (size_t i = 0; i < src.length; i++)
        if (text[i] == '\n') src.lines[n++] = i + 1;
    return src;
}

static size_t line_end(const Source *src, size_t line) {
    size_t end = line + 1 < src->count ? src->lines[line + 1] - 1 : src->length;
    if (end > src->lines[line] && src->text[end - 1] == '\r') end--;
    return end;
}

// The compiler counts one-based bytes. LSP positions use zero-based UTF-16
// code units. Keep offsets in bytes everywhere between the two interfaces.
size_t source_offset(const Source *src, Pos pos) {
    if (!pos.line || pos.line > src->count) return src->length;
    size_t end = line_end(src, pos.line - 1);
    size_t offset = src->lines[pos.line - 1] + (pos.column ? pos.column - 1 : 0);
    return offset < end ? offset : end;
}

static unsigned units(char c) {
    unsigned char b = (unsigned char)c;
    if ((b & 0xc0) == 0x80) return 0;
    return b >= 0xf0 ? 2 : 1;
}

bool offset_at(const Source *src, Json *position, size_t *offset) {
    int row, col;
    if (!int_of(get(position, "line"), &row) || !int_of(get(position, "character"), &col) ||
        row < 0 || col < 0 || (size_t)row >= src->count) return false;
    size_t p = src->lines[row], end = line_end(src, (size_t)row);
    while (p < end && col > 0) {
        col -= (int)units(src->text[p++]);
        while (p < end && !units(src->text[p])) p++;
    }
    if (col < 0) return false; // cannot edit halfway through a surrogate pair
    *offset = p;
    return true;
}

static Str position_json(const Source *src, size_t p) {
    size_t lo = 0, hi = src->count;
    while (lo + 1 < hi) {
        size_t mid = (lo + hi) / 2;
        if (src->lines[mid] <= p) lo = mid;
        else hi = mid;
    }
    size_t col = 0, end = line_end(src, lo);
    for (size_t i = src->lines[lo]; i < p && i < end; i++) col += units(src->text[i]);
    return fmt("{\"line\":%zu,\"character\":%zu}", lo, col);
}

Str range_json(const Source *src, size_t start, size_t end) {
    return fmt("{\"start\":%s,\"end\":%s}", position_json(src, start), position_json(src, end));
}

static void discard(Arena arena) {
    Arena previous = swap_arena(arena);
    free_arena();
    swap_arena(previous);
}

static Str edit(const Source *src, Json *change) {
    Str text = string_of(get(change, "text"));
    Json *range = get(change, "range");
    if (!text || !range) return text;
    size_t a, b;
    if (!offset_at(src, get(range, "start"), &a) ||
        !offset_at(src, get(range, "end"), &b) || a > b) return NULL;
    size_t length = strlen(text);
    char *result = alloc_zero(src->length - (b - a) + length + 1);
    memcpy(result, src->text, a);
    memcpy(result + a, text, length);
    memcpy(result + a + length, src->text + b, src->length - b);
    return result;
}

Str apply_changes(Document *doc, Json *changes) {
    if (!changes || changes->kind != J_ARRAY || !changes->children.len) return NULL;
    Source current = doc->src;
    Arena intermediate = NULL;
    // Each range is relative to the previous edit. Keep only one intermediate
    // snapshot alive, then allocate the final text in the request arena.
    size_t last = changes->children.len - 1;
    for (size_t i = 0; i < last; i++) {
        Arena request = swap_arena(NULL);
        Str text = edit(&current, changes->children.items[i]);
        discard(intermediate);
        if (text) current = source_from(text);
        intermediate = swap_arena(request);
        if (!text) { discard(intermediate); return NULL; }
    }
    Str result = edit(&current, changes->children.items[last]);
    discard(intermediate);
    return result;
}

static void tokenize(void *data) {
    Document *d = data;
    lex_into(d->src.text, &d->tokens);
}

typedef struct { Vec tokens; Program program; } Check;
static void analyze(void *data) {
    Check *check = data;
    check->program = parse_tokens(check->tokens);
    compile(&check->program, host_target());
}

Document *document(Str uri, Str text, int version) {
    Arena request = swap_arena(NULL);
    Document *doc = NEW(Document);
    doc->uri = copy_n(uri, strlen(uri));
    doc->version = version;
    doc->src = source_from(copy_n(text, strlen(text)));
    bool lexed = capture_error(tokenize, doc, &doc->diagnostic);

    // AST, lowering temporaries and IR are short-lived. Keep only tokens,
    // declaration metadata and the first diagnostic in the document cache.
    Arena cache = swap_arena(NULL);
    Check check = {.tokens = doc->tokens};
    Diagnostic issue = {0};
    if (lexed) capture_error(analyze, &check, &issue);
    Arena scratch = swap_arena(cache);
    if (issue.message) doc->diagnostic = (Diagnostic){issue.pos, copy_n(issue.message, strlen(issue.message))};
    index_document(doc, &check.program);
    doc->arena = swap_arena(scratch);
    free_arena();
    swap_arena(request);
    return doc;
}

void dispose(Document *doc) {
    discard(doc->arena);
}

Str diagnostics(Document *doc) {
    Diagnostic issue = doc->diagnostic;
    if (!issue.message) return "[]";
    size_t start = source_offset(&doc->src, issue.pos), end = start;
    for (size_t i = 0; i < doc->tokens.len; i++) {
        Token *t = doc->tokens.items[i];
        if (t->pos.line == issue.pos.line && t->pos.column == issue.pos.column) {
            end += t->length;
            break;
        }
    }
    if (end == start && end < doc->src.length && !strchr("\r\n", doc->src.text[end])) {
        do { end++; } while (end < doc->src.length && !units(doc->src.text[end]));
    }
    return fmt("[{\"range\":%s,\"severity\":1,\"source\":\"z\",\"message\":%s}]",
               range_json(&doc->src, start, end), quoted(issue.message));
}
