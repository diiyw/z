#ifndef Z_LEXER_H
#define Z_LEXER_H
#include "z.h"

typedef enum { IDENT, NUMBER, TEXT, SYMBOL, END } TokenKind;
typedef struct { TokenKind kind; Pos pos; Str text; size_t length; } Token;

extern const Str z_keywords[];
Vec lex(Str source);
void lex_into(Str source, Vec *tokens);
uint64_t parse_number(Token *token);
#endif
