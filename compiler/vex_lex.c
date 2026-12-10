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
    if (VexLex_matchKw(s, len, "abstract")) { return VEX_TOK_KW_ABSTRACT; }
    if (VexLex_matchKw(s, len, "struct")) { return VEX_TOK_KW_STRUCT; }
    if (VexLex_matchKw(s, len, "internal")) { return VEX_TOK_KW_INTERNAL; }
    if (VexLex_matchKw(s, len, "private")) { return VEX_TOK_KW_PRIVATE; }
    if (VexLex_matchKw(s, len, "atomic")) { return VEX_TOK_KW_ATOMIC; }
    if (VexLex_matchKw(s, len, "construct")) { return VEX_TOK_KW_CONSTRUCT; }
    if (VexLex_matchKw(s, len, "deconstruct")) { return VEX_TOK_KW_DECONSTRUCT; }
    if (VexLex_matchKw(s, len, "extern")) { return VEX_TOK_KW_EXTERN; }
    if (VexLex_matchKw(s, len, "fn")) { return VEX_TOK_KW_FN; }
    if (VexLex_matchKw(s, len, "self")) { return VEX_TOK_KW_SELF; }
    if (VexLex_matchKw(s, len, "return")) { return VEX_TOK_KW_RETURN; }
    if (VexLex_matchKw(s, len, "if")) { return VEX_TOK_KW_IF; }
    if (VexLex_matchKw(s, len, "else")) { return VEX_TOK_KW_ELSE; }
    if (VexLex_matchKw(s, len, "while")) { return VEX_TOK_KW_WHILE; }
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
 * Validates an escape sequence starting at backslash `p` within `[p, end)`.
 * Advances `*ioPtr` and `*ioCol` past the escape sequence.
 * @param ioPtr    in/out cursor pointing at '\\'
 * @param end      end of source buffer
 * @param line     current 1-based line
 * @param ioCol    in/out 1-based column
 * @param filename source filename for diagnostics
 * @return true when escape sequence is valid
 */
static bool VexLex_scanEscape(string *ioPtr, string end, u32 line, u32 *ioCol, string filename)
{
    string p = *ioPtr;
    u32 startCol = *ioCol;
    if (p + 1 >= end) {
        fprintf(stderr, "%s:%u:%u: lexical error [LEX-014]: truncated escape sequence\n",
                filename, line, startCol);
        *ioPtr = p + 1;
        *ioCol = *ioCol + 1u;
        return false;
    }
    char esc = p[1];
    if (esc == 'n' || esc == 'r' || esc == 't' || esc == '\\' ||
        esc == '"' || esc == '\'' || esc == '0' || esc == 'a' ||
        esc == 'b' || esc == 'f' || esc == 'v') {
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return true;
    }
    if (esc == 'x') {
        if (p + 3 < end && isxdigit((unsigned char) p[2]) && isxdigit((unsigned char) p[3])) {
            *ioPtr = p + 4;
            *ioCol = *ioCol + 4u;
            return true;
        }
        fprintf(stderr, "%s:%u:%u: lexical error [LEX-014]: invalid hex escape '\\x' (expected 2 hex digits)\n",
                filename, line, startCol);
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return false;
    }
    if (esc == 'u') {
        if (p + 2 < end && p[2] == '{') {
            string q = p + 3;
            u32 digits = 0u;
            u32 cp = 0u;
            bool overflow = false;
            while (q < end && isxdigit((unsigned char) *q)) {
                u32 d = (*q >= '0' && *q <= '9') ? (u32) (*q - '0')
                      : ((*q >= 'a' && *q <= 'f') ? (u32) (*q - 'a' + 10)
                                                  : (u32) (*q - 'A' + 10));
                if (digits < 8u) {
                    cp = (cp << 4) | d;
                } else {
                    overflow = true;
                }
                digits = digits + 1u;
                q = q + 1;
            }
            if (q < end && *q == '}' && digits >= 1u && digits <= 6u && !overflow && cp <= 0x10FFFFu) {
                bytes adv = (bytes) ((q + 1) - p);
                *ioPtr = q + 1;
                *ioCol = *ioCol + (u32) adv;
                return true;
            }
            fprintf(stderr, "%s:%u:%u: lexical error [LEX-014]: invalid unicode escape '\\u{...}'\n",
                    filename, line, startCol);
            if (q < end && *q == '}') {
                q = q + 1;
            }
            *ioCol = *ioCol + (u32) (q - p);
            *ioPtr = q;
            return false;
        }
        fprintf(stderr, "%s:%u:%u: lexical error [LEX-014]: invalid unicode escape '\\u' (expected '\\u{...}')\n",
                filename, line, startCol);
        *ioPtr = p + 2;
        *ioCol = *ioCol + 2u;
        return false;
    }
    fprintf(stderr, "%s:%u:%u: lexical error [LEX-014]: invalid escape sequence '\\%c'\n",
            filename, line, startCol, esc);
    *ioPtr = p + 2;
    *ioCol = *ioCol + 2u;
    return false;
}

