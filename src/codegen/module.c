#include "gen.h"
#include "../target.h"

Function *lookup_function(Program *program, Str name) {
    for (size_t i = 0; i < program->funcs.len; i++) {
        Function *f = program->funcs.items[i];
        if (eq(name, f->name)) return f;
    }
    return NULL;
}

static Function *signatures(Program *p) {
    for (size_t i = 0; i < p->funcs.len; i++) {
        Function *f = p->funcs.items[i];
        if (builtin(f->name) || find_record(p->records, f->name) ||
            eq(f->name, "print") || lookup_function(p, f->name) != f)
            error(f->pos, "reserved or duplicate function '%s'", f->name);
        if (scoped(f->result))
            error(f->pos, "cannot return a scoped value (%s) from '%s'", f->result->name, f->name);
        if (f->result->kind == T_ARRAY) error(f->pos, "arrays are local only, pass a slice instead");
        for (size_t j = 0; j < f->params.len; j++) {
            Field *arg = f->params.items[j];
            if (arg->type->kind == T_ARRAY || arg->type == &t_void)
                error(f->pos, "arrays are local only, pass a slice instead. Parameters cannot be void");
        }
    }
    Function *entry = lookup_function(p, "main");
    if (!entry) error((Pos){1, 1}, "missing fn main()");
    if (entry->params.len || entry->result != &t_void)
        error(entry->pos, "expected fn main() or fn main() -> !void");
    return entry;
}

static void prelude(Buf *ir, Vec records) {
    append(ir, "%s", z_prelude);
    for (size_t i = 0; i < records.len; i++) {
        Type *r = records.items[i];
        append(ir, "%s = type { ", r->ir);
        for (size_t j = 0; j < r->fields.len; j++) {
            Field *field = r->fields.items[j];
            append(ir, "%s%s", j ? ", " : "", field->type->ir);
        }
        append(ir, " }\n");
    }
    static Str ops[] = {"add", "sub", "mul"};
    for (Str sign = "us"; *sign; sign++)
        for (size_t i = 0; i < COUNT(ops); i++)
            for (int n = 8; n <= 64; n *= 2)
                append(ir, "declare { i%d, i1 } @llvm.%c%s.with.overflow.i%d(i%d, i%d)\n",
                       n, *sign, ops[i], n, n, n);
}

static void lower(Program *p, Function *f, Module *m) {
    Scope params = {0};
    Gen g = {.program = p, .fn = f, .ir = &m->ir, .current = "entry", .scope = &params};
    Buf args = {0};
    append(&args, "ptr %%ctx");
    for (size_t i = 0; i < f->params.len; i++) {
        Field *arg = f->params.items[i];
        Value v = {arg->type, fmt("%%arg%zu", i)};
        append(&args, ", %s", operand(v));
        bind(&g, arg->name, v, false, f->pos);
    }
    if (gen_block(&g, f->body)) {
        if (f->result != &t_void)
            error(f->pos, "'%s' can end without returning %s", f->name, f->result->name);
        gen_return(&g, NULL);
    }
    f->frame = align_up(g.offset, FRAME_ALIGN);
    append(&m->layout, "%s (%zu bytes)\n%s", f->name, f->frame, g.layout.len ? g.layout.data : "\n");
    append(&m->ir, "\ndefine internal %s @z.fn.%s(%s) {\nentry:\n"
           "  %%base = call ptr @z_enter(ptr %%ctx, i64 %zu)\n%s}\n",
           f->result->ir, f->name, args.data, f->frame, g.body.data);
}

// An explicit DFS stack keeps the compiler's native stack independent of
// the number of functions. Each frame contributes only its largest child.
typedef struct { Function *fn; size_t next; Pos pos; } Visit;
static void plan(Function *root, Visit *stack) {
    if (root->visit == DONE) return;
    size_t depth = 1;
    stack[0] = (Visit){root, 0, root->pos};
    while (depth) {
        Visit *v = &stack[depth - 1];
        Function *f = v->fn;
        f->visit = ACTIVE;
        if (v->next < f->calls.len) {
            Call *call = f->calls.items[v->next];
            Function *next = call->callee;
            if (next->visit == ACTIVE) {
                Buf path = {0};
                for (size_t i = 0; i < depth; i++) append(&path, "%s -> ", stack[i].fn->name);
                error(call->pos, "recursion has no fixed bound: %s%s", path.data, next->name);
            }
            if (next->visit == UNSEEN) {
                stack[depth++] = (Visit){next, 0, call->pos};
                continue;
            }
            if (!f->peak_child || next->peak > f->peak_child->peak) f->peak_child = next;
            v->next++;
        } else {
            size_t child = f->peak_child ? f->peak_child->peak : 0;
            if (f->frame > INT64_MAX - METADATA - child)
                error(v->pos, "fixed memory exceeds address space");
            f->peak = f->frame + child;
            f->visit = DONE;
            depth--;
        }
    }
}

static int by_name(const void *a, const void *b) {
    const Function *fa = *(void *const *)a, *fb = *(void *const *)b;
    return strcmp(fa->name, fb->name);
}

Module compile(Program *p, const Target *target) {
    Function *entry = signatures(p);
    Module m = {0};
    append(&m.ir, "target datalayout = \"%s\"\ntarget triple = \"%s\"\n\n", target->layout, target->triple);
    prelude(&m.ir, p->records);
    append(&m.layout, "Frame offsets and sizes in bytes\n");
    for (size_t i = 0; i < p->funcs.len; i++) lower(p, p->funcs.items[i], &m);

    Visit *stack = alloc_zero(p->funcs.len * sizeof(*stack));
    plan(entry, stack);
    qsort(p->funcs.items, p->funcs.len, sizeof(void *), by_name);
    append(&m.report, "Target: %s (%s)\nZ memory plan (bytes)\n", target->name, target->triple);
    for (size_t i = 0; i < p->funcs.len; i++) {
        Function *f = p->funcs.items[i];
        plan(f, stack); // Also reject cycles in unreachable functions.
        append(&m.report, "  %-24s %10zu\n", f->name, f->frame);
    }
    append(&m.report, "Peak path: %s", entry->name);
    for (Function *f = entry->peak_child; f; f = f->peak_child)
        append(&m.report, " -> %s", f->name);
    append(&m.report, "\nFrames: %zu   Metadata: %d   Fixed: %zu\n"
           "Excludes temporary and dynamic buffers, native stack, code and OS overhead.\n",
           entry->peak, METADATA, entry->peak + METADATA);
    append(&m.ir, "@z_frame_bytes = constant i64 %zu\ndefine void @z_entry(ptr %%ctx) {\n"
           "  call void @z.fn.main(ptr %%ctx)\n  ret void\n}\n", entry->peak);
    return m;
}
