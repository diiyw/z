#ifndef Z_LSP_JSON_H
#define Z_LSP_JSON_H

#include "../z.h"

typedef enum { J_NULL, J_NUMBER, J_STRING, J_BOOL, J_ARRAY, J_OBJECT } JsonKind;
typedef struct {
    JsonKind kind;
    Str key, text;
    Vec children;
} Json;

Json *parse_json(Str input);
Json *get(const Json *obj, Str key);
Str string_of(const Json *obj);
bool int_of(const Json *obj, int *value);
Str quoted(Str text);

#endif
