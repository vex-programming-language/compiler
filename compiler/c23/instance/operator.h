#ifndef VEX_INSTANCE_OPERATOR_H
#define VEX_INSTANCE_OPERATOR_H

#include "grammar.h"

/**
 * Classification bitflags for vexlang operators and punctuation tokens.
 */
typedef enum OperatorFlags {
    OP_FLAG_NONE       = 0u,
    OP_FLAG_PUNCT      = 1u << 0,
    OP_FLAG_UNARY      = 1u << 1,
    OP_FLAG_BINARY     = 1u << 2,
    OP_FLAG_ASSIGN     = 1u << 3,
    OP_FLAG_COMPOUND   = 1u << 4,
    OP_FLAG_COMPARE    = 1u << 5,
    OP_FLAG_LOGICAL    = 1u << 6,
    OP_FLAG_BITWISE    = 1u << 7,
    OP_FLAG_ARITH      = 1u << 8,
    OP_FLAG_EMIT_C     = 1u << 9
} OperatorFlags;

/**
 * Declarative row for a single operator or punctuation token.
 * Ordered longest-first so the lexer can match greedily without branching chains.
 *
 * string    spelling     - exact source token text
 * TokenKind token        - TokenKind emitted by the lexer
 * TokenKind baseBinToken - underlying binary TokenKind for compound assign, else TOK_EOF
 * u8        len          - byte length of spelling (1, 2, or 3)
 * u8        precedence   - binary operator precedence (0 if non-binary)
 * u32       flags        - OperatorFlags bitmask
 */
typedef struct OperatorRule {
    string    spelling;
    TokenKind token;
    TokenKind baseBinToken;
    u8        len;
    u8        precedence;
    u32       flags;
} OperatorRule;

extern readonly OperatorRule OPERATOR_TABLE[];
extern readonly bytes        OPERATOR_TABLE_COUNT;

/**
 * Matches the longest operator or punctuation token starting at cursor p.
 * @param p         current source cursor
 * @param remaining remaining bytes from p to end of source
 * @return pointer to matching OperatorRule, or nullptr if none matches
 */
readonly OperatorRule *Operator_matchLongest(string p, bytes remaining);

/**
 * Looks up an OperatorRule by TokenKind.
 * @param tok token kind
 * @return pointer to OperatorRule, or nullptr if not an operator or punctuator
 */
readonly OperatorRule *Operator_byToken(TokenKind tok);

/**
 * Returns the C/GLSL/MSL operator spelling for a TokenKind, or "" if not emitted as an operator.
 * @param tok token kind
 * @return operator spelling or ""
 */
string Operator_emitSpelling(TokenKind tok);

/**
 * Returns the underlying binary operator spelling for a compound assignment token, or nullptr.
 * @param tok compound assignment token kind
 * @return binary operator spelling or nullptr
 */
string Operator_compoundBaseSpelling(TokenKind tok);

/**
 * Returns true if the token kind is '=' or any compound assignment operator.
 * @param tok token kind
 * @return true when tok is an assignment operator
 */
bool Operator_isAssign(TokenKind tok);

/**
 * Returns the display spelling for any TokenKind (keyword, label, or operator).
 * @param kind token kind
 * @return static string spelling or "?"
 */
string Operator_tokenDisplayName(TokenKind kind);

#endif
