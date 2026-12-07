#include "vex_lex.h"

#include <ctype.h>

static bool VexLex_push(VexCompilerArena *arena, VexTokenList *list, VexToken tok)
{
    if ((*list).count == (*list).cap) {
        bytes next = (*list).cap > 0u ? (*list).cap * 2u : 128u;
        VexToken *grown = (VexToken*) VexCompilerArena_grow(
            arena,
            (*list).items,
            (*list).cap * sizeof(VexToken),
            next * sizeof(VexToken));
        if (!grown) {
            return false;
        }
        (*list).items = grown;
        (*list).cap = next;
    }

    (*list).items[(*list).count] = tok;
    (*list).count = (*list).count + 1u;
    return true;
}

static bool VexLex_matchKw(string s, bytes len, string kw)
{
    if (strlen(kw) != len) {
        return false;
    }
    return memcmp(s, kw, len) == 0;
}

static VexTokenKind VexLex_classifyIdent(string s, bytes len)
{
    if (VexLex_matchKw(s, len, "class")) { return VEX_TOK_KW_CLASS; }
    if (VexLex_matchKw(s, len, "enum")) { return VEX_TOK_KW_ENUM; }
    if (VexLex_matchKw(s, len, "struct")) { return VEX_TOK_KW_STRUCT; }
    if (VexLex_matchKw(s, len, "inherits")) { return VEX_TOK_KW_INHERITS; }
    if (VexLex_matchKw(s, len, "annotation")) { return VEX_TOK_KW_ANNOTATION; }
    if (VexLex_matchKw(s, len, "public")) { return VEX_TOK_KW_PUBLIC; }
    if (VexLex_matchKw(s, len, "private")) { return VEX_TOK_KW_PRIVATE; }
    if (VexLex_matchKw(s, len, "final")) { return VEX_TOK_KW_FINAL; }
    if (VexLex_matchKw(s, len, "atomic")) { return VEX_TOK_KW_ATOMIC; }
    if (VexLex_matchKw(s, len, "discard")) { return VEX_TOK_KW_DISCARD; }
    if (VexLex_matchKw(s, len, "intrinsic")) { return VEX_TOK_KW_INTRINSIC; }
    if (VexLex_matchKw(s, len, "asm")) { return VEX_TOK_KW_ASM; }
    if (VexLex_matchKw(s, len, "sizeof")) { return VEX_TOK_KW_SIZEOF; }
    if (VexLex_matchKw(s, len, "alignof")) { return VEX_TOK_KW_ALIGNOF; }
    if (VexLex_matchKw(s, len, "construct")) { return VEX_TOK_KW_CONSTRUCT; }
    if (VexLex_matchKw(s, len, "deconstruct")) { return VEX_TOK_KW_DECONSTRUCT; }
    if (VexLex_matchKw(s, len, "push_context")) { return VEX_TOK_KW_PUSH_CONTEXT; }
    if (VexLex_matchKw(s, len, "context")) { return VEX_TOK_KW_CONTEXT; }
    if (VexLex_matchKw(s, len, "extern")) { return VEX_TOK_KW_EXTERN; }
    if (VexLex_matchKw(s, len, "fn")) { return VEX_TOK_KW_FN; }
    if (VexLex_matchKw(s, len, "self")) { return VEX_TOK_KW_SELF; }
    if (VexLex_matchKw(s, len, "return")) { return VEX_TOK_KW_RETURN; }
    if (VexLex_matchKw(s, len, "if")) { return VEX_TOK_KW_IF; }
    if (VexLex_matchKw(s, len, "else")) { return VEX_TOK_KW_ELSE; }
    if (VexLex_matchKw(s, len, "while")) { return VEX_TOK_KW_WHILE; }
    if (VexLex_matchKw(s, len, "do")) { return VEX_TOK_KW_DO; }
    if (VexLex_matchKw(s, len, "for")) { return VEX_TOK_KW_FOR; }
    if (VexLex_matchKw(s, len, "switch")) { return VEX_TOK_KW_SWITCH; }
    if (VexLex_matchKw(s, len, "case")) { return VEX_TOK_KW_CASE; }
    if (VexLex_matchKw(s, len, "default")) { return VEX_TOK_KW_DEFAULT; }
    if (VexLex_matchKw(s, len, "break")) { return VEX_TOK_KW_BREAK; }
    if (VexLex_matchKw(s, len, "continue")) { return VEX_TOK_KW_CONTINUE; }
    if (VexLex_matchKw(s, len, "true")) { return VEX_TOK_KW_TRUE; }
    if (VexLex_matchKw(s, len, "false")) { return VEX_TOK_KW_FALSE; }
    if (VexLex_matchKw(s, len, "null")) { return VEX_TOK_KW_NULL; }
    return VEX_TOK_IDENT;
}

