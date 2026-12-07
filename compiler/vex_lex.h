#ifndef VEX_LEX_H
#define VEX_LEX_H

#include "vex_base.h"

/**
 * Token categories produced by the vex lang lexer.
 */
typedef enum VexTokenKind {
    VEX_TOK_EOF = 0,
    VEX_TOK_ERROR,

    VEX_TOK_DIR_PACKAGE,
    VEX_TOK_DIR_IMPORT,
    VEX_TOK_DIR_OVERRIDE,
    VEX_TOK_DIR_NATIVE,
    VEX_TOK_DIR_ANNOTATION,

    VEX_TOK_KW_CLASS,
    VEX_TOK_KW_ENUM,
    VEX_TOK_KW_STRUCT,
    VEX_TOK_KW_INHERITS,
    VEX_TOK_KW_ANNOTATION,
    VEX_TOK_KW_PUBLIC,
    VEX_TOK_KW_PRIVATE,
    VEX_TOK_KW_FINAL,
    VEX_TOK_KW_ATOMIC,
    VEX_TOK_KW_DISCARD,
    VEX_TOK_KW_INTRINSIC,
    VEX_TOK_KW_ASM,
    VEX_TOK_KW_SIZEOF,
    VEX_TOK_KW_ALIGNOF,
    VEX_TOK_KW_CONSTRUCT,
    VEX_TOK_KW_DECONSTRUCT,
    VEX_TOK_KW_PUSH_CONTEXT,
    VEX_TOK_KW_CONTEXT,
    VEX_TOK_KW_EXTERN,
    VEX_TOK_KW_FN,
    VEX_TOK_KW_SELF,
    VEX_TOK_KW_RETURN,
    VEX_TOK_KW_IF,
    VEX_TOK_KW_ELSE,
    VEX_TOK_KW_WHILE,
    VEX_TOK_KW_DO,
    VEX_TOK_KW_FOR,
    VEX_TOK_KW_SWITCH,
    VEX_TOK_KW_CASE,
    VEX_TOK_KW_DEFAULT,
    VEX_TOK_KW_BREAK,
    VEX_TOK_KW_CONTINUE,
    VEX_TOK_KW_TRUE,
    VEX_TOK_KW_FALSE,
    VEX_TOK_KW_NULL,

    VEX_TOK_IDENT,
    VEX_TOK_INT,
    VEX_TOK_FLOAT,
    VEX_TOK_STRING,
    VEX_TOK_CHAR,

    VEX_TOK_LBRACE,
    VEX_TOK_RBRACE,
    VEX_TOK_LPAREN,
    VEX_TOK_RPAREN,
    VEX_TOK_LBRACKET,
    VEX_TOK_RBRACKET,
    VEX_TOK_SEMI,
    VEX_TOK_COMMA,
    VEX_TOK_COLON,
    VEX_TOK_COLON_COLON,
    VEX_TOK_DOT,
    VEX_TOK_DOT_DOT,
    VEX_TOK_ELLIPSIS,
    VEX_TOK_QUESTION,

    VEX_TOK_ASSIGN,
    VEX_TOK_PLUS,
    VEX_TOK_MINUS,
    VEX_TOK_STAR,
    VEX_TOK_STAR_STAR,
    VEX_TOK_SLASH,
    VEX_TOK_PERCENT,
    VEX_TOK_CARET,
    VEX_TOK_TILDE,
    VEX_TOK_BANG,
    VEX_TOK_AMP,
    VEX_TOK_PIPE,
    VEX_TOK_SHL,
    VEX_TOK_SHR,

    VEX_TOK_EQ,
    VEX_TOK_NEQ,
    VEX_TOK_LT,
    VEX_TOK_LTE,
    VEX_TOK_GT,
    VEX_TOK_GTE,
    VEX_TOK_AND,
    VEX_TOK_OR,
    VEX_TOK_PLUS_ASSIGN,
    VEX_TOK_MINUS_ASSIGN,
    VEX_TOK_STAR_ASSIGN,
    VEX_TOK_SLASH_ASSIGN,
    VEX_TOK_PERCENT_ASSIGN,
    VEX_TOK_AMP_ASSIGN,
    VEX_TOK_PIPE_ASSIGN,
    VEX_TOK_CARET_ASSIGN,
    VEX_TOK_SHL_ASSIGN,
    VEX_TOK_SHR_ASSIGN,
    VEX_TOK_PLUS_PLUS,
    VEX_TOK_MINUS_MINUS
} VexTokenKind;

/**
 * Single lexed token with source span.
 * @field kind  token kind
 * @field start pointer into source text
 * @field len   byte length
 * @field line  1-based line number
 * @field col   1-based column number
 */
typedef struct VexToken {
    VexTokenKind kind;
    string       start;
    bytes        len;
    u32          line;
    u32          col;
} VexToken;

/**
 * Arena-backed dynamic array of tokens.
 * @field items token array pointer
 * @field count active token count
 * @field cap   allocated token capacity
 */
typedef struct VexTokenList {
    VexToken *items;
    bytes     count;
    bytes     cap;
} VexTokenList;

bool vex_lex_all(VexCompilerArena *arena, string src, string filename, VexTokenList *out);
string vex_token_kind_name(VexTokenKind kind);

#endif
