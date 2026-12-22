#ifndef TOKEN_H
#define TOKEN_H

#include "basic.h"

typedef struct {
    const char *path;
    u32         row;
    u32         col;
    SV          line;
} Pos;

#define Pos_Fmt    "%s:%u:%u:"
#define Pos_Arg(p) ((p).path), ((p).row + 1), ((p).col + 1)

typedef enum {
    TOKEN_EOF,
    TOKEN_EOL,
    TOKEN_DOT,
    TOKEN_ARROW,
    TOKEN_COLON,
    TOKEN_COMMA,
    TOKEN_SLICE,
    TOKEN_SPREAD,
    TOKEN_DOLLAR,
    TOKEN_QUESTION,

    TOKEN_INT,
    TOKEN_BOOL,
    TOKEN_CHAR,
    TOKEN_NULL,
    TOKEN_FLOAT,
    TOKEN_IDENT,
    TOKEN_STRING,
    TOKEN_ISTRING,

    TOKEN_LPAREN,
    TOKEN_RPAREN,
    TOKEN_LBRACE,
    TOKEN_RBRACE,
    TOKEN_LBRACKET,
    TOKEN_RBRACKET,

    TOKEN_ADD,
    TOKEN_SUB,
    TOKEN_MUL,
    TOKEN_DIV,
    TOKEN_MOD,

    TOKEN_SHL,
    TOKEN_SHR,
    TOKEN_BOR,
    TOKEN_BAND,
    TOKEN_BXOR,
    TOKEN_BNOT,

    TOKEN_SET,
    TOKEN_ADD_SET,
    TOKEN_SUB_SET,
    TOKEN_MUL_SET,
    TOKEN_DIV_SET,
    TOKEN_MOD_SET,
    TOKEN_SHL_SET,
    TOKEN_SHR_SET,
    TOKEN_BOR_SET,
    TOKEN_BAND_SET,
    TOKEN_BXOR_SET,

    TOKEN_LOR,
    TOKEN_LAND,
    TOKEN_LXOR,
    TOKEN_LNOT,

    TOKEN_GT,
    TOKEN_GE,
    TOKEN_LT,
    TOKEN_LE,
    TOKEN_EQ,
    TOKEN_NE,

    TOKEN_MAP,
    TOKEN_ENUM,
    TOKEN_TRAIT,
    TOKEN_UNION,
    TOKEN_STRUCT,

    TOKEN_RANGE,
    TOKEN_SIZEOF,
    TOKEN_TYPEOF,
    TOKEN_OFFSETOF,

    TOKEN_INLINE,
    TOKEN_DISTINCT,

    // The '[]', '[..]' and '<=>' are only generated after an 'operator' keyword, not anywhere else
    TOKEN_OPERATOR,
    TOKEN_OPERATOR_CMP,   // '<=>'
    TOKEN_OPERATOR_INDEX, // '[]'
    TOKEN_OPERATOR_SLICE, // '[..]'

    TOKEN_DIRECTIVE_IF,
    TOKEN_DIRECTIVE_ASSERT,

    TOKEN_DIRECTIVE_LINK,
    TOKEN_DIRECTIVE_EMBED,
    TOKEN_DIRECTIVE_IMPORT,
    TOKEN_DIRECTIVE_ATOMIC,
    TOKEN_DIRECTIVE_STATIC,
    TOKEN_DIRECTIVE_THREAD,
    TOKEN_DIRECTIVE_PRIVATE,
    TOKEN_DIRECTIVE_LINKOPT,
    TOKEN_DIRECTIVE_LIBRARY,
    TOKEN_DIRECTIVE_REFERENCE,

    TOKEN_DIRECTIVE_LOCATION,
    TOKEN_DIRECTIVE_CALLER_LOCATION,

    // Compiler directives intended for Glos development, not users. (Although they can still use these)
    TOKEN_DIRECTIVE_MAIN,
    TOKEN_DIRECTIVE_PLATFORM,

    TOKEN_IF,
    TOKEN_THEN,
    TOKEN_ELSE,
    TOKEN_FOR,
    TOKEN_CASE,

    TOKEN_DEFER,
    TOKEN_BREAK,
    TOKEN_CONTINUE,
    TOKEN_RETURN,

    TOKEN_EXTERN,
    COUNT_TOKENS
} Token_Kind;

const char *token_kind_to_cstr(Token_Kind kind);

typedef struct {
    Token_Kind kind;
    bool       newline;

    SV  sv;
    Pos pos;

    union {
        u64    integer;
        float  f32;
        double f64;
        SV     string;
    } as;
} Token;

typedef enum {
    POWER_NIL,
    POWER_SET,
    POWER_TUP,
    POWER_LOR,
    POWER_CMP,
    POWER_SHL,
    POWER_ADD,
    POWER_BOR,
    POWER_MUL,
    POWER_PRE,
    POWER_CALL,
    POWER_REF,
    POWER_DOT,
} Power;

Power token_kind_to_power(Token_Kind kind);

#endif // TOKEN_H