static VexToken VexLex_makeToken(VexTokenKind kind, string start, bytes len, u32 line, u32 col)
{
    VexToken tok;
    tok.kind = kind;
    tok.start = start;
    tok.len = len;
    tok.line = line;
    tok.col = col;
    return tok;
}

/**
 * Lexes a complete vex lang source buffer into an arena-backed token list.
 * Enforces LEX-002 (no leading __) and LEX-005 (no -> arrow operator).
 * @param arena    compiler arena
 * @param src      NUL-terminated UTF-8 source text
 * @param filename source filename for diagnostics
 * @param out      receives token list
 * @return true when lexing succeeded with no errors
 */
bool vex_lex_all(VexCompilerArena *arena, string src, string filename, VexTokenList *out)
{
    memset(out, 0, sizeof(VexTokenList));
    string p = src;
    u32 line = 1u;
    u32 col = 1u;
    bool ok = true;

    while (*p != '\0') {
        char c = *p;

        if (c == ' ' || c == '\t' || c == '\r') {
            p = p + 1;
            col = col + 1u;
            continue;
        }

        if (c == '\n') {
            p = p + 1;
            line = line + 1u;
            col = 1u;
            continue;
        }

        if (c == '/' && p[1] == '/') {
            p = p + 2;
            col = col + 2u;
            while (*p != '\0' && *p != '\n') {
                p = p + 1;
                col = col + 1u;
            }
            continue;
        }

        if (c == '/' && p[1] == '*') {
            p = p + 2;
            col = col + 2u;
            while (*p != '\0' && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') {
                    line = line + 1u;
                    col = 1u;
                } else {
                    col = col + 1u;
                }
                p = p + 1;
            }
            if (*p == '*') {
                p = p + 2;
                col = col + 2u;
            }
            continue;
        }

        string start = p;
        u32 startLine = line;
        u32 startCol = col;

        if (c == '#') {
            p = p + 1;
            col = col + 1u;
            string name = p;
            while (isalnum((unsigned char) *p) || *p == '_') {
                p = p + 1;
                col = col + 1u;
            }
            bytes nlen = (bytes) (p - name);
            VexTokenKind kind = VEX_TOK_DIR_ANNOTATION;
            if (VexLex_matchKw(name, nlen, "package")) {
                kind = VEX_TOK_DIR_PACKAGE;
            } else if (VexLex_matchKw(name, nlen, "import")) {
                kind = VEX_TOK_DIR_IMPORT;
            } else if (VexLex_matchKw(name, nlen, "override")) {
                kind = VEX_TOK_DIR_OVERRIDE;
            } else if (VexLex_matchKw(name, nlen, "native")) {
                kind = VEX_TOK_DIR_NATIVE;
            } else if (nlen == 0u) {
                fprintf(stderr, "%s:%u:%u: lexical error: expected directive or annotation name after '#'\n",
                        filename, startLine, startCol);
                kind = VEX_TOK_ERROR;
                ok = false;
            }
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '"') {
            p = p + 1;
            col = col + 1u;
            while (*p != '\0' && *p != '"') {
                if (*p == '\\' && p[1] != '\0') {
                    p = p + 2;
                    col = col + 2u;
                    continue;
                }
                if (*p == '\n') {
                    line = line + 1u;
                    col = 1u;
                } else {
                    col = col + 1u;
                }
                p = p + 1;
            }
            if (*p != '"') {
                fprintf(stderr, "%s:%u:%u: lexical error: unterminated string literal\n",
                        filename, startLine, startCol);
                ok = false;
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, (bytes) (p - start), startLine, startCol))) {
                    return false;
                }
                continue;
            }
            p = p + 1;
            col = col + 1u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_STRING, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '\'') {
            p = p + 1;
            col = col + 1u;
            if (*p == '\\' && p[1] != '\0') {
                if (p[1] == 'x' && isxdigit((unsigned char) p[2]) && isxdigit((unsigned char) p[3])) {
                    p = p + 4;
                    col = col + 4u;
                } else {
                    p = p + 2;
                    col = col + 2u;
                }
            } else if (*p != '\0' && *p != '\'') {
                p = p + 1;
                col = col + 1u;
            }
            if (*p != '\'') {
                fprintf(stderr, "%s:%u:%u: lexical error: unterminated char literal\n",
                        filename, startLine, startCol);
                ok = false;
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, (bytes) (p - start), startLine, startCol))) {
                    return false;
                }
                continue;
            }
            p = p + 1;
            col = col + 1u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_CHAR, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (isdigit((unsigned char) c)) {
            bool isFloat = false;
            if (c == '0' && (p[1] == 'x' || p[1] == 'X')) {
                p = p + 2;
                col = col + 2u;
                while (isxdigit((unsigned char) *p)) {
                    p = p + 1;
                    col = col + 1u;
                }
            } else if (c == '0' && (p[1] == 'b' || p[1] == 'B')) {
                p = p + 2;
                col = col + 2u;
                while (*p == '0' || *p == '1') {
                    p = p + 1;
                    col = col + 1u;
                }
            } else {
                while (isdigit((unsigned char) *p)) {
                    p = p + 1;
                    col = col + 1u;
                }
                if (*p == '.' && isdigit((unsigned char) p[1])) {
                    isFloat = true;
                    p = p + 1;
                    col = col + 1u;
                    while (isdigit((unsigned char) *p)) {
                        p = p + 1;
                        col = col + 1u;
                    }
                }
                if ((*p == 'e' || *p == 'E') &&
                    (isdigit((unsigned char) p[1]) ||
                     ((p[1] == '+' || p[1] == '-') && isdigit((unsigned char) p[2])))) {
                    isFloat = true;
                    p = p + 1;
                    col = col + 1u;
                    if (*p == '+' || *p == '-') {
                        p = p + 1;
                        col = col + 1u;
                    }
                    while (isdigit((unsigned char) *p)) {
                        p = p + 1;
                        col = col + 1u;
                    }
                }
                if (isFloat && (*p == 'f' || *p == 'F' || *p == 'd' || *p == 'D')) {
                    p = p + 1;
                    col = col + 1u;
                }
            }
            VexTokenKind kind = isFloat ? VEX_TOK_FLOAT : VEX_TOK_INT;
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (isalpha((unsigned char) c) || c == '_') {
            while (isalnum((unsigned char) *p) || *p == '_') {
                p = p + 1;
                col = col + 1u;
            }
            bytes len = (bytes) (p - start);
            if (len >= 2u && start[0] == '_' && start[1] == '_') {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-002]: identifier '%.*s' cannot start with '__'\n",
                        filename, startLine, startCol, (i32) len, start);
                ok = false;
            }
            VexTokenKind kind = VexLex_classifyIdent(start, len);
            if (!VexLex_push(arena, out, VexLex_makeToken(kind, start, len, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '-' && p[1] == '>') {
            fprintf(stderr, "%s:%u:%u: lexical error [LEX-005]: arrow operator '->' is forbidden in vex lang\n",
                    filename, startLine, startCol);
            ok = false;
            p = p + 2;
            col = col + 2u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, 2u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '.' && p[1] == '.' && p[2] == '.') {
            p = p + 3;
            col = col + 3u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ELLIPSIS, start, 3u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '.' && p[1] == '.') {
            p = p + 2;
            col = col + 2u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_DOT_DOT, start, 2u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '*' && p[1] == '*') {
            p = p + 2;
            col = col + 2u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_STAR_STAR, start, 2u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '<' && p[1] == '<' && p[2] == '=') {
            p = p + 3;
            col = col + 3u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_SHL_ASSIGN, start, 3u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == '>' && p[1] == '>' && p[2] == '=') {
            p = p + 3;
            col = col + 3u;
            if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_SHR_ASSIGN, start, 3u, startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (c == ':' && p[1] == ':') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_COLON_COLON, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '+' && p[1] == '+') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_PLUS_PLUS, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '-' && p[1] == '-') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_MINUS_MINUS, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '=' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_EQ, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '!' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_NEQ, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '<' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_LTE, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '>' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_GTE, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '<' && p[1] == '<') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_SHL, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '>' && p[1] == '>') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_SHR, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '&' && p[1] == '&') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_AND, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '|' && p[1] == '|') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_OR, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '+' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_PLUS_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '-' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_MINUS_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '*' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_STAR_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '/' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_SLASH_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '%' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_PERCENT_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '&' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_AMP_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '|' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_PIPE_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }
        if (c == '^' && p[1] == '=') { p = p + 2; col = col + 2u; if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_CARET_ASSIGN, start, 2u, startLine, startCol))) { return false; } continue; }

        VexTokenKind single = VEX_TOK_ERROR;
        switch (c) {
            case '{': single = VEX_TOK_LBRACE; break;
            case '}': single = VEX_TOK_RBRACE; break;
            case '(': single = VEX_TOK_LPAREN; break;
            case ')': single = VEX_TOK_RPAREN; break;
            case '[': single = VEX_TOK_LBRACKET; break;
            case ']': single = VEX_TOK_RBRACKET; break;
            case ';': single = VEX_TOK_SEMI; break;
            case ',': single = VEX_TOK_COMMA; break;
            case ':': single = VEX_TOK_COLON; break;
            case '.': single = VEX_TOK_DOT; break;
            case '?': single = VEX_TOK_QUESTION; break;
            case '=': single = VEX_TOK_ASSIGN; break;
            case '+': single = VEX_TOK_PLUS; break;
            case '-': single = VEX_TOK_MINUS; break;
            case '*': single = VEX_TOK_STAR; break;
            case '/': single = VEX_TOK_SLASH; break;
            case '%': single = VEX_TOK_PERCENT; break;
            case '^': single = VEX_TOK_CARET; break;
            case '~': single = VEX_TOK_TILDE; break;
            case '!': single = VEX_TOK_BANG; break;
            case '&': single = VEX_TOK_AMP; break;
            case '|': single = VEX_TOK_PIPE; break;
            case '<': single = VEX_TOK_LT; break;
            case '>': single = VEX_TOK_GT; break;
            default:
                fprintf(stderr, "%s:%u:%u: lexical error: unexpected character '%c'\n",
                        filename, startLine, startCol, c);
                ok = false;
                break;
        }

        p = p + 1;
        col = col + 1u;
        if (!VexLex_push(arena, out, VexLex_makeToken(single, start, 1u, startLine, startCol))) {
            return false;
        }
    }

    if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_EOF, p, 0u, line, col))) {
        return false;
    }

    return ok;
}