/**
 * Lexes a complete vex lang source buffer into an arena-backed token list.
 * Enforces LEX-005 (no -> arrow operator), LEX-009, LEX-010, LEX-011,
 * LEX-012, LEX-013 (no // comments), LEX-014, LEX-015, and LEX-016.
 * @param arena    compiler arena
 * @param src      UTF-8 source text buffer
 * @param srcLen   exact byte length of src
 * @param filename source filename for diagnostics
 * @param out      receives token list
 * @return true when lexing succeeded with no errors
 */
bool vex_lex_all(VexCompilerArena *arena, string src, bytes srcLen, string filename, VexTokenList *out)
{
    memset(out, 0, sizeof(VexTokenList));
    string p = src;
    string end = src + srcLen;
    u32 line = 1u;
    u32 col = 1u;
    bool ok = true;

    if (srcLen >= 3u && (u8) p[0] == 0xEFu && (u8) p[1] == 0xBBu && (u8) p[2] == 0xBFu) {
        p = p + 3;
    }

    while (p < end) {
        char c = *p;

        if (c == '\0') {
            fprintf(stderr, "%s:%u:%u: lexical error [LEX-011]: embedded NUL byte in source file\n",
                    filename, line, col);
            ok = false;
            p = p + 1;
            col = col + 1u;
            continue;
        }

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

        if (c == '/' && p + 1 < end && p[1] == '/') {
            fprintf(stderr, "%s:%u:%u: lexical error [LEX-013]: single-line '//' comments are forbidden in vex lang; use '/* ... */'\n",
                    filename, line, col);
            ok = false;
            p = p + 2;
            col = col + 2u;
            while (p < end && *p != '\n') {
                if (*p == '\0') {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-011]: embedded NUL byte in comment\n",
                            filename, line, col);
                    ok = false;
                }
                p = p + 1;
                col = col + 1u;
            }
            continue;
        }

        if (c == '/' && p + 1 < end && p[1] == '*') {
            u32 openLine = line;
            u32 openCol = col;
            p = p + 2;
            col = col + 2u;
            bool closed = false;
            while (p < end) {
                if (p + 1 < end && p[0] == '*' && p[1] == '/') {
                    p = p + 2;
                    col = col + 2u;
                    closed = true;
                    break;
                }
                if (*p == '\0') {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-011]: embedded NUL byte in block comment\n",
                            filename, line, col);
                    ok = false;
                }
                if (*p == '\n') {
                    line = line + 1u;
                    col = 1u;
                } else {
                    col = col + 1u;
                }
                p = p + 1;
            }
            if (!closed) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-010]: unterminated block comment\n",
                        filename, openLine, openCol);
                ok = false;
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
            while (p < end && *p != '"' && *p != '\n' && *p != '\r') {
                if (*p == '\0') {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-011]: embedded NUL byte in string literal\n",
                            filename, line, col);
                    ok = false;
                    p = p + 1;
                    col = col + 1u;
                    continue;
                }
                if (*p == '\\' && p + 1 < end) {
                    if (p[1] == '\n') {
                        p = p + 2;
                        line = line + 1u;
                        col = 1u;
                        continue;
                    }
                    if (p[1] == '\r') {
                        break;
                    }
                    if (!VexLex_scanEscape(&p, end, line, &col, filename)) {
                        ok = false;
                    }
                    continue;
                }
                col = col + 1u;
                p = p + 1;
            }
            if (p >= end || *p != '"') {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-010]: unterminated string literal\n",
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
            u32 cpCount = 0u;
            bool charBad = false;
            while (p < end && *p != '\'' && *p != '\n' && *p != '\r') {
                if (*p == '\0') {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-011]: embedded NUL byte in char literal\n",
                            filename, line, col);
                    ok = false;
                    charBad = true;
                    p = p + 1;
                    col = col + 1u;
                    continue;
                }
                if (*p == '\\') {
                    if (!VexLex_scanEscape(&p, end, line, &col, filename)) {
                        ok = false;
                        charBad = true;
                    }
                    cpCount = cpCount + 1u;
                    continue;
                }
                u8 b0 = (u8) *p;
                bytes seqLen = 1u;
                if ((b0 & 0x80u) == 0u) {
                    seqLen = 1u;
                } else if ((b0 & 0xE0u) == 0xC0u) {
                    seqLen = 2u;
                } else if ((b0 & 0xF0u) == 0xE0u) {
                    seqLen = 3u;
                } else if ((b0 & 0xF8u) == 0xF0u) {
                    seqLen = 4u;
                }
                if (p + seqLen > end) {
                    seqLen = (bytes) (end - p);
                }
                p = p + seqLen;
                col = col + (u32) seqLen;
                cpCount = cpCount + 1u;
            }
            if (p >= end || *p != '\'') {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-010]: unterminated char literal\n",
                        filename, startLine, startCol);
                ok = false;
                if (!VexLex_push(arena, out, VexLex_makeToken(VEX_TOK_ERROR, start, (bytes) (p - start), startLine, startCol))) {
                    return false;
                }
                continue;
            }
            p = p + 1;
            col = col + 1u;
            if (cpCount == 0u) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-015]: empty character literal '' is forbidden\n",
                        filename, startLine, startCol);
                ok = false;
                charBad = true;
            } else if (cpCount > 1u) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-015]: character literal must contain exactly one code point (got %u)\n",
                        filename, startLine, startCol, cpCount);
                ok = false;
                charBad = true;
            }
            VexTokenKind ckind = charBad ? VEX_TOK_ERROR : VEX_TOK_CHAR;
            if (!VexLex_push(arena, out, VexLex_makeToken(ckind, start, (bytes) (p - start), startLine, startCol))) {
                return false;
            }
            continue;
        }

        if (isdigit((unsigned char) c)) {
            bool isFloat = false;
            bool badNum = false;
            string badNumMsg = nullptr;
            if (c == '0' && p + 1 < end && (p[1] == 'x' || p[1] == 'X')) {
                p = p + 2;
                col = col + 2u;
                bytes digits = 0u;
                bool prevUs = false;
                if (p < end && *p == '_') {
                    badNum = true;
                    badNumMsg = "underscore cannot immediately follow '0x' prefix";
                }
                while (p < end && (isxdigit((unsigned char) *p) || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        digits = digits + 1u;
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (digits == 0u) {
                    badNum = true;
                    badNumMsg = "hex literal requires at least one hex digit";
                } else if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
            } else if (c == '0' && p + 1 < end && (p[1] == 'b' || p[1] == 'B')) {
                p = p + 2;
                col = col + 2u;
                bytes digits = 0u;
                bool prevUs = false;
                if (p < end && *p == '_') {
                    badNum = true;
                    badNumMsg = "underscore cannot immediately follow '0b' prefix";
                }
                while (p < end && (*p == '0' || *p == '1' || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        digits = digits + 1u;
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (digits == 0u) {
                    badNum = true;
                    badNumMsg = "binary literal requires at least one binary digit";
                } else if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
            } else {
                bool leadingZero = (c == '0' && p + 1 < end && (isdigit((unsigned char) p[1]) || p[1] == '_'));
                bool prevUs = false;
                while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                    if (*p == '_') {
                        if (prevUs) {
                            badNum = true;
                            badNumMsg = "consecutive underscores in numeric literal";
                        }
                        prevUs = true;
                    } else {
                        prevUs = false;
                    }
                    p = p + 1;
                    col = col + 1u;
                }
                if (prevUs) {
                    badNum = true;
                    badNumMsg = "trailing underscore in numeric literal";
                }
                if (p + 1 < end && *p == '.' && (isdigit((unsigned char) p[1]) || p[1] == '_')) {
                    isFloat = true;
                    if (p[1] == '_') {
                        badNum = true;
                        badNumMsg = "underscore cannot immediately follow decimal point";
                    }
                    p = p + 1;
                    col = col + 1u;
                    bool fracUs = false;
                    while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                        if (*p == '_') {
                            if (fracUs) {
                                badNum = true;
                                badNumMsg = "consecutive underscores in numeric literal";
                            }
                            fracUs = true;
                        } else {
                            fracUs = false;
                        }
                        p = p + 1;
                        col = col + 1u;
                    }
                    if (fracUs) {
                        badNum = true;
                        badNumMsg = "trailing underscore in numeric literal";
                    }
                }
                if (p < end && (*p == 'e' || *p == 'E')) {
                    isFloat = true;
                    p = p + 1;
                    col = col + 1u;
                    if (p < end && (*p == '+' || *p == '-')) {
                        p = p + 1;
                        col = col + 1u;
                    }
                    if (p >= end || !isdigit((unsigned char) *p)) {
                        badNum = true;
                        badNumMsg = "malformed float exponent";
                        while (p < end && (isalnum((unsigned char) *p) || *p == '_')) {
                            p = p + 1;
                            col = col + 1u;
                        }
                    } else {
                        bool expUs = false;
                        while (p < end && (isdigit((unsigned char) *p) || *p == '_')) {
                            if (*p == '_') {
                                if (expUs) {
                                    badNum = true;
                                    badNumMsg = "consecutive underscores in numeric literal";
                                }
                                expUs = true;
                            } else {
                                expUs = false;
                            }
                            p = p + 1;
                            col = col + 1u;
                        }
                        if (expUs) {
                            badNum = true;
                            badNumMsg = "trailing underscore in numeric literal";
                        }
                    }
                }
                if (!isFloat && leadingZero && !badNum) {
                    badNum = true;
                    badNumMsg = "leading zeros are forbidden in decimal integer literals";
                }
                if (isFloat && p < end && (*p == 'f' || *p == 'F' || *p == 'd' || *p == 'D')) {
                    p = p + 1;
                    col = col + 1u;
                }
            }
            if (badNum) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-009]: %s\n",
                        filename, startLine, startCol,
                        badNumMsg ? badNumMsg : "malformed numeric literal");
                ok = false;
            }
            VexTokenKind kind = badNum ? VEX_TOK_ERROR : (isFloat ? VEX_TOK_FLOAT : VEX_TOK_INT);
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
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-002]: double-underscore identifier '%.*s' is reserved in vex lang\n",
                        filename, startLine, startCol, (i32) len, start);
                ok = false;
            } else if (VexLex_matchKw(start, len, "nullptr")) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-006]: 'nullptr' is forbidden in vex lang; use 'null'\n",
                        filename, startLine, startCol);
                ok = false;
            } else if (VexLex_matchKw(start, len, "alignof") || VexLex_matchKw(start, len, "asm")) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-007]: '%.*s' is removed in vex lang\n",
                        filename, startLine, startCol, (i32) len, start);
                ok = false;
            } else if (VexLex_matchKw(start, len, "public") ||
                       VexLex_matchKw(start, len, "interface") ||
                       VexLex_matchKw(start, len, "inherits") ||
                       VexLex_matchKw(start, len, "annotation") ||
                       VexLex_matchKw(start, len, "do") ||
                       VexLex_matchKw(start, len, "sizeof") ||
                       VexLex_matchKw(start, len, "push_context")) {
                fprintf(stderr, "%s:%u:%u: lexical error [LEX-008]: '%.*s' keyword is removed in vex lang\n",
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
                if ((unsigned char) c >= 128u) {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-016]: non-ASCII byte (0x%02X) outside string/comment; identifiers must use ASCII [A-Za-z_][A-Za-z0-9_]*\n",
                            filename, startLine, startCol, (unsigned int) (unsigned char) c);
                } else {
                    fprintf(stderr, "%s:%u:%u: lexical error [LEX-012]: unexpected character '%c' (identifiers may only use ASCII letters, digits, and '_')\n",
                            filename, startLine, startCol, c);
                }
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
        case VEX_TOK_DIR_ANNOTATION: return "#annotation";
        case VEX_TOK_KW_CLASS:       return "class";
        case VEX_TOK_KW_ABSTRACT:    return "abstract";
        case VEX_TOK_KW_STRUCT:      return "struct";
        case VEX_TOK_KW_INTERNAL:    return "internal";
        case VEX_TOK_KW_PRIVATE:     return "private";
        case VEX_TOK_KW_ATOMIC:      return "atomic";
        case VEX_TOK_KW_CONSTRUCT:   return "construct";
        case VEX_TOK_KW_DECONSTRUCT: return "deconstruct";
        case VEX_TOK_KW_EXTERN:      return "extern";
        case VEX_TOK_KW_FN:          return "fn";
        case VEX_TOK_KW_SELF:        return "self";
        case VEX_TOK_KW_RETURN:      return "return";
        case VEX_TOK_KW_IF:          return "if";
        case VEX_TOK_KW_ELSE:        return "else";
        case VEX_TOK_KW_WHILE:       return "while";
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
