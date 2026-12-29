#include "lsp.h"
#include <ctype.h>
#include <errno.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char capabilities[] =
    "{\"capabilities\":{"
    "\"positionEncoding\":\"utf-16\","
    "\"textDocumentSync\":{\"openClose\":true,\"change\":2,\"save\":{\"includeText\":true}},"
    "\"hoverProvider\":true,\"definitionProvider\":true,\"referencesProvider\":true,"
    "\"documentSymbolProvider\":true,"
    "\"completionProvider\":{\"triggerCharacters\":[\".\"]},"
    "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]}"
    "},\"serverInfo\":{\"name\":\"z-lsp\",\"version\":\"0.1.0\"}}";

static Document *documents;
static enum { STARTING, RUNNING, STOPPING } state;
static bool exiting;

static Str read_message(void) {
    char header[4096];
    size_t length = 0;
    bool found = false;
    for (;;) {
        if (!fgets(header, sizeof(header), stdin)) return NULL;
        if (!strchr(header, '\n')) die("LSP header too long");
        if (eq(header, "\r\n") || eq(header, "\n")) break;
        char *colon = strchr(header, ':');
        if (!colon) die("malformed LSP header");
        *colon++ = 0;
        for (char *p = header; *p; p++) *p = (char)tolower((unsigned char)*p);
        if (!eq(header, "content-length")) continue;
        while (*colon == ' ' || *colon == '\t') colon++;
        char *end;
        errno = 0;
        unsigned long n = strtoul(colon, &end, 10);
        if (found || errno || !isdigit((unsigned char)*colon) || end[strspn(end, " \t\r\n")] ||
            n > 32 * 1024 * 1024) die("invalid LSP Content-Length");
        length = (size_t)n;
        found = true;
    }
    if (!found) die("missing LSP Content-Length");
    char *data = alloc_zero(length + 1);
    if (fread(data, 1, length, stdin) != length) return NULL;
    return memchr(data, 0, length) ? "" : data;
}

static void send_message(Str body) {
    printf("Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    if (fflush(stdout) != 0) exiting = true;
}

static void respond(Str id, Str result) {
    send_message(fmt("{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}", id, result));
}

static void failure(Str id, int code, Str message) {
    send_message(fmt("{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,\"message\":%s}}",
                     id, code, quoted(message)));
}

static void publish(Document *doc, bool closed) {
    send_message(fmt("{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                     "\"params\":{\"uri\":%s,\"version\":%d,\"diagnostics\":%s}}",
                     quoted(doc->uri), doc->version, closed ? "[]" : diagnostics(doc)));
}

static Document **find_document(Str uri) {
    Document **link = &documents;
    while (*link && !eq((*link)->uri, uri)) link = &(*link)->next;
    return link;
}

static void notification(Str method, Json *params) {
    Json *info = get(params, "textDocument");
    Str uri = string_of(get(info, "uri"));
    if (!uri) return;
    Document **link = find_document(uri);
    Document *old = *link;
    Str text;
    int version = 0;
    if (eq(method, "textDocument/didOpen")) {
        text = string_of(get(info, "text"));
        int_of(get(info, "version"), &version);
    } else if (!old) return;
    else if (eq(method, "textDocument/didClose")) {
        publish(old, true);
        *link = old->next;
        dispose(old);
        return;
    } else if (eq(method, "textDocument/didSave")) {
        text = string_of(get(params, "text"));
        if (!text) { publish(old, false); return; }
        version = old->version;
    } else if (eq(method, "textDocument/didChange")) {
        if (!int_of(get(info, "version"), &version) || version <= old->version) return;
        text = apply_changes(old, get(params, "contentChanges"));
    } else return;

    if (!text) return;
    Document *next = document(uri, text, version);
    next->next = old ? old->next : NULL;
    *link = next;
    if (old) dispose(old);
    publish(next, false);
}

static void request(Str id, Str method, Json *params) {
    if (eq(method, "shutdown")) {
        state = STOPPING;
        respond(id, "null");
        return;
    }
    bool outline = eq(method, "textDocument/documentSymbol");
    if (!outline && !eq(method, "textDocument/hover") && !eq(method, "textDocument/definition") &&
        !eq(method, "textDocument/completion") && !eq(method, "textDocument/references") &&
        !eq(method, "textDocument/signatureHelp")) {
        failure(id, -32601, "Method not found");
        return;
    }
    Str uri = string_of(get(get(params, "textDocument"), "uri"));
    if (!uri) { failure(id, -32602, "Missing textDocument.uri"); return; }
    Document *doc = *find_document(uri);
    if (!doc) { respond(id, "null"); return; }
    if (outline) { respond(id, symbols(doc)); return; }
    size_t offset;
    if (!offset_at(&doc->src, get(params, "position"), &offset)) {
        failure(id, -32602, "Invalid document position");
        return;
    }
    Str result;
    if (eq(method, "textDocument/hover")) result = hover(doc, offset);
    else if (eq(method, "textDocument/definition")) result = definition(doc, offset);
    else if (eq(method, "textDocument/completion")) result = completion(doc, offset);
    else if (eq(method, "textDocument/signatureHelp")) result = signatures(doc, offset);
    else {
        Json *include = get(get(params, "context"), "includeDeclaration");
        result = references(doc, offset, include && include->kind == J_BOOL && eq(include->text, "true"));
    }
    respond(id, result);
}

static void dispatch(Str message) {
    Json *rpc = parse_json(message);
    if (!rpc) { failure("null", -32700, "Parse error"); return; }
    Json *raw_id = get(rpc, "id");
    Str method = string_of(get(rpc, "method"));
    Str version = string_of(get(rpc, "jsonrpc"));
    Str id = NULL;
    if (raw_id) {
        if (raw_id->kind == J_STRING) id = quoted(raw_id->text);
        else if (raw_id->kind == J_NUMBER || raw_id->kind == J_NULL) id = raw_id->text;
        else { failure("null", -32600, "Invalid request id"); return; }
    }
    if (!method || !version || !eq(version, "2.0")) {
        if (!get(rpc, "result") && !get(rpc, "error")) failure(id ? id : "null", -32600, "Invalid request");
        return;
    }
    if (eq(method, "exit") && !id) { exiting = true; return; }
    if (state == STARTING) {
        if (id && eq(method, "initialize")) {
            state = RUNNING;
            respond(id, capabilities);
        } else if (id) failure(id, -32002, "Server not initialized");
        return;
    }
    if (state == STOPPING || eq(method, "initialize")) {
        if (id) failure(id, -32600, "Invalid server state");
        return;
    }
    if (id) request(id, method, get(rpc, "params"));
    else notification(method, get(rpc, "params"));
}

int main(int argc, char **argv) {
    if (argc == 2 && eq(argv[1], "--version")) { puts("z-lsp 0.1.0"); return 0; }
    if (argc > 1 && (argc != 2 || !eq(argv[1], "--stdio"))) {
        fprintf(stderr, "Usage: z-lsp [--stdio | --version]\n");
        return argc == 2 && eq(argv[1], "--help") ? 0 : 1;
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    while (!exiting) {
        Str message = read_message();
        if (!message) break;
        dispatch(message);
        free_arena();
    }
    free_arena();
    while (documents) {
        Document *old = documents;
        documents = old->next;
        dispose(old);
    }
    return state == STOPPING ? 0 : 1;
}