/**
 * Returns a human-readable display string for a token kind.
 * @param kind token kind enum
 * @return static string spelling
 */
string vex_token_kind_name(VexTokenKind kind)
{
    switch (kind) {
        case VEX_TOK_EOF:            return "EOF";
        case VEX_TOK_ERROR:          return "ERROR";
        case VEX_TOK_DIR_PACKAGE:    return "#package";
        case VEX_TOK_DIR_IMPORT:     return "#import";
        case VEX_TOK_DIR_OVERRIDE:   return "#override";
        case VEX_TOK_DIR_NATIVE:     return "#native";
        case VEX_TOK_DIR_ANNOTATION: return "#annotation";
        case VEX_TOK_KW_CLASS:       return "class";
        case VEX_TOK_KW_ENUM:        return "enum";
        case VEX_TOK_KW_STRUCT:      return "struct";
        case VEX_TOK_KW_INHERITS:    return "inherits";
        case VEX_TOK_KW_ANNOTATION:  return "annotation";
        case VEX_TOK_KW_PUBLIC:      return "public";
        case VEX_TOK_KW_PRIVATE:     return "private";
        case VEX_TOK_KW_FINAL:       return "final";
        case VEX_TOK_KW_ATOMIC:      return "atomic";
        case VEX_TOK_KW_DISCARD:     return "discard";
        case VEX_TOK_KW_INTRINSIC:   return "intrinsic";
        case VEX_TOK_KW_ASM:         return "asm";
        case VEX_TOK_KW_SIZEOF:      return "sizeof";
        case VEX_TOK_KW_ALIGNOF:     return "alignof";
        case VEX_TOK_KW_CONSTRUCT:   return "construct";
        case VEX_TOK_KW_DECONSTRUCT: return "deconstruct";
        case VEX_TOK_KW_PUSH_CONTEXT: return "push_context";
        case VEX_TOK_KW_CONTEXT:     return "context";
        case VEX_TOK_KW_EXTERN:      return "extern";
        case VEX_TOK_KW_FN:          return "fn";
        case VEX_TOK_KW_SELF:        return "self";
        case VEX_TOK_KW_RETURN:      return "return";
        case VEX_TOK_KW_IF:          return "if";
        case VEX_TOK_KW_ELSE:        return "else";
        case VEX_TOK_KW_WHILE:       return "while";
        case VEX_TOK_KW_DO:          return "do";
        case VEX_TOK_KW_FOR:         return "for";
        case VEX_TOK_KW_SWITCH:      return "switch";
        case VEX_TOK_KW_CASE:        return "case";
        case VEX_TOK_KW_DEFAULT:     return "default";
        case VEX_TOK_KW_BREAK:       return "break";
        case VEX_TOK_KW_CONTINUE:    return "continue";
        case VEX_TOK_KW_TRUE:        return "true";
        case VEX_TOK_KW_FALSE:       return "false";
        case VEX_TOK_KW_NULL:        return "null";
        case VEX_TOK_IDENT:          return "IDENT";
        case VEX_TOK_INT:            return "INT";
        case VEX_TOK_FLOAT:          return "FLOAT";
        case VEX_TOK_STRING:         return "STRING";
        case VEX_TOK_CHAR:           return "CHAR";
        case VEX_TOK_LBRACE:         return "{";
        case VEX_TOK_RBRACE:         return "}";
        case VEX_TOK_LPAREN:         return "(";
        case VEX_TOK_RPAREN:         return ")";
        case VEX_TOK_LBRACKET:       return "[";
        case VEX_TOK_RBRACKET:       return "]";
        case VEX_TOK_SEMI:           return ";";
        case VEX_TOK_COMMA:          return ",";
        case VEX_TOK_COLON:          return ":";
        case VEX_TOK_COLON_COLON:    return "::";
        case VEX_TOK_DOT:            return ".";
        case VEX_TOK_DOT_DOT:        return "..";
        case VEX_TOK_ELLIPSIS:       return "...";
        case VEX_TOK_QUESTION:       return "?";
        case VEX_TOK_ASSIGN:         return "=";
        case VEX_TOK_PLUS:           return "+";
        case VEX_TOK_MINUS:          return "-";
        case VEX_TOK_STAR:           return "*";
        case VEX_TOK_STAR_STAR:      return "**";
        case VEX_TOK_SLASH:          return "/";
        case VEX_TOK_PERCENT:        return "%";
        case VEX_TOK_CARET:          return "^";
        case VEX_TOK_TILDE:          return "~";
        case VEX_TOK_BANG:           return "!";
        case VEX_TOK_AMP:            return "&";
        case VEX_TOK_PIPE:           return "|";
        case VEX_TOK_SHL:            return "<<";
        case VEX_TOK_SHR:            return ">>";
        case VEX_TOK_EQ:             return "==";
        case VEX_TOK_NEQ:            return "!=";
        case VEX_TOK_LT:             return "<";
        case VEX_TOK_LTE:            return "<=";
        case VEX_TOK_GT:             return ">";
        case VEX_TOK_GTE:            return ">=";
        case VEX_TOK_AND:            return "&&";
        case VEX_TOK_OR:             return "||";
        case VEX_TOK_PLUS_ASSIGN:    return "+=";
        case VEX_TOK_MINUS_ASSIGN:   return "-=";
        case VEX_TOK_STAR_ASSIGN:    return "*=";
        case VEX_TOK_SLASH_ASSIGN:   return "/=";
        case VEX_TOK_PERCENT_ASSIGN: return "%=";
        case VEX_TOK_AMP_ASSIGN:     return "&=";
        case VEX_TOK_PIPE_ASSIGN:    return "|=";
        case VEX_TOK_CARET_ASSIGN:   return "^=";
        case VEX_TOK_SHL_ASSIGN:     return "<<=";
        case VEX_TOK_SHR_ASSIGN:     return ">>=";
        case VEX_TOK_PLUS_PLUS:      return "++";
        case VEX_TOK_MINUS_MINUS:    return "--";
    }
    return "?";
}
