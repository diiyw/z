#include "z.h"

// Primitive and record types are interned. Distinct source types such as
// usize and u64 retain independent identities even with the same LLVM type.
#define PRIMITIVE(k, n, ir_type, s, a) \
    { .kind = k, .name = n, .ir = ir_type, .size = s, .align = a }
#define INT_TYPE(n, ir_type, s, sign) \
    { .kind = T_INT, .name = n, .ir = ir_type, .size = s, .align = s, .is_signed = sign }

Type t_void = PRIMITIVE(T_VOID, "void", "void", 0, 1);
Type t_bool = PRIMITIVE(T_BOOL, "bool", "i1", 1, 1);
Type t_i32 = INT_TYPE("i32", "i32", 4, true);
Type t_u8 = INT_TYPE("u8", "i8", 1, false);
Type t_usize = INT_TYPE("usize", "i64", 8, false);
Type t_str = PRIMITIVE(T_STR, "str", "{ ptr, i64 }", 16, 8);
Type t_bytes = PRIMITIVE(T_SLICE, "[]u8", "{ ptr, i64 }", 16, 8);
Type t_mut_bytes = PRIMITIVE(T_SLICE, "mut []u8", "{ ptr, i64 }", 16, 8);
Type t_file = PRIMITIVE(T_FILE, "File", "ptr", 8, 8);
Type t_buffer = PRIMITIVE(T_BUFFER, "Buffer", "ptr", 8, 8);

Type *builtin(Str name) {
    static Type ints[] = {
        INT_TYPE("i8", "i8", 1, true), INT_TYPE("i16", "i16", 2, true),
        INT_TYPE("i64", "i64", 8, true), INT_TYPE("u16", "i16", 2, false),
        INT_TYPE("u32", "i32", 4, false), INT_TYPE("u64", "i64", 8, false),
    };
    static Type *types[] = {
        &t_void, &t_bool, &t_i32, &t_u8, &t_usize, &t_str, &t_file, &t_buffer
    };
    for (size_t i = 0; i < COUNT(types); i++)
        if (eq(name, types[i]->name)) return types[i];
    for (size_t i = 0; i < COUNT(ints); i++)
        if (eq(name, ints[i].name)) return &ints[i];
    return NULL;
}

Type *find_record(Vec records, Str name) {
    for (size_t i = 0; i < records.len; i++) {
        Type *r = records.items[i];
        if (eq(name, r->name)) return r;
    }
    return NULL;
}

Field *find_field(Type *record, Str name) {
    for (size_t i = 0; i < record->fields.len; i++) {
        Field *f = record->fields.items[i];
        if (eq(name, f->name)) return f;
    }
    return NULL;
}

bool scoped(Type *t) {
    return t->kind == T_STR || t->kind == T_SLICE || t->kind == T_FILE || t->kind == T_BUFFER;
}
