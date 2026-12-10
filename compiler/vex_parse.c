#include "vex_parse.h"

static VexToken VexParser_peek(readonly VexParser *p)
{
    if ((*p).count == 0u) {
        VexToken eof;
        memset(&eof, 0, sizeof(VexToken));
        eof.kind = VEX_TOK_EOF;
        return eof;
    }
    if ((*p).pos < (*p).count) {
        return (*p).tokens[(*p).pos];
    }
    return (*p).tokens[(*p).count - 1u];
}

static VexToken VexParser_peekAt(readonly VexParser *p, bytes offset)
{
    if ((*p).count == 0u) {
        VexToken eof;
        memset(&eof, 0, sizeof(VexToken));
        eof.kind = VEX_TOK_EOF;
        return eof;
    }
    if ((*p).pos < (*p).count && offset < (*p).count - (*p).pos) {
        return (*p).tokens[(*p).pos + offset];
    }
    return (*p).tokens[(*p).count - 1u];
}

static VexToken VexParser_advance(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if ((*p).pos + 1u < (*p).count) {
        (*p).pos = (*p).pos + 1u;
    }
    return t;
}

static bool VexParser_check(readonly VexParser *p, VexTokenKind kind)
{
    return VexParser_peek(p).kind == kind;
}

static bool VexParser_match(VexParser *p, VexTokenKind kind)
{
    if (VexParser_check(p, kind)) {
        (discard) VexParser_advance(p);
        return true;
    }
    return false;
}

static fn VexParser_error(VexParser *p, VexToken t, string msg)
{
    fprintf(stderr, "%s:%u:%u: parse error: %s (got '%.*s')\n",
            (*p).filename, t.line, t.col, msg, (i32) t.len, t.start);
    (*p).hadError = true;
}

static VexToken VexParser_expect(VexParser *p, VexTokenKind kind, string msg)
{
    if (VexParser_check(p, kind)) {
        return VexParser_advance(p);
    }
    VexParser_error(p, VexParser_peek(p), msg);
    return VexParser_peek(p);
}

static VexStr VexParser_tokStr(VexToken t)
{
    VexStr s;
    s.data = t.start;
    s.len = t.len;
    return s;
}

static VexStr VexParser_stripQuotes(VexToken t)
{
    if (t.len >= 2u && t.start[0] == '"' && t.start[t.len - 1u] == '"') {
        VexStr s;
        s.data = t.start + 1;
        s.len = t.len - 2u;
        return s;
    }
    return VexParser_tokStr(t);
}

static bool VexParser_isPathSeg(VexTokenKind kind)
{
    return kind == VEX_TOK_IDENT ||
           (kind >= VEX_TOK_KW_CLASS && kind <= VEX_TOK_KW_NULL);
}

static VexToken VexParser_expectPathSeg(VexParser *p, string msg)
{
    if (VexParser_isPathSeg(VexParser_peek(p).kind)) {
        return VexParser_advance(p);
    }
    VexParser_error(p, VexParser_peek(p), msg);
    return VexParser_advance(p);
}

static VexStr VexParser_dottedPath(VexParser *p, VexStr *lastSeg)
{
    VexToken first = VexParser_expectPathSeg(p, "expected identifier in path");
    VexStr firstStr = VexParser_tokStr(first);
    if (lastSeg) {
        *lastSeg = firstStr;
    }
    if (!VexParser_check(p, VEX_TOK_DOT)) {
        return firstStr;
    }

    VexStr stackSegs[16];
    VexStr *segs = stackSegs;
    bytes cap = 16u;
    bytes count = 0u;
    segs[count] = firstStr;
    count = count + 1u;
    bytes totalLen = firstStr.len;

    while (VexParser_match(p, VEX_TOK_DOT)) {
        VexToken seg = VexParser_expectPathSeg(p, "expected identifier after '.'");
        VexStr segStr = VexParser_tokStr(seg);
        if (lastSeg) {
            *lastSeg = segStr;
        }
        if (count == cap) {
            bytes next = cap * 2u;
            VexStr *grown = (VexStr*) VexCompilerArena_alloc((*p).arena, next * sizeof(VexStr));
            if (grown) {
                memcpy(grown, segs, count * sizeof(VexStr));
                segs = grown;
                cap = next;
            }
        }
        if (count < cap) {
            segs[count] = segStr;
            count = count + 1u;
            totalLen = totalLen + 1u + segStr.len;
        }
    }

    char *buf = (char*) VexCompilerArena_alloc((*p).arena, totalLen + 1u);
    bytes pos = 0u;
    for (bytes i = 0u; i < count; i++) {
        if (i > 0u) {
            buf[pos] = '.';
            pos = pos + 1u;
        }
        if (segs[i].len > 0u) {
            memcpy(buf + pos, segs[i].data, segs[i].len);
            pos = pos + segs[i].len;
        }
    }
    buf[pos] = '\0';

    VexStr full;
    full.data = buf;
    full.len = pos;
    return full;
}

static VexStr VexParser_joinMangled(VexCompilerArena *arena, VexStr base,
                                    const VexStr *args, bytes argCount)
{
    bytes total = base.len;
    for (bytes i = 0u; i < argCount; i++) {
        total = total + 1u + args[i].len;
    }
    char *buf = (char*) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, base.data, base.len);
    pos = pos + base.len;
    for (bytes i = 0u; i < argCount; i++) {
        buf[pos] = '_';
        pos = pos + 1u;
        memcpy(buf + pos, args[i].data, args[i].len);
        pos = pos + args[i].len;
    }
    buf[pos] = '\0';
    VexStr out;
    out.data = buf;
    out.len = pos;
    return out;
}

static bool VexParser_parseGenericArgsDepth(VexParser *p, VexStr **outArgs, bytes *outCount, i32 *pendingGt)
{
    *outArgs = nullptr;
    *outCount = 0u;
    if (!VexParser_check(p, VEX_TOK_LT)) {
        return false;
    }
    bytes save = (*p).pos;
    i32 saveGt = *pendingGt;
    (discard) VexParser_advance(p);
    VexStr *args = nullptr;
    bytes count = 0u;
    bytes cap = 0u;
    while (*pendingGt == 0 && !VexParser_check(p, VEX_TOK_GT) &&
           !VexParser_check(p, VEX_TOK_SHR) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (!VexParser_check(p, VEX_TOK_IDENT)) {
            (*p).pos = save;
            *pendingGt = saveGt;
            return false;
        }
        VexToken id = VexParser_advance(p);
        VexStr argName = VexParser_tokStr(id);
        if (VexParser_check(p, VEX_TOK_LT)) {
            if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
                VexParser_error(p, VexParser_peek(p), "maximum generic nesting depth exceeded");
                (*p).pos = save;
                *pendingGt = saveGt;
                return false;
            }
            (*p).depth = (*p).depth + 1u;
            VexStr *subArgs = nullptr;
            bytes subCount = 0u;
            bool okSub = VexParser_parseGenericArgsDepth(p, &subArgs, &subCount, pendingGt);
            (*p).depth = (*p).depth - 1u;
            if (!okSub) {
                (*p).pos = save;
                *pendingGt = saveGt;
                return false;
            }
            argName = VexParser_joinMangled((*p).arena, argName, subArgs, subCount);
        }
        if (VexParser_check(p, VEX_TOK_LBRACKET) && VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACKET) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            char *sbuf = (char*) VexCompilerArena_alloc((*p).arena, argName.len + 3u);
            memcpy(sbuf, argName.data, argName.len);
            sbuf[argName.len] = '[';
            sbuf[argName.len + 1u] = ']';
            sbuf[argName.len + 2u] = '\0';
            argName.data = sbuf;
            argName.len = argName.len + 2u;
        }
        if (count == cap) {
            bytes next = cap > 0u ? cap * 2u : 4u;
            args = (VexStr*) VexCompilerArena_grow(
                (*p).arena, args, cap * sizeof(VexStr), next * sizeof(VexStr));
            cap = next;
        }
        args[count] = argName;
        count = count + 1u;
        if (*pendingGt > 0) {
            break;
        }
        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            break;
        }
    }
    if (*pendingGt > 0) {
        *pendingGt = *pendingGt - 1;
    } else if (VexParser_match(p, VEX_TOK_GT)) {
    } else if (VexParser_match(p, VEX_TOK_SHR)) {
        *pendingGt = *pendingGt + 1;
    } else {
        (*p).pos = save;
        *pendingGt = saveGt;
        return false;
    }
    *outArgs = args;
    *outCount = count;
    return true;
}

static bool VexParser_parseGenericArgs(VexParser *p, VexStr **outArgs, bytes *outCount)
{
    i32 pendingGt = 0;
    bytes save = (*p).pos;
    if (!VexParser_parseGenericArgsDepth(p, outArgs, outCount, &pendingGt) || pendingGt != 0) {
        (*p).pos = save;
        *outArgs = nullptr;
        *outCount = 0u;
        return false;
    }
    return true;
}

static bool VexParser_isExprStart(VexTokenKind kind)
{
    switch (kind) {
        case VEX_TOK_INT:
        case VEX_TOK_FLOAT:
        case VEX_TOK_STRING:
        case VEX_TOK_CHAR:
        case VEX_TOK_KW_TRUE:
        case VEX_TOK_KW_FALSE:
        case VEX_TOK_KW_NULL:
        case VEX_TOK_KW_SELF:
        case VEX_TOK_IDENT:
        case VEX_TOK_LPAREN:
        case VEX_TOK_LBRACE:
        case VEX_TOK_LBRACKET:
        case VEX_TOK_MINUS:
        case VEX_TOK_BANG:
        case VEX_TOK_TILDE:
        case VEX_TOK_PLUS_PLUS:
        case VEX_TOK_MINUS_MINUS:
            return true;
        default:
            return false;
    }
}

static bool VexParser_isAssignOp(VexTokenKind kind)
{
    switch (kind) {
        case VEX_TOK_ASSIGN:
        case VEX_TOK_PLUS_ASSIGN:
        case VEX_TOK_MINUS_ASSIGN:
        case VEX_TOK_STAR_ASSIGN:
        case VEX_TOK_SLASH_ASSIGN:
        case VEX_TOK_PERCENT_ASSIGN:
        case VEX_TOK_AMP_ASSIGN:
        case VEX_TOK_PIPE_ASSIGN:
        case VEX_TOK_CARET_ASSIGN:
        case VEX_TOK_SHL_ASSIGN:
        case VEX_TOK_SHR_ASSIGN:
            return true;
        default:
            return false;
    }
}

static VexExpr *VexParser_expr(VexParser *p);
static VexExpr *VexParser_unary(VexParser *p);
static VexStmt *VexParser_stmt(VexParser *p);
static VexStmt **VexParser_blockStmts(VexParser *p, bytes *outCount);
static VexAnnotUse VexParser_parseAnnotationUse(VexParser *p);

static VexExpr *VexParser_allocExpr(VexParser *p, VexExprKind kind, VexToken t)
{
    VexExpr *e = (VexExpr*) VexCompilerArena_alloc((*p).arena, sizeof(VexExpr));
    (*e).kind = kind;
    (*e).line = t.line;
    (*e).col = t.col;
    return e;
}

static VexStmt *VexParser_allocStmt(VexParser *p, VexStmtKind kind, VexToken t)
{
    VexStmt *s = (VexStmt*) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt));
    (*s).kind = kind;
    (*s).line = t.line;
    (*s).col = t.col;
    return s;
}

static bool VexParser_looksLikeLambda(readonly VexParser *p)
{
    if (!VexParser_check(p, VEX_TOK_LPAREN)) {
        return false;
    }
    bytes off = 1u;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
        return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
    }
    while (VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
        while (VexParser_peekAt(p, off).kind == VEX_TOK_DIR_ANNOTATION ||
               VexParser_peekAt(p, off).kind == VEX_TOK_KW_ATOMIC) {
            off = off + 1u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
            return false;
        }
        off = off + 1u;
        if (VexParser_peekAt(p, off).kind == VEX_TOK_COMMA) {
            off = off + 1u;
            continue;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
            return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
            VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
            off = off + 2u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
            return false;
        }
        off = off + 1u;
        if (VexParser_peekAt(p, off).kind == VEX_TOK_COMMA) {
            off = off + 1u;
            continue;
        }
        if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN) {
            return VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LBRACE;
        }
        return false;
    }
    return false;
}

static VexExpr *VexParser_lambdaExpr(VexParser *p)
{
    VexToken lp = VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for lambda");
    VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, lp);
    (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
    (*p).nextLambdaId = (*p).nextLambdaId + 1u;

    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexParam pr;
            memset(&pr, 0, sizeof(VexParam));
            pr.line = VexParser_peek(p).line;
            while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) || VexParser_check(p, VEX_TOK_KW_ATOMIC)) {
                if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                    VexToken at = VexParser_advance(p);
                    if (VexStr_equalsC(VexParser_tokStr(at), "#final")) {
                        pr.isFinal = true;
                    }
                }
                if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                    pr.isAtomic = true;
                }
            }
            VexToken firstTok = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter type or name");
            if (VexParser_check(p, VEX_TOK_COMMA) || VexParser_check(p, VEX_TOK_RPAREN)) {
                pr.typeName.data = nullptr;
                pr.typeName.len = 0u;
                pr.name = VexParser_tokStr(firstTok);
            } else {
                if (VexParser_match(p, VEX_TOK_LBRACKET)) {
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']'");
                    pr.isSlice = true;
                }
                VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter name");
                pr.typeName = VexParser_tokStr(firstTok);
                pr.name = VexParser_tokStr(nm);
            }
            if ((*lam).as.lambda.paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*lam).as.lambda.params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena,
                    (*lam).as.lambda.params,
                    cap * sizeof(VexParam),
                    next * sizeof(VexParam));
                cap = next;
            }
            (*lam).as.lambda.params[(*lam).as.lambda.paramCount] = pr;
            (*lam).as.lambda.paramCount = (*lam).as.lambda.paramCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after lambda parameters");
    (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
    return lam;
}

static VexExpr *VexParser_primary(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if (VexParser_looksLikeLambda(p)) {
        return VexParser_lambdaExpr(p);
    }
    if (VexParser_match(p, VEX_TOK_INT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_FLOAT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_FLOAT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_STRING)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_STRING, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_CHAR)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_CHAR, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_KW_TRUE)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_BOOL, t);
        (*e).as.boolVal = true;
        return e;
    }
    if (VexParser_match(p, VEX_TOK_KW_FALSE)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_BOOL, t);
        (*e).as.boolVal = false;
        return e;
    }
    if (VexParser_match(p, VEX_TOK_KW_NULL)) {
        return VexParser_allocExpr(p, VEX_EXPR_NULL, t);
    }
    if (VexParser_check(p, VEX_TOK_LBRACE) &&
        VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACE) {
        (discard) VexParser_advance(p);
        (discard) VexParser_advance(p);
        return VexParser_allocExpr(p, VEX_EXPR_EMPTY_BLOCK, t);
    }
    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, t);
        (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
        (*p).nextLambdaId = (*p).nextLambdaId + 1u;
        (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
        return lam;
    }
    if (VexParser_match(p, VEX_TOK_KW_SELF)) {
        return VexParser_allocExpr(p, VEX_EXPR_SELF, t);
    }
    if (VexParser_match(p, VEX_TOK_KW_CONSTRUCT)) {
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_IDENT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_check(p, VEX_TOK_KW_ATOMIC) &&
        (VexParser_peekAt(p, 1u).kind == VEX_TOK_LT || VexParser_peekAt(p, 1u).kind == VEX_TOK_DOT)) {
        (discard) VexParser_advance(p);
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_IDENT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_IDENT)) {
        if (VexParser_match(p, VEX_TOK_COLON_COLON)) {
            VexToken target = VexParser_expect(p, VEX_TOK_IDENT, "expected function name after '::'");
            VexExpr *ref = VexParser_allocExpr(p, VEX_EXPR_FN_REF, t);
            (*ref).as.fnRef.owner = VexParser_tokStr(t);
            (*ref).as.fnRef.target = VexParser_tokStr(target);
            return ref;
        }
        VexExpr *e = VexParser_allocExpr(p, VEX_EXPR_IDENT, t);
        (*e).as.lit = VexParser_tokStr(t);
        return e;
    }
    if (VexParser_match(p, VEX_TOK_LBRACKET)) {
        VexExpr *vl = VexParser_allocExpr(p, VEX_EXPR_VIEW_LIT, t);
        bytes vcap = 0u;
        if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
            do {
                VexExpr *item = VexParser_expr(p);
                if ((*vl).as.viewLit.itemCount == vcap) {
                    bytes next = vcap > 0u ? vcap * 2u : 4u;
                    (*vl).as.viewLit.items = (VexExpr**) VexCompilerArena_grow(
                        (*p).arena,
                        (*vl).as.viewLit.items,
                        vcap * sizeof(VexExpr*),
                        next * sizeof(VexExpr*));
                    vcap = next;
                }
                (*vl).as.viewLit.items[(*vl).as.viewLit.itemCount] = item;
                (*vl).as.viewLit.itemCount = (*vl).as.viewLit.itemCount + 1u;
            } while (VexParser_match(p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after view literal");
        return vl;
    }
    if (VexParser_match(p, VEX_TOK_LPAREN)) {
        VexExpr *inner = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')'");
        return inner;
    }

    VexParser_error(p, t, "expected expression");
    (discard) VexParser_advance(p);
    return VexParser_allocExpr(p, VEX_EXPR_NULL, t);
}

static VexExpr *VexParser_postfix(VexParser *p)
{
    VexExpr *expr = VexParser_primary(p);
    for (;;) {
        if (VexParser_match(p, VEX_TOK_DOT)) {
            VexToken fld = VexParser_expect(p, VEX_TOK_IDENT, "expected member name after '.'");
            VexExpr *m = VexParser_allocExpr(p, VEX_EXPR_MEMBER, fld);
            (*m).as.member.object = expr;
            (*m).as.member.field = VexParser_tokStr(fld);
            expr = m;
        } else if (VexParser_match(p, VEX_TOK_LBRACKET)) {
            VexToken lb = VexParser_peek(p);
            if (VexParser_match(p, VEX_TOK_DOT_DOT)) {
                VexParser_error(p, lb, "use '[first, last]' instead of '[first..last]'");
                while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
                    (discard) VexParser_advance(p);
                }
                (discard) VexParser_match(p, VEX_TOK_RBRACKET);
                return expr;
            }
            if (VexParser_match(p, VEX_TOK_COMMA)) {
                VexExpr *endExpr = nullptr;
                if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
                    endExpr = VexParser_expr(p);
                }
                (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after sub-block range");
                VexExpr *sl = VexParser_allocExpr(p, VEX_EXPR_SLICE, lb);
                (*sl).as.slice.object = expr;
                (*sl).as.slice.start = nullptr;
                (*sl).as.slice.end = endExpr;
                expr = sl;
            } else {
                VexExpr *idx = VexParser_expr(p);
                if (VexParser_match(p, VEX_TOK_DOT_DOT)) {
                    VexParser_error(p, lb, "use '[first, last]' instead of '[first..last]'");
                    while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
                        (discard) VexParser_advance(p);
                    }
                    (discard) VexParser_match(p, VEX_TOK_RBRACKET);
                    return expr;
                }
                if (VexParser_match(p, VEX_TOK_COMMA)) {
                    VexExpr *endExpr = nullptr;
                    if (!VexParser_check(p, VEX_TOK_RBRACKET)) {
                        endExpr = VexParser_expr(p);
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after sub-block range");
                    VexExpr *sl = VexParser_allocExpr(p, VEX_EXPR_SLICE, lb);
                    (*sl).as.slice.object = expr;
                    (*sl).as.slice.start = idx;
                    (*sl).as.slice.end = endExpr;
                    expr = sl;
                } else {
                    (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']' after index");
                    VexExpr *node = VexParser_allocExpr(p, VEX_EXPR_INDEX, lb);
                    (*node).as.index.object = expr;
                    (*node).as.index.index = idx;
                    expr = node;
                }
            }
        } else {
            bytes savePos = (*p).pos;
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            bool hasGenerics = false;
            if (((*expr).kind == VEX_EXPR_IDENT || (*expr).kind == VEX_EXPR_MEMBER) &&
                VexParser_check(p, VEX_TOK_LT)) {
                if (VexParser_parseGenericArgs(p, &gargs, &gcount) && VexParser_check(p, VEX_TOK_LPAREN)) {
                    hasGenerics = true;
                } else {
                    (*p).pos = savePos;
                    gargs = nullptr;
                    gcount = 0u;
                }
            }
            if (VexParser_match(p, VEX_TOK_LPAREN)) {
                VexToken lp = VexParser_peek(p);
                VexExpr *call = VexParser_allocExpr(p, VEX_EXPR_CALL, lp);
                (*call).as.call.callee = expr;
                (*call).as.call.genericArgs = hasGenerics ? gargs : nullptr;
                (*call).as.call.genericArgCount = hasGenerics ? gcount : 0u;
                if ((*expr).kind == VEX_EXPR_IDENT && VexStr_equalsC((*expr).as.lit, "construct")) {
                    (*call).as.call.isConstructDelegate = true;
                }

                bytes cap = 0u;
                if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                    do {
                        VexExpr *arg = VexParser_expr(p);
                        if ((*call).as.call.argCount == cap) {
                            bytes next = cap > 0u ? cap * 2u : 4u;
                            (*call).as.call.args = (VexExpr**) VexCompilerArena_grow(
                                (*p).arena,
                                (*call).as.call.args,
                                cap * sizeof(VexExpr*),
                                next * sizeof(VexExpr*));
                            cap = next;
                        }
                        (*call).as.call.args[(*call).as.call.argCount] = arg;
                        (*call).as.call.argCount = (*call).as.call.argCount + 1u;
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
                (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after arguments");
                expr = call;
            } else if (VexParser_check(p, VEX_TOK_PLUS_PLUS) || VexParser_check(p, VEX_TOK_MINUS_MINUS)) {
                VexToken op = VexParser_advance(p);
                VexExpr *pf = VexParser_allocExpr(p, VEX_EXPR_POSTFIX, op);
                (*pf).as.postfix.op = op.kind;
                (*pf).as.postfix.operand = expr;
                expr = pf;
            } else {
                break;
            }
        }
    }
    return expr;
}

static bool VexParser_isPrimitiveTypeTok(VexStr name)
{
    return VexStr_equalsC(name, "i8") || VexStr_equalsC(name, "i16") ||
           VexStr_equalsC(name, "i32") || VexStr_equalsC(name, "i64") ||
           VexStr_equalsC(name, "i128") ||
           VexStr_equalsC(name, "u8") || VexStr_equalsC(name, "u16") ||
           VexStr_equalsC(name, "u32") || VexStr_equalsC(name, "u64") ||
           VexStr_equalsC(name, "u128") || VexStr_equalsC(name, "bytes") ||
           VexStr_equalsC(name, "b16") || VexStr_equalsC(name, "f16") ||
           VexStr_equalsC(name, "f32") || VexStr_equalsC(name, "f64") ||
           VexStr_equalsC(name, "bool") || VexStr_equalsC(name, "utf8") ||
           VexStr_equalsC(name, "string") || VexStr_equalsC(name, "any");
}

static VexExpr *VexParser_unaryImpl(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if (t.kind == VEX_TOK_LPAREN && !VexParser_looksLikeLambda(p)) {
        VexToken t1 = VexParser_peekAt(p, 1u);
        VexToken t2 = VexParser_peekAt(p, 2u);
        VexToken t3 = VexParser_peekAt(p, 3u);
        if (t1.kind == VEX_TOK_KW_FN && t2.kind == VEX_TOK_RPAREN) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.isDiscard = true;
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
        if (t1.kind == VEX_TOK_KW_ATOMIC && t2.kind == VEX_TOK_RPAREN) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.isAtomicCast = true;
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
        if (t1.kind == VEX_TOK_IDENT && t2.kind == VEX_TOK_LT) {
            bytes off = 3u;
            i32 gdepth = 1;
            bool validGen = true;
            while (gdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                VexTokenKind gk = VexParser_peekAt(p, off).kind;
                if (gk == VEX_TOK_LT) {
                    gdepth = gdepth + 1;
                } else if (gk == VEX_TOK_GT) {
                    gdepth = gdepth - 1;
                } else if (gk == VEX_TOK_SHR) {
                    gdepth = gdepth - 2;
                } else if (gk != VEX_TOK_IDENT && gk != VEX_TOK_COMMA &&
                           gk != VEX_TOK_LBRACKET && gk != VEX_TOK_RBRACKET) {
                    validGen = false;
                    break;
                }
                off = off + 1u;
            }
            if (validGen && gdepth == 0) {
                if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
                    off = off + 2u;
                }
                if (VexParser_peekAt(p, off).kind == VEX_TOK_RPAREN &&
                    VexParser_isExprStart(VexParser_peekAt(p, off + 1u).kind)) {
                    (discard) VexParser_advance(p);
                    VexToken tyTok = VexParser_advance(p);
                    VexStr *gargs = nullptr;
                    bytes gcount = 0u;
                    (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
                    bool isSl = false;
                    if (VexParser_check(p, VEX_TOK_LBRACKET) && VexParser_peekAt(p, 1u).kind == VEX_TOK_RBRACKET) {
                        (discard) VexParser_advance(p);
                        (discard) VexParser_advance(p);
                        isSl = true;
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after cast type");
                    VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
                    (*c).as.cast.typeName = VexParser_tokStr(tyTok);
                    (*c).as.cast.genericArgs = gargs;
                    (*c).as.cast.genericArgCount = gcount;
                    (*c).as.cast.isSlice = isSl;
                    (*c).as.cast.operand = VexParser_unary(p);
                    return c;
                }
            }
        }
        if (t1.kind == VEX_TOK_IDENT &&
            t2.kind == VEX_TOK_LBRACKET && t3.kind == VEX_TOK_RBRACKET &&
            VexParser_peekAt(p, 4u).kind == VEX_TOK_RPAREN &&
            VexParser_isExprStart(VexParser_peekAt(p, 5u).kind)) {
            (discard) VexParser_advance(p);
            VexToken tyTok = VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.typeName = VexParser_tokStr(tyTok);
            (*c).as.cast.isSlice = true;
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
        bool allowCast = t1.kind == VEX_TOK_IDENT && t2.kind == VEX_TOK_RPAREN && VexParser_isExprStart(t3.kind);
        if (allowCast && (t3.kind == VEX_TOK_MINUS || t3.kind == VEX_TOK_PLUS_PLUS || t3.kind == VEX_TOK_MINUS_MINUS)) {
            allowCast = VexParser_isPrimitiveTypeTok(VexParser_tokStr(t1));
        }
        if (allowCast) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.typeName = VexParser_tokStr(t1);
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
    }
    if (t.kind == VEX_TOK_MINUS || t.kind == VEX_TOK_BANG || t.kind == VEX_TOK_TILDE ||
        t.kind == VEX_TOK_PLUS_PLUS || t.kind == VEX_TOK_MINUS_MINUS) {
        (discard) VexParser_advance(p);
        VexExpr *u = VexParser_allocExpr(p, VEX_EXPR_UNARY, t);
        (*u).as.unary.op = t.kind;
        (*u).as.unary.operand = VexParser_unary(p);
        return u;
    }
    return VexParser_postfix(p);
}

static VexExpr *VexParser_unary(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum expression nesting depth exceeded");
        VexExpr *dummy = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*dummy).as.lit = VexStr_fromC("0");
        return dummy;
    }
    (*p).depth = (*p).depth + 1u;
    VexExpr *res = VexParser_unaryImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

static VexExpr *VexParser_power(VexParser *p)
{
    VexExpr *left = VexParser_unary(p);
    if (VexParser_check(p, VEX_TOK_STAR_STAR)) {
        VexToken op = VexParser_advance(p);
        if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
            VexParser_error(p, op, "maximum expression nesting depth exceeded");
            return left;
        }
        (*p).depth = (*p).depth + 1u;
        VexExpr *right = VexParser_power(p);
        (*p).depth = (*p).depth - 1u;
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        return b;
    }
    return left;
}

static VexExpr *VexParser_factor(VexParser *p)
{
    VexExpr *left = VexParser_power(p);
    while (VexParser_check(p, VEX_TOK_STAR) ||
           VexParser_check(p, VEX_TOK_SLASH) ||
           VexParser_check(p, VEX_TOK_PERCENT)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_power(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_term(VexParser *p)
{
    VexExpr *left = VexParser_factor(p);
    while (VexParser_check(p, VEX_TOK_PLUS) || VexParser_check(p, VEX_TOK_MINUS)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_factor(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_shift(VexParser *p)
{
    VexExpr *left = VexParser_term(p);
    while (VexParser_check(p, VEX_TOK_SHL) || VexParser_check(p, VEX_TOK_SHR)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_term(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_comparison(VexParser *p)
{
    VexExpr *left = VexParser_shift(p);
    while (VexParser_check(p, VEX_TOK_LT) || VexParser_check(p, VEX_TOK_LTE) ||
           VexParser_check(p, VEX_TOK_GT) || VexParser_check(p, VEX_TOK_GTE)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_shift(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_equality(VexParser *p)
{
    VexExpr *left = VexParser_comparison(p);
    while (VexParser_check(p, VEX_TOK_EQ) || VexParser_check(p, VEX_TOK_NEQ)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_comparison(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitAnd(VexParser *p)
{
    VexExpr *left = VexParser_equality(p);
    while (VexParser_check(p, VEX_TOK_AMP)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_equality(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitXor(VexParser *p)
{
    VexExpr *left = VexParser_bitAnd(p);
    while (VexParser_check(p, VEX_TOK_CARET)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitAnd(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_bitOr(VexParser *p)
{
    VexExpr *left = VexParser_bitXor(p);
    while (VexParser_check(p, VEX_TOK_PIPE)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitXor(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_logicAnd(VexParser *p)
{
    VexExpr *left = VexParser_bitOr(p);
    while (VexParser_check(p, VEX_TOK_AND)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_bitOr(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_logicOr(VexParser *p)
{
    VexExpr *left = VexParser_logicAnd(p);
    while (VexParser_check(p, VEX_TOK_OR)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_logicAnd(p);
        VexExpr *b = VexParser_allocExpr(p, VEX_EXPR_BINARY, op);
        (*b).as.binary.op = op.kind;
        (*b).as.binary.left = left;
        (*b).as.binary.right = right;
        left = b;
    }
    return left;
}

static VexExpr *VexParser_exprImpl(VexParser *p)
{
    VexExpr *cond = VexParser_logicOr(p);
    if (VexParser_check(p, VEX_TOK_QUESTION)) {
        VexToken q = VexParser_advance(p);
        VexExpr *thenE = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' in ternary expression");
        VexExpr *elseE = VexParser_expr(p);
        VexExpr *ter = VexParser_allocExpr(p, VEX_EXPR_TERNARY, q);
        (*ter).as.ternary.cond = cond;
        (*ter).as.ternary.thenExpr = thenE;
        (*ter).as.ternary.elseExpr = elseE;
        return ter;
    }
    return cond;
}

static VexExpr *VexParser_expr(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum expression nesting depth exceeded");
        VexExpr *dummy = VexParser_allocExpr(p, VEX_EXPR_INT, t);
        (*dummy).as.lit = VexStr_fromC("0");
        return dummy;
    }
    (*p).depth = (*p).depth + 1u;
    VexExpr *res = VexParser_exprImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

static VexStmt **VexParser_blockStmts(VexParser *p, bytes *outCount)
{
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{'");
    VexStmt **stmts = nullptr;
    bytes count = 0u;
    bytes cap = 0u;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexStmt *s = VexParser_stmt(p);
        if (count == cap) {
            bytes next = cap > 0u ? cap * 2u : 8u;
            stmts = (VexStmt**) VexCompilerArena_grow(
                (*p).arena, stmts, cap * sizeof(VexStmt*), next * sizeof(VexStmt*));
            cap = next;
        }
        stmts[count] = s;
        count = count + 1u;
    }
    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}'");
    *outCount = count;
    return stmts;
}

/**
 * Parses a braced block `{ ... }`, an empty statement `;`, or a single statement body.
 */
static VexStmt **VexParser_bodyStmts(VexParser *p, bytes *outCount)
{
    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        return VexParser_blockStmts(p, outCount);
    }
    if (VexParser_match(p, VEX_TOK_SEMI)) {
        *outCount = 0u;
        return nullptr;
    }
    if (VexParser_check(p, VEX_TOK_RBRACE) || VexParser_check(p, VEX_TOK_EOF) ||
        VexParser_check(p, VEX_TOK_KW_CASE) || VexParser_check(p, VEX_TOK_KW_DEFAULT)) {
        VexParser_error(p, VexParser_peek(p), "expected '{', ';', or statement");
        *outCount = 0u;
        return nullptr;
    }
    VexStmt *single = VexParser_stmt(p);
    VexStmt **arr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
    arr[0] = single;
    *outCount = 1u;
    return arr;
}

static bool VexParser_parsePostfixBlock(VexParser *p)
{
    if (!VexParser_check(p, VEX_TOK_LBRACKET)) {
        return false;
    }
    VexToken lb = VexParser_advance(p);
    if (VexParser_match(p, VEX_TOK_RBRACKET)) {
        return true;
    }
    VexParser_error(p, lb, "[TYPE]: fixed-size array type 'T[N]' is forbidden; use 'T[] name = T[N];'");
    while (!VexParser_check(p, VEX_TOK_RBRACKET) && !VexParser_check(p, VEX_TOK_EOF)) {
        (discard) VexParser_advance(p);
    }
    (discard) VexParser_match(p, VEX_TOK_RBRACKET);
    return true;
}

static bool VexParser_looksLikeVarDecl(readonly VexParser *p)
{
    bytes off = 0u;
    while (VexParser_peekAt(p, off).kind == VEX_TOK_DIR_ANNOTATION ||
           (VexParser_peekAt(p, off).kind == VEX_TOK_KW_ATOMIC &&
            VexParser_peekAt(p, off + 1u).kind != VEX_TOK_LT)) {
        if (VexParser_peekAt(p, off).kind == VEX_TOK_DIR_ANNOTATION) {
            off = off + 1u;
            if (VexParser_peekAt(p, off).kind == VEX_TOK_DOT &&
                VexParser_peekAt(p, off + 1u).kind == VEX_TOK_IDENT) {
                off = off + 2u;
            }
            if (VexParser_peekAt(p, off).kind == VEX_TOK_LPAREN) {
                off = off + 1u;
                i32 adepth = 1;
                while (adepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                    VexTokenKind ak = VexParser_peekAt(p, off).kind;
                    if (ak == VEX_TOK_LPAREN) {
                        adepth = adepth + 1;
                    } else if (ak == VEX_TOK_RPAREN) {
                        adepth = adepth - 1;
                    }
                    off = off + 1u;
                }
            }
        } else {
            off = off + 1u;
        }
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FN &&
        VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LPAREN) {
        off = off + 2u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT &&
        !(VexParser_peekAt(p, off).kind == VEX_TOK_KW_ATOMIC &&
          VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LT)) {
        return false;
    }
    off = off + 1u;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FN &&
        VexParser_peekAt(p, off + 1u).kind == VEX_TOK_LPAREN) {
        off = off + 2u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LPAREN) {
        off = off + 1u;
        i32 pdepth = 1;
        while (pdepth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                pdepth = pdepth - 1;
            }
            off = off + 1u;
        }
        return pdepth == 0 && VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
        i32 depth = 1;
        off = off + 1u;
        while (depth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LT) {
                depth = depth + 1;
            } else if (k == VEX_TOK_GT) {
                depth = depth - 1;
            } else if (k == VEX_TOK_SHR) {
                depth = depth - 2;
            } else if (k != VEX_TOK_IDENT && k != VEX_TOK_COMMA &&
                       k != VEX_TOK_LBRACKET && k != VEX_TOK_RBRACKET) {
                return false;
            }
            off = off + 1u;
        }
        if (depth != 0) {
            return false;
        }
    }
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET) {
        off = off + 1u;
        while (VexParser_peekAt(p, off).kind != VEX_TOK_RBRACKET &&
               VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            off = off + 1u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_RBRACKET) {
            return false;
        }
        off = off + 1u;
    }
    return VexParser_peekAt(p, off).kind == VEX_TOK_IDENT;
}

static fn VexParser_parseForQualifiers(VexParser *p, bool *isFinal, bool *isAtomic, bool *isNotNull)
{
    while (VexParser_check(p, VEX_TOK_KW_ATOMIC) || VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
        if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
            if (isAtomic) {
                *isAtomic = true;
            }
        } else if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
            VexToken at = VexParser_advance(p);
            VexStr aname = VexParser_tokStr(at);
            if (VexStr_equalsC(aname, "#final") && isFinal) {
                *isFinal = true;
            } else if (VexStr_equalsC(aname, "#notnull") && isNotNull) {
                *isNotNull = true;
            }
            if (VexParser_match(p, VEX_TOK_DOT)) {
                (discard) VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name");
            }
            if (VexParser_match(p, VEX_TOK_LPAREN)) {
                i32 d = 1;
                while (d > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                    VexTokenKind k = VexParser_advance(p).kind;
                    if (k == VEX_TOK_LPAREN) {
                        d = d + 1;
                    } else if (k == VEX_TOK_RPAREN) {
                        d = d - 1;
                    }
                }
            }
        }
    }
}

static fn VexParser_checkAssignInCond(VexParser *p)
{
    if (!VexParser_isAssignOp(VexParser_peek(p).kind)) {
        return;
    }
    VexToken op = VexParser_advance(p);
    if (op.kind == VEX_TOK_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: assignment '=' is not allowed in a condition (did you mean '=='?)");
    } else if (op.kind == VEX_TOK_SHR_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: shift-assign '>>=' is not allowed in a condition (did you mean '>='?)");
    } else if (op.kind == VEX_TOK_SHL_ASSIGN) {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: shift-assign '<<=' is not allowed in a condition (did you mean '<='?)");
    } else {
        VexParser_error(p, op, "[OP-ASSIGN-COND]: compound assignment operator is not allowed in a condition");
    }
    (discard) VexParser_expr(p);
}

static VexStmt *VexParser_forStmt(VexParser *p, VexToken kw)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'for'");

    bool leadFinal = false;
    bool leadAtomic = false;
    bool leadNotNull = false;
    bytes headerStart = (*p).pos;
    VexParser_parseForQualifiers(p, &leadFinal, &leadAtomic, &leadNotNull);

    bool isForInTyped = false;
    bool isForInUntyped = false;
    if (VexParser_check(p, VEX_TOK_IDENT)) {
        if (VexParser_peekAt(p, 1u).kind == VEX_TOK_COLON) {
            isForInUntyped = true;
        } else {
            bytes off = 1u;
            if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
                i32 gd = 1;
                off = off + 1u;
                while (gd > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
                    VexTokenKind gk = VexParser_peekAt(p, off).kind;
                    if (gk == VEX_TOK_LT) {
                        gd = gd + 1;
                    } else if (gk == VEX_TOK_GT) {
                        gd = gd - 1;
                    } else if (gk == VEX_TOK_SHR) {
                        gd = gd - 2;
                    } else if (gk != VEX_TOK_IDENT && gk != VEX_TOK_COMMA &&
                               gk != VEX_TOK_LBRACKET && gk != VEX_TOK_RBRACKET) {
                        gd = -1;
                        break;
                    }
                    off = off + 1u;
                }
                if (gd != 0) {
                    off = 0u;
                }
            }
            if (off > 0u) {
                if (VexParser_peekAt(p, off).kind == VEX_TOK_LBRACKET &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_RBRACKET) {
                    off = off + 2u;
                }
                if (VexParser_peekAt(p, off).kind == VEX_TOK_IDENT &&
                    VexParser_peekAt(p, off + 1u).kind == VEX_TOK_COLON) {
                    isForInTyped = true;
                }
            }
        }
    }

    if (isForInTyped || isForInUntyped) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_IN, kw);
        (*s).as.forIn.isFinal = leadFinal;
        (*s).as.forIn.isAtomic = leadAtomic;
        (*s).as.forIn.isNotNull = leadNotNull;
        if (isForInTyped) {
            VexToken ty = VexParser_advance(p);
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            if (VexParser_check(p, VEX_TOK_LT)) {
                (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
            }
            (*s).as.forIn.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.typeName = VexParser_tokStr(ty);
            (*s).as.forIn.genericArgs = gargs;
            (*s).as.forIn.genericArgCount = gcount;
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        } else {
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        }
        (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' in for-in loop");
        (*s).as.forIn.iterable = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for-in iterable");
        (*s).as.forIn.body = VexParser_bodyStmts(p, &(*s).as.forIn.bodyCount);
        return s;
    }

    (*p).pos = headerStart;
    bool hasSemi = false;
    {
        i32 pdepth = 0;
        for (bytes off = 0u; VexParser_peekAt(p, off).kind != VEX_TOK_EOF; off = off + 1u) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LPAREN) {
                pdepth = pdepth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                if (pdepth == 0) {
                    break;
                }
                pdepth = pdepth - 1;
            } else if (k == VEX_TOK_SEMI && pdepth == 0) {
                hasSemi = true;
                break;
            }
        }
    }
    if (!hasSemi) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_C, kw);
        if (!VexParser_check(p, VEX_TOK_RPAREN)) {
            (*s).as.forC.cond = VexParser_expr(p);
            VexParser_checkAssignInCond(p);
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for condition");
        (*s).as.forC.body = VexParser_bodyStmts(p, &(*s).as.forC.bodyCount);
        return s;
    }

    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_C, kw);
    if (!VexParser_check(p, VEX_TOK_SEMI)) {
        VexStr sharedType;
        sharedType.data = nullptr;
        sharedType.len = 0u;
        VexStr *sharedGargs = nullptr;
        bytes sharedGcount = 0u;
        bool sharedSlice = false;
        bool sharedFinal = false;
        bool sharedAtomic = false;
        bool sharedNotNull = false;
        bytes cap = 0u;
        do {
            VexForInitVar iv;
            memset(&iv, 0, sizeof(VexForInitVar));
            bool qFinal = false;
            bool qAtomic = false;
            bool qNotNull = false;
            VexParser_parseForQualifiers(p, &qFinal, &qAtomic, &qNotNull);
            bool hasOwnType = VexParser_looksLikeVarDecl(p);
            if (hasOwnType) {
                VexToken ty = VexParser_advance(p);
                VexStr *gargs = nullptr;
                bytes gcount = 0u;
                if (VexParser_check(p, VEX_TOK_LT)) {
                    (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
                }
                iv.isSlice = VexParser_parsePostfixBlock(p);
                iv.typeName = VexParser_tokStr(ty);
                iv.genericArgs = gargs;
                iv.genericArgCount = gcount;
                iv.isFinal = qFinal;
                iv.isAtomic = qAtomic;
                iv.isNotNull = qNotNull;
                if ((*s).as.forC.initCount == 0u) {
                    sharedType = iv.typeName;
                    sharedGargs = gargs;
                    sharedGcount = gcount;
                    sharedSlice = iv.isSlice;
                    sharedFinal = qFinal;
                    sharedAtomic = qAtomic;
                    sharedNotNull = qNotNull;
                }
            } else {
                iv.typeName = sharedType;
                iv.genericArgs = sharedGargs;
                iv.genericArgCount = sharedGcount;
                iv.isSlice = sharedSlice;
                iv.isFinal = qFinal || sharedFinal;
                iv.isAtomic = qAtomic || sharedAtomic;
                iv.isNotNull = qNotNull || sharedNotNull;
            }
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected loop variable name");
            iv.varName = VexParser_tokStr(nm);
            if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                iv.init = VexParser_expr(p);
            }
            if ((*s).as.forC.initCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*s).as.forC.inits = (VexForInitVar*) VexCompilerArena_grow(
                    (*p).arena,
                    (*s).as.forC.inits,
                    cap * sizeof(VexForInitVar),
                    next * sizeof(VexForInitVar));
                cap = next;
            }
            (*s).as.forC.inits[(*s).as.forC.initCount] = iv;
            (*s).as.forC.initCount = (*s).as.forC.initCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after for-init");
    if (!VexParser_check(p, VEX_TOK_SEMI)) {
        (*s).as.forC.cond = VexParser_expr(p);
        VexParser_checkAssignInCond(p);
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after for-condition");
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        VexExpr *stepLhs = VexParser_expr(p);
        if (VexParser_isAssignOp(VexParser_peek(p).kind)) {
            VexToken sop = VexParser_advance(p);
            VexStmt *st = VexParser_allocStmt(p, VEX_STMT_ASSIGN, sop);
            (*st).as.assign.target = stepLhs;
            (*st).as.assign.op = sop.kind;
            (*st).as.assign.value = VexParser_expr(p);
            (*s).as.forC.stepStmt = st;
        } else {
            (*s).as.forC.step = stepLhs;
        }
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for header");
    (*s).as.forC.body = VexParser_bodyStmts(p, &(*s).as.forC.bodyCount);
    return s;
}

static VexStmt *VexParser_switchStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_SWITCH, kw);
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'switch'");
    (*s).as.switchStmt.expr = VexParser_expr(p);
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after switch expression");
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' to open switch");

    bytes cap = 0u;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexSwitchCase arm;
        memset(&arm, 0, sizeof(VexSwitchCase));
        arm.line = VexParser_peek(p).line;
        if (VexParser_match(p, VEX_TOK_KW_CASE)) {
            bytes valCap = 2u;
            arm.values = (VexExpr**) VexCompilerArena_alloc((*p).arena, valCap * sizeof(VexExpr*));
            arm.values[0] = VexParser_expr(p);
            arm.valueCount = 1u;
            while (VexParser_match(p, VEX_TOK_COMMA)) {
                if (arm.valueCount == valCap) {
                    bytes nextValCap = valCap * 2u;
                    arm.values = (VexExpr**) VexCompilerArena_grow(
                        (*p).arena,
                        arm.values,
                        valCap * sizeof(VexExpr*),
                        nextValCap * sizeof(VexExpr*));
                    valCap = nextValCap;
                }
                arm.values[arm.valueCount] = VexParser_expr(p);
                arm.valueCount = arm.valueCount + 1u;
            }
            (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' after case label");
        } else if (VexParser_match(p, VEX_TOK_KW_DEFAULT)) {
            arm.isDefault = true;
            (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' after 'default'");
        } else {
            VexParser_error(p, VexParser_peek(p), "expected 'case' or 'default' in switch");
            (discard) VexParser_advance(p);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_LBRACE)) {
            VexToken bodyTok = VexParser_peek(p);
            arm.body = VexParser_blockStmts(p, &arm.bodyCount);
            if (arm.bodyCount == 0u) {
                VexParser_error(p, bodyTok, "[EMPTY]: switch arm body cannot be empty");
            }
        } else if (VexParser_check(p, VEX_TOK_SEMI) ||
                   VexParser_check(p, VEX_TOK_RBRACE) ||
                   VexParser_check(p, VEX_TOK_EOF) ||
                   VexParser_check(p, VEX_TOK_KW_CASE) ||
                   VexParser_check(p, VEX_TOK_KW_DEFAULT)) {
            VexParser_error(p, VexParser_peek(p),
                            "[EMPTY]: switch arm requires a statement or '{ ... }' block (fallthrough is forbidden)");
            if (VexParser_check(p, VEX_TOK_SEMI)) {
                (discard) VexParser_advance(p);
            }
        } else {
            VexStmt *single = VexParser_stmt(p);
            VexStmt **arr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
            arr[0] = single;
            arm.body = arr;
            arm.bodyCount = 1u;
        }
        if ((*s).as.switchStmt.caseCount == cap) {
            bytes next = cap > 0u ? cap * 2u : 4u;
            (*s).as.switchStmt.cases = (VexSwitchCase*) VexCompilerArena_grow(
                (*p).arena,
                (*s).as.switchStmt.cases,
                cap * sizeof(VexSwitchCase),
                next * sizeof(VexSwitchCase));
            cap = next;
        }
        (*s).as.switchStmt.cases[(*s).as.switchStmt.caseCount] = arm;
        (*s).as.switchStmt.caseCount = (*s).as.switchStmt.caseCount + 1u;
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' to close switch");
    return s;
}

static VexStmt *VexParser_ifStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_IF, kw);
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'if'");
    (*s).as.ifStmt.cond = VexParser_expr(p);
    VexParser_checkAssignInCond(p);
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after if condition");
    (*s).as.ifStmt.thenStmts = VexParser_bodyStmts(p, &(*s).as.ifStmt.thenCount);
    if (VexParser_match(p, VEX_TOK_KW_ELSE)) {
        if (VexParser_check(p, VEX_TOK_KW_IF)) {
            VexToken nestedIf = VexParser_advance(p);
            VexStmt **elseArr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
            elseArr[0] = VexParser_ifStmt(p, nestedIf);
            (*s).as.ifStmt.elseStmts = elseArr;
            (*s).as.ifStmt.elseCount = 1u;
        } else {
            (*s).as.ifStmt.elseStmts = VexParser_bodyStmts(p, &(*s).as.ifStmt.elseCount);
        }
    }
    return s;
}

static VexStmt *VexParser_stmtImpl(VexParser *p)
{
    VexToken t = VexParser_peek(p);

    if (VexParser_match(p, VEX_TOK_KW_RETURN)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_RETURN, t);
        if (!VexParser_check(p, VEX_TOK_SEMI)) {
            (*s).as.ret.value = VexParser_expr(p);
        }
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after return");
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_IF)) {
        return VexParser_ifStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_WHILE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_WHILE, t);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'while'");
        (*s).as.whileStmt.cond = VexParser_expr(p);
        VexParser_checkAssignInCond(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after while condition");
        (*s).as.whileStmt.body = VexParser_bodyStmts(p, &(*s).as.whileStmt.bodyCount);
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_FOR)) {
        return VexParser_forStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_SWITCH)) {
        return VexParser_switchStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_BREAK)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_BREAK, t);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after break");
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_CONTINUE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_CONTINUE, t);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after continue");
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_DECONSTRUCT)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_DECONSTRUCT, t);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'deconstruct'");
        (*s).as.decon.target = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after deconstruct target");
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after deconstruct(...)");
        return s;
    }

    if (VexParser_check(p, VEX_TOK_LBRACE)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_BLOCK, t);
        (*s).as.block.stmts = VexParser_blockStmts(p, &(*s).as.block.count);
        return s;
    }

    if (VexParser_looksLikeVarDecl(p)) {
        bool isFinal = false;
        bool isAtomic = false;
        bool hasIntention = false;
        bool isSlice = false;
        while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) ||
               (VexParser_check(p, VEX_TOK_KW_ATOMIC) && VexParser_peekAt(p, 1u).kind != VEX_TOK_LT)) {
            if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                VexAnnotUse use = VexParser_parseAnnotationUse(p);
                if (VexStr_equalsC(use.name, "final")) {
                    isFinal = true;
                } else if (VexStr_equalsC(use.name, "intention")) {
                    hasIntention = true;
                }
            }
            if (VexParser_check(p, VEX_TOK_KW_ATOMIC) && VexParser_peekAt(p, 1u).kind != VEX_TOK_LT) {
                (discard) VexParser_advance(p);
                isAtomic = true;
            }
        }
        bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN) &&
                        VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN;
        bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                         (VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN ||
                          VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN);
        if (isVoidFn || isTypedFn) {
            VexToken startTok = VexParser_peek(p);
            VexStr fnRet;
            fnRet.data = nullptr;
            fnRet.len = 0u;
            if (isTypedFn) {
                VexToken rt = VexParser_advance(p);
                fnRet = VexParser_tokStr(rt);
                (discard) VexParser_match(p, VEX_TOK_KW_FN);
            } else {
                (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
            }
            (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function variable type");
            VexStr *pTypes = nullptr;
            VexStr *pNames = nullptr;
            bool *pSlices = nullptr;
            bytes pCount = 0u;
            bytes pCap = 0u;
            bool fnVariadic = false;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                do {
                    VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected function parameter type");
                    bool pSl = VexParser_parsePostfixBlock(p);
                    if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                        fnVariadic = true;
                        pSl = true;
                    }
                    VexStr pNm;
                    pNm.data = nullptr;
                    pNm.len = 0u;
                    if (VexParser_check(p, VEX_TOK_IDENT)) {
                        VexToken pn = VexParser_advance(p);
                        pNm = VexParser_tokStr(pn);
                    }
                    if (pCount == pCap) {
                        bytes next = pCap > 0u ? pCap * 2u : 4u;
                        pTypes = (VexStr*) VexCompilerArena_grow((*p).arena, pTypes, pCap * sizeof(VexStr), next * sizeof(VexStr));
                        pNames = (VexStr*) VexCompilerArena_grow((*p).arena, pNames, pCap * sizeof(VexStr), next * sizeof(VexStr));
                        pSlices = (bool*) VexCompilerArena_grow((*p).arena, pSlices, pCap * sizeof(bool), next * sizeof(bool));
                        pCap = next;
                    }
                    pTypes[pCount] = VexParser_tokStr(pt);
                    pNames[pCount] = pNm;
                    pSlices[pCount] = pSl;
                    pCount = pCount + 1u;
                } while (VexParser_match(p, VEX_TOK_COMMA));
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after function parameter types");
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected variable name");
            VexStmt *s = VexParser_allocStmt(p, VEX_STMT_VAR_DECL, startTok);
            (*s).as.varDecl.varName = VexParser_tokStr(nm);
            (*s).as.varDecl.isFinal = isFinal;
            (*s).as.varDecl.isAtomic = isAtomic;
            (*s).as.varDecl.hasIntention = hasIntention;
            (*s).as.varDecl.isFnVar = true;
            (*s).as.varDecl.fnVariadic = fnVariadic;
            (*s).as.varDecl.fnReturnType = fnRet;
            (*s).as.varDecl.fnParamTypes = pTypes;
            (*s).as.varDecl.fnParamNames = pNames;
            (*s).as.varDecl.fnParamSlices = pSlices;
            (*s).as.varDecl.fnParamCount = pCount;
            if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                if (VexParser_check(p, VEX_TOK_LBRACE) &&
                    VexParser_peekAt(p, 1u).kind != VEX_TOK_RBRACE) {
                    VexToken lb = VexParser_peek(p);
                    VexExpr *lam = VexParser_allocExpr(p, VEX_EXPR_LAMBDA, lb);
                    (*lam).as.lambda.lambdaId = (*p).nextLambdaId;
                    (*p).nextLambdaId = (*p).nextLambdaId + 1u;
                    (*lam).as.lambda.returnType = fnRet;
                    (*lam).as.lambda.paramCount = pCount;
                    if (pCount > 0u) {
                        (*lam).as.lambda.params = (VexParam*) VexCompilerArena_alloc(
                            (*p).arena, pCount * sizeof(VexParam));
                        for (bytes pi = 0u; pi < pCount; pi++) {
                            VexParam pr;
                            memset(&pr, 0, sizeof(VexParam));
                            pr.typeName = pTypes[pi];
                            pr.isSlice = pSlices[pi];
                            pr.line = lb.line;
                            if (pNames[pi].len > 0u) {
                                pr.name = pNames[pi];
                            } else {
                                char *syn = (char*) VexCompilerArena_alloc((*p).arena, 24u);
                                int slen = snprintf(syn, 24u, "_vex_p%zu", pi);
                                pr.name.data = syn;
                                pr.name.len = slen > 0 ? (bytes) slen : 0u;
                            }
                            (*lam).as.lambda.params[pi] = pr;
                        }
                    }
                    (*lam).as.lambda.body = VexParser_blockStmts(p, &(*lam).as.lambda.bodyCount);
                    (*s).as.varDecl.init = lam;
                } else {
                    (*s).as.varDecl.init = VexParser_expr(p);
                    if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA) {
                        VexExpr *lam = (*s).as.varDecl.init;
                        (*lam).as.lambda.returnType = fnRet;
                        for (bytes pi = 0u; pi < (*lam).as.lambda.paramCount && pi < pCount; pi++) {
                            if ((*lam).as.lambda.params[pi].typeName.len == 0u) {
                                (*lam).as.lambda.params[pi].typeName = pTypes[pi];
                                (*lam).as.lambda.params[pi].isSlice = pSlices[pi];
                            }
                        }
                    }
                }
            }
            (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after variable declaration");
            return s;
        }
        VexToken ty = VexParser_advance(p);
        VexStr arrayLen;
        arrayLen.data = nullptr;
        arrayLen.len = 0u;
        VexStr *gargs = nullptr;
        bytes gcount = 0u;
        (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
        isSlice = VexParser_parsePostfixBlock(p);
        VexToken nm = VexParser_advance(p);
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_VAR_DECL, ty);
        (*s).as.varDecl.typeName = VexParser_tokStr(ty);
        (*s).as.varDecl.genericArgs = gargs;
        (*s).as.varDecl.genericArgCount = gcount;
        (*s).as.varDecl.varName = VexParser_tokStr(nm);
        (*s).as.varDecl.arrayLen = arrayLen;
        (*s).as.varDecl.isSlice = isSlice;
        (*s).as.varDecl.isFinal = isFinal;
        (*s).as.varDecl.isAtomic = isAtomic;
        (*s).as.varDecl.hasIntention = hasIntention;
        if (VexParser_match(p, VEX_TOK_ASSIGN)) {
            (*s).as.varDecl.init = VexParser_expr(p);
            if ((*s).as.varDecl.init &&
                (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA &&
                (*(*s).as.varDecl.init).as.lambda.returnType.len == 0u &&
                (*s).as.varDecl.genericArgCount > 0u) {
                (*(*s).as.varDecl.init).as.lambda.returnType = (*s).as.varDecl.genericArgs[0];
            }
        }
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after variable declaration");
        return s;
    }

    VexExpr *lhs = VexParser_expr(p);
    if (VexParser_isAssignOp(VexParser_peek(p).kind)) {
        VexToken op = VexParser_advance(p);
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_ASSIGN, op);
        (*s).as.assign.target = lhs;
        (*s).as.assign.op = op.kind;
        (*s).as.assign.value = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after assignment");
        return s;
    }

    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_EXPR, t);
    (*s).as.exprStmt.expr = lhs;
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after expression");
    return s;
}

static VexStmt *VexParser_stmt(VexParser *p)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexToken t = VexParser_peek(p);
        VexParser_error(p, t, "maximum statement nesting depth exceeded");
        if (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
            (discard) VexParser_advance(p);
        }
        return VexParser_allocStmt(p, VEX_STMT_BREAK, t);
    }
    (*p).depth = (*p).depth + 1u;
    VexStmt *res = VexParser_stmtImpl(p);
    (*p).depth = (*p).depth - 1u;
    return res;
}

static fn VexParser_paramList(VexParser *p, VexMethod *m)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for parameter list");
    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexParam param;
            memset(&param, 0, sizeof(VexParam));
            param.line = VexParser_peek(p).line;
            if (VexParser_check(p, VEX_TOK_KW_SELF)) {
                VexToken skw = VexParser_advance(p);
                if ((*m).paramCount > 0u) {
                    fprintf(stderr, "%s:%u:%u: parse error [PARAM]: 'self' must be the first parameter\n",
                            (*p).filename, skw.line, skw.col);
                    (*p).hadError = true;
                }
                param.isSelf = true;
                param.name.data = "self";
                param.name.len = 4u;
                (*m).hasSelf = true;
            } else if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                param.isVariadic = true;
                (*m).isVariadic = true;
            } else {
                while (VexParser_check(p, VEX_TOK_KW_ATOMIC) ||
                       VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                    if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                        param.isAtomic = true;
                    }
                    if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                        VexToken at = VexParser_advance(p);
                        if (VexStr_equalsC(VexParser_tokStr(at), "#notnull")) {
                            param.isNotNull = true;
                        } else if (VexStr_equalsC(VexParser_tokStr(at), "#final")) {
                            param.isFinal = true;
                        } else if (VexStr_equalsC(VexParser_tokStr(at), "#handle")) {
                            param.isHandle = true;
                        }
                        if (VexParser_match(p, VEX_TOK_DOT)) {
                            (discard) VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name");
                        }
                        if (VexParser_match(p, VEX_TOK_LPAREN)) {
                            i32 d = 1;
                            while (d > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                                VexTokenKind k = VexParser_advance(p).kind;
                                if (k == VEX_TOK_LPAREN) { d = d + 1; }
                                else if (k == VEX_TOK_RPAREN) { d = d - 1; }
                            }
                        }
                    }
                }
                bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                                 (VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN ||
                                  VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN);
                bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);
                if (isTypedFn || isVoidFn) {
                    param.isFnParam = true;
                    if (isTypedFn) {
                        VexToken rt = VexParser_advance(p);
                        param.fnReturnType = VexParser_tokStr(rt);
                        (discard) VexParser_match(p, VEX_TOK_KW_FN);
                    } else {
                        (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
                    }
                    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function parameter type");
                    bytes fcap = 0u;
                    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                        do {
                            VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn param type");
                            if (VexParser_check(p, VEX_TOK_IDENT)) {
                                (discard) VexParser_advance(p);
                            }
                            if (param.fnParamCount == fcap) {
                                bytes next = fcap > 0u ? fcap * 2u : 4u;
                                param.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                    (*p).arena, param.fnParamTypes,
                                    fcap * sizeof(VexStr), next * sizeof(VexStr));
                                fcap = next;
                            }
                            param.fnParamTypes[param.fnParamCount] = VexParser_tokStr(pt);
                            param.fnParamCount = param.fnParamCount + 1u;
                        } while (VexParser_match(p, VEX_TOK_COMMA));
                    }
                    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after fn param types");
                    VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter name");
                    param.name = VexParser_tokStr(nm);
                } else {
                    VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter type");
                    param.typeName = VexParser_tokStr(ty);
                    (discard) VexParser_parseGenericArgs(p, &param.genericArgs, &param.genericArgCount);
                    param.isSlice = VexParser_parsePostfixBlock(p);
                    if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                        param.isVariadic = true;
                        (*m).isVariadic = true;
                        if (VexParser_check(p, VEX_TOK_IDENT)) {
                            VexToken nm = VexParser_advance(p);
                            param.name = VexParser_tokStr(nm);
                        }
                    } else {
                        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected parameter name");
                        param.name = VexParser_tokStr(nm);
                        if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                            param.isVariadic = true;
                            (*m).isVariadic = true;
                        }
                    }
                }
            }
            if ((*m).paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                (*m).params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena,
                    (*m).params,
                    cap * sizeof(VexParam),
                    next * sizeof(VexParam));
                cap = next;
            }
            (*m).params[(*m).paramCount] = param;
            (*m).paramCount = (*m).paramCount + 1u;
            if (param.isVariadic && VexParser_check(p, VEX_TOK_COMMA)) {
                VexParser_error(p, VexParser_peek(p), "[VARARGS]: variadic '...' parameter must be the last parameter");
            }
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after parameter list");
}

static fn VexParser_enumFieldDecl(VexParser *p, VexFile *f, VexToken kw)
{
    VexEnumDecl *ed = nullptr;
    for (bytes i = 0u; i < (*f).enumCount; i++) {
        if (VexStr_equals((*f).enums[i].name, (*f).className)) {
            ed = &(*f).enums[i];
            break;
        }
    }
    if (!ed) {
        VexEnumDecl fresh;
        memset(&fresh, 0, sizeof(VexEnumDecl));
        fresh.name = (*f).className;
        fresh.line = kw.line;
        (*f).enums = (VexEnumDecl*) VexCompilerArena_grow(
            (*p).arena, (*f).enums,
            (*f).enumCount * sizeof(VexEnumDecl),
            ((*f).enumCount + 1u) * sizeof(VexEnumDecl));
        (*f).enums[(*f).enumCount] = fresh;
        ed = &(*f).enums[(*f).enumCount];
        (*f).enumCount = (*f).enumCount + 1u;
    }
    do {
        VexToken v = VexParser_expect(p, VEX_TOK_IDENT, "expected Enum variant name");
        bytes n = (*ed).variantCount;
        (*ed).variants = (VexStr*) VexCompilerArena_grow(
            (*p).arena, (*ed).variants,
            n * sizeof(VexStr), (n + 1u) * sizeof(VexStr));
        (*ed).variantValues = (i64*) VexCompilerArena_grow(
            (*p).arena, (*ed).variantValues,
            n * sizeof(i64), (n + 1u) * sizeof(i64));
        (*ed).hasVariantValue = (bool*) VexCompilerArena_grow(
            (*p).arena, (*ed).hasVariantValue,
            n * sizeof(bool), (n + 1u) * sizeof(bool));
        (*ed).variants[n] = VexParser_tokStr(v);
        (*ed).variantValues[n] = 0;
        (*ed).hasVariantValue[n] = false;
        if (VexParser_check(p, VEX_TOK_ASSIGN)) {
            VexToken eqTok = VexParser_advance(p);
            VexParser_error(p, eqTok, "[ENUM]: explicit '= value' on enum variant is forbidden; enum variants have automatic unique 4-byte IDs");
            (discard) VexParser_match(p, VEX_TOK_MINUS);
            if (VexParser_check(p, VEX_TOK_INT)) {
                (discard) VexParser_advance(p);
            }
        }
        (*ed).variantCount = n + 1u;
    } while (VexParser_match(p, VEX_TOK_COMMA));
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after enum declaration");
}

static fn VexParser_annotationFieldDecl(VexParser *p, VexFile *f, bool isInternal, bool isPrivate)
{
    VexToken nm = VexParser_advance(p);
    VexStr raw = VexParser_tokStr(nm);
    if (raw.len > 1u && raw.data[0] == '#') {
        raw.data = raw.data + 1;
        raw.len = raw.len - 1u;
    }
    VexAnnotationItem item;
    memset(&item, 0, sizeof(VexAnnotationItem));
    item.name = raw;
    item.isInternal = isInternal;
    item.isPrivate = isPrivate;
    item.line = nm.line;

    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after Annotation name");
    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected Annotation param type");
            bool isVar = VexParser_match(p, VEX_TOK_ELLIPSIS);
            VexToken pn = VexParser_expect(p, VEX_TOK_IDENT, "expected Annotation param name");
            VexParam pr;
            memset(&pr, 0, sizeof(VexParam));
            pr.typeName = VexParser_tokStr(ty);
            pr.name = VexParser_tokStr(pn);
            pr.isVariadic = isVar;
            pr.isSlice = isVar;
            pr.line = ty.line;
            if (item.paramCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 4u;
                item.params = (VexParam*) VexCompilerArena_grow(
                    (*p).arena, item.params,
                    cap * sizeof(VexParam), next * sizeof(VexParam));
                cap = next;
            }
            item.params[item.paramCount] = pr;
            item.paramCount = item.paramCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after Annotation params");
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after Annotation declaration");

    (*f).annotations = (VexAnnotationItem*) VexCompilerArena_grow(
        (*p).arena, (*f).annotations,
        (*f).annotationCount * sizeof(VexAnnotationItem),
        ((*f).annotationCount + 1u) * sizeof(VexAnnotationItem));
    (*f).annotations[(*f).annotationCount] = item;
    (*f).annotationCount = (*f).annotationCount + 1u;
}

static fn VexParser_fieldBlock(VexParser *p, VexFile *f);

static fn VexParser_structBlock(VexParser *p, VexFile *f)
{
    VexToken skw = VexParser_expect(p, VEX_TOK_KW_STRUCT, "expected 'struct'");
    if ((*f).hasExplicitStruct) {
        fprintf(stderr, "%s:%u:%u: parse error [STRUCT]: duplicate struct {} block in class '%.*s'\n",
                (*p).filename, skw.line, skw.col,
                (i32) (*f).className.len, (*f).className.data);
        (*p).hadError = true;
    }
    (*f).hasExplicitStruct = true;
    if (VexParser_match(p, VEX_TOK_LT)) {
        bool recordParams = (*f).genericParamCount == 0u;
        bytes gcap = 0u;
        if (!VexParser_check(p, VEX_TOK_GT)) {
            do {
                bool gpIsHandle = false;
                while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                    VexToken at = VexParser_advance(p);
                    if (VexStr_equalsC(VexParser_tokStr(at), "#handle")) {
                        gpIsHandle = true;
                    } else {
                        fprintf(stderr, "%s:%u:%u: parse error [PARSE]: unsupported annotation '%.*s' on generic type parameter (only '#handle' is allowed)\n",
                                (*p).filename, at.line, at.col, (i32) at.len, at.start);
                        (*p).hadError = true;
                    }
                }
                VexToken gp = VexParser_expect(p, VEX_TOK_IDENT, "expected generic type parameter");
                bool isPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                if (recordParams) {
                    if ((*f).genericParamCount == gcap) {
                        bytes next = gcap > 0u ? gcap * 2u : 4u;
                        (*f).genericParams = (VexStr*) VexCompilerArena_grow(
                            (*p).arena, (*f).genericParams,
                            gcap * sizeof(VexStr), next * sizeof(VexStr));
                        (*f).genericParamIsHandle = (bool*) VexCompilerArena_grow(
                            (*p).arena, (*f).genericParamIsHandle,
                            gcap * sizeof(bool), next * sizeof(bool));
                        gcap = next;
                    }
                    (*f).genericParams[(*f).genericParamCount] = VexParser_tokStr(gp);
                    (*f).genericParamIsHandle[(*f).genericParamCount] = gpIsHandle;
                    (*f).genericParamCount = (*f).genericParamCount + 1u;
                }
                if (isPack) {
                    (*f).hasVariadicGeneric = true;
                    break;
                }
            } while (VexParser_match(p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(p, VEX_TOK_GT, "expected '>' after generic type parameters");
    }
    VexParser_fieldBlock(p, f);
}

static fn VexParser_fieldBlock(VexParser *p, VexFile *f)
{
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after 'struct'");
    (*f).hasStruct = true;
    if ((*f).parentName.len > 0u) {
        (*f).inheritsStruct = true;
    }

    bytes fieldCap = (*f).fieldCount;
    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        bytes startPos = (*p).pos;
        bool errBefore = (*p).hadError;
        VexField fld;
        memset(&fld, 0, sizeof(VexField));
        fld.line = VexParser_peek(p).line;
        fld.isPublic = true;
        while (VexParser_check(p, VEX_TOK_KW_PRIVATE) ||
               VexParser_check(p, VEX_TOK_KW_INTERNAL) ||
               VexParser_check(p, VEX_TOK_DIR_ANNOTATION) ||
               (VexParser_check(p, VEX_TOK_KW_ATOMIC) && VexParser_peekAt(p, 1u).kind != VEX_TOK_LT)) {
            if (VexParser_match(p, VEX_TOK_KW_PRIVATE)) { fld.isPrivate = true; fld.isPublic = false; }
            if (VexParser_match(p, VEX_TOK_KW_INTERNAL)) { fld.isInternal = true; fld.isPublic = false; }
            if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                VexToken at = VexParser_advance(p);
                if (VexStr_equalsC(VexParser_tokStr(at), "#final")) { fld.isFinal = true; }
                else if (VexStr_equalsC(VexParser_tokStr(at), "#notnull")) { fld.isNotNull = true; }
            }
            if (VexParser_check(p, VEX_TOK_KW_ATOMIC) && VexParser_peekAt(p, 1u).kind != VEX_TOK_LT) {
                (discard) VexParser_advance(p);
                fld.isAtomic = true;
            }
        }

        bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                         (VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN ||
                          VexParser_peekAt(p, 1u).kind == VEX_TOK_LPAREN);
        bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);

        if (isTypedFn || isVoidFn) {
            fld.isFnField = true;
            if (isTypedFn) {
                VexToken rt = VexParser_advance(p);
                fld.fnReturnType = VexParser_tokStr(rt);
                (discard) VexParser_match(p, VEX_TOK_KW_FN);
            } else {
                (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
            }
            (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for function field type");
            bytes cap = 0u;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                    fld.fnVariadic = true;
                } else {
                    do {
                        VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn parameter type");
                        bool pSl = VexParser_parsePostfixBlock(p);
                        bool pPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                        if (VexParser_check(p, VEX_TOK_IDENT)) {
                            (discard) VexParser_advance(p);
                        }
                        if (fld.fnParamCount == cap) {
                            bytes next = cap > 0u ? cap * 2u : 4u;
                            fld.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                (*p).arena, fld.fnParamTypes,
                                cap * sizeof(VexStr), next * sizeof(VexStr));
                            fld.fnParamSlices = (bool*) VexCompilerArena_grow(
                                (*p).arena, fld.fnParamSlices,
                                cap * sizeof(bool), next * sizeof(bool));
                            cap = next;
                        }
                        fld.fnParamTypes[fld.fnParamCount] = VexParser_tokStr(pt);
                        fld.fnParamSlices[fld.fnParamCount] = pSl;
                        fld.fnParamCount = fld.fnParamCount + 1u;
                        if (pPack) {
                            fld.fnParamIsPack = true;
                            break;
                        }
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after fn parameter types");
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        } else {
            VexToken ty = VexParser_check(p, VEX_TOK_KW_ATOMIC)
                              ? VexParser_advance(p)
                              : VexParser_expect(p, VEX_TOK_IDENT, "expected field type");
            fld.typeName = VexParser_tokStr(ty);
            (discard) VexParser_parseGenericArgs(p, &fld.genericArgs, &fld.genericArgCount);
            fld.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        }

        if ((*p).pos == startPos || (!errBefore && (*p).hadError)) {
            while (!VexParser_check(p, VEX_TOK_COMMA) &&
                   !VexParser_check(p, VEX_TOK_SEMI) &&
                   !VexParser_check(p, VEX_TOK_RBRACE) &&
                   !VexParser_check(p, VEX_TOK_EOF)) {
                (discard) VexParser_advance(p);
            }
            if (!VexParser_match(p, VEX_TOK_COMMA)) {
                (discard) VexParser_match(p, VEX_TOK_SEMI);
            }
            if ((*p).pos == startPos &&
                !VexParser_check(p, VEX_TOK_RBRACE) &&
                !VexParser_check(p, VEX_TOK_EOF)) {
                (discard) VexParser_advance(p);
            }
            continue;
        }

        if ((*f).fieldCount == fieldCap) {
            bytes next = fieldCap > 0u ? fieldCap * 2u : 8u;
            (*f).fields = (VexField*) VexCompilerArena_grow(
                (*p).arena, (*f).fields,
                fieldCap * sizeof(VexField),
                next * sizeof(VexField));
            fieldCap = next;
        }
        (*f).fields[(*f).fieldCount] = fld;
        (*f).fieldCount = (*f).fieldCount + 1u;

        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            (discard) VexParser_match(p, VEX_TOK_SEMI);
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after struct");
    (discard) VexParser_match(p, VEX_TOK_SEMI);
}

static fn VexParser_pushMethod(VexParser *p, VexFile *f, VexMethod m);



static bool VexParser_isSafeExternHeader(VexStr h)
{
    if (h.len == 0u || h.data[0] == '/') {
        return false;
    }
    bytes segLen = 0u;
    bytes dotCount = 0u;
    for (bytes i = 0u; i < h.len; i++) {
        char c = h.data[i];
        if (c == '/') {
            if (segLen == 2u && dotCount == 2u) {
                return false;
            }
            segLen = 0u;
            dotCount = 0u;
            continue;
        }
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.') {
            dotCount = dotCount + 1u;
        }
        segLen = segLen + 1u;
    }
    if (segLen == 2u && dotCount == 2u) {
        return false;
    }
    return true;
}

static fn VexParser_externBlock(VexParser *p, VexFile *f)
{
    VexToken kw = VexParser_expect(p, VEX_TOK_KW_EXTERN, "expected 'extern'");
    VexExternBlock eb;
    memset(&eb, 0, sizeof(VexExternBlock));
    eb.line = kw.line;
    if (VexParser_check(p, VEX_TOK_STRING)) {
        VexToken hdrTok = VexParser_advance(p);
        eb.header = VexParser_stripQuotes(hdrTok);
        if (!VexParser_isSafeExternHeader(eb.header)) {
            VexParser_error(p, hdrTok, "[FFI-001]: invalid extern header path");
            eb.header.data = nullptr;
            eb.header.len = 0u;
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after extern");

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        VexExternFn ef;
        memset(&ef, 0, sizeof(VexExternFn));
        ef.line = VexParser_peek(p).line;
        if (VexParser_match(p, VEX_TOK_KW_FN)) {
            ef.returnType.data = nullptr;
            ef.returnType.len = 0u;
        } else {
            VexToken rt = VexParser_expect(p, VEX_TOK_IDENT, "expected extern return type or 'fn'");
            ef.returnType = VexParser_tokStr(rt);
            ef.returnIsSlice = VexParser_parsePostfixBlock(p);
            (discard) VexParser_match(p, VEX_TOK_KW_FN);
        }
        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected extern function name");
        ef.name = VexParser_tokStr(nm);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' in extern declaration");
        if (!VexParser_check(p, VEX_TOK_RPAREN)) {
            ef.hasParams = true;
            i32 pdepth = 1;
            while (pdepth > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                if (VexParser_check(p, VEX_TOK_LPAREN)) {
                    pdepth = pdepth + 1;
                    (discard) VexParser_advance(p);
                } else if (VexParser_check(p, VEX_TOK_RPAREN)) {
                    pdepth = pdepth - 1;
                    if (pdepth == 0) {
                        break;
                    }
                    (discard) VexParser_advance(p);
                } else {
                    (discard) VexParser_advance(p);
                }
            }
        }
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' in extern declaration");
        if (!VexParser_match(p, VEX_TOK_SEMI)) {
            (discard) VexParser_match(p, VEX_TOK_COMMA);
        }

        eb.fns = (VexExternFn*) VexCompilerArena_grow(
            (*p).arena, eb.fns,
            eb.fnCount * sizeof(VexExternFn),
            (eb.fnCount + 1u) * sizeof(VexExternFn));
        eb.fns[eb.fnCount] = ef;
        eb.fnCount = eb.fnCount + 1u;
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after extern block");
    (discard) VexParser_match(p, VEX_TOK_SEMI);

    (*f).externs = (VexExternBlock*) VexCompilerArena_grow(
        (*p).arena, (*f).externs,
        (*f).externCount * sizeof(VexExternBlock),
        ((*f).externCount + 1u) * sizeof(VexExternBlock));
    (*f).externs[(*f).externCount] = eb;
    (*f).externCount = (*f).externCount + 1u;
}

static VexAnnotUse VexParser_parseAnnotationUse(VexParser *p)
{
    VexToken tok = VexParser_advance(p);
    VexAnnotUse use;
    memset(&use, 0, sizeof(VexAnnotUse));
    use.line = tok.line;
    VexStr raw = VexParser_tokStr(tok);
    if (raw.len > 1u && raw.data[0] == '#') {
        raw.data = raw.data + 1;
        raw.len = raw.len - 1u;
    }
    if (VexParser_match(p, VEX_TOK_DOT)) {
        VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected annotation name after '.'");
        use.owner = raw;
        use.name = VexParser_tokStr(nm);
    } else {
        use.name = raw;
    }
    if (VexParser_match(p, VEX_TOK_LPAREN)) {
        i32 depth = 1;
        while (depth > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
            VexTokenKind k = VexParser_advance(p).kind;
            if (k == VEX_TOK_LPAREN) {
                depth = depth + 1;
            } else if (k == VEX_TOK_RPAREN) {
                depth = depth - 1;
            }
        }
    }
    return use;
}

static fn VexParser_pushAnnot(VexCompilerArena *arena, VexAnnotUse **arr, bytes *count, VexAnnotUse use)
{
    *arr = (VexAnnotUse*) VexCompilerArena_grow(
        arena, *arr,
        (*count) * sizeof(VexAnnotUse),
        ((*count) + 1u) * sizeof(VexAnnotUse));
    (*arr)[*count] = use;
    *count = (*count) + 1u;
}

static fn VexParser_pushMethod(VexParser *p, VexFile *f, VexMethod m)
{
    (*f).methods = (VexMethod*) VexCompilerArena_grow(
        (*p).arena, (*f).methods,
        (*f).methodCount * sizeof(VexMethod),
        ((*f).methodCount + 1u) * sizeof(VexMethod));
    (*f).methods[(*f).methodCount] = m;
    (*f).methodCount = (*f).methodCount + 1u;
}

static fn VexParser_parseClassBody(VexParser *p, VexFile *rootFile, VexFile *out)
{
    if ((*p).depth >= VEX_MAX_PARSE_DEPTH) {
        VexParser_error(p, VexParser_peek(p), "maximum class nesting depth exceeded");
        return;
    }
    (*p).depth = (*p).depth + 1u;
    VexCompilerArena *arena = (*p).arena;
    string filename = (*p).filename;

    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' to open class body");

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "enum") &&
            VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT &&
            VexParser_peekAt(p, 2u).kind != VEX_TOK_LPAREN) {
            VexToken ekw = VexParser_advance(p);
            VexParser_enumFieldDecl(p, out, ekw);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "Annotation") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_ANNOTATION ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_OVERRIDE)) {
            (discard) VexParser_advance(p);
            VexParser_annotationFieldDecl(p, out, false, false);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_KW_STRUCT)) {
            VexParser_structBlock(p, out);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_KW_EXTERN)) {
            VexParser_externBlock(p, out);
            continue;
        }
        if (VexParser_check(p, VEX_TOK_KW_DECONSTRUCT)) {
            VexToken kw = VexParser_advance(p);
            fprintf(stderr,
                    "%s:%u:%u: parse error [LIFE-004]: custom deconstruct(self) declarations are forbidden; "
                    "use universal deconstruct(obj) and declare close(self) for OS handles\n",
                    filename, kw.line, kw.col);
            (*p).hadError = true;
            VexMethod dummy;
            memset(&dummy, 0, sizeof(VexMethod));
            VexParser_paramList(p, &dummy);
            (discard) VexParser_blockStmts(p, &dummy.bodyCount);
            continue;
        }

        bool isPrimBlock = false;
        if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "#primitive") &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_DIR_ANNOTATION &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_DIR_OVERRIDE &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_CLASS &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_ABSTRACT &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_PRIVATE &&
            VexParser_peekAt(p, 1u).kind != VEX_TOK_KW_INTERNAL) {
            bytes la = 2u;
            if (VexParser_peekAt(p, la).kind == VEX_TOK_LT) {
                i32 gd = 1;
                la = la + 1u;
                while (gd > 0 && VexParser_peekAt(p, la).kind != VEX_TOK_EOF) {
                    if (VexParser_peekAt(p, la).kind == VEX_TOK_LT) {
                        gd = gd + 1;
                    } else if (VexParser_peekAt(p, la).kind == VEX_TOK_GT) {
                        gd = gd - 1;
                    }
                    la = la + 1u;
                }
            }
            if (VexParser_peekAt(p, la).kind == VEX_TOK_LBRACKET &&
                VexParser_peekAt(p, la + 1u).kind == VEX_TOK_RBRACKET) {
                la = la + 2u;
            }
            bool looksLikeMethod = (VexParser_peekAt(p, la).kind == VEX_TOK_IDENT &&
                                    VexParser_peekAt(p, la + 1u).kind == VEX_TOK_LPAREN);
            if (!looksLikeMethod) {
                isPrimBlock = true;
            }
        }
        if (isPrimBlock) {
            (discard) VexParser_advance(p);
            VexToken aliasTok = VexParser_advance(p);
            if (VexParser_match(p, VEX_TOK_LT)) {
                i32 gd = 1;
                while (gd > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
                    if (VexParser_match(p, VEX_TOK_LT)) {
                        gd = gd + 1;
                    } else if (VexParser_match(p, VEX_TOK_GT)) {
                        gd = gd - 1;
                    } else {
                        (discard) VexParser_advance(p);
                    }
                }
            }
            if (VexParser_check(p, VEX_TOK_LBRACE)) {
                bytes beforeFields = (*out).fieldCount;
                VexParser_fieldBlock(p, out);
                (*out).primitiveFieldCount = (*out).fieldCount - beforeFields;
            } else {
                (discard) VexParser_match(p, VEX_TOK_SEMI);
            }
            VexStr aliasStr = VexParser_tokStr(aliasTok);
            (*out).primitiveDecls = (VexStr*) VexCompilerArena_grow(
                arena, (*out).primitiveDecls,
                (*out).primitiveDeclCount * sizeof(VexStr),
                ((*out).primitiveDeclCount + 1u) * sizeof(VexStr));
            (*out).primitiveDecls[(*out).primitiveDeclCount] = aliasStr;
            (*out).primitiveDeclCount = (*out).primitiveDeclCount + 1u;
            if ((*out).primitiveDeclCount == 1u) {
                (*out).isPrimitive = true;
                (*out).primitiveAlias = aliasStr;
            } else {
                (*out).isPrimitive = false;
                (*out).primitiveAlias.data = nullptr;
                (*out).primitiveAlias.len = 0u;
            }
            continue;
        }

        bool isOverride = false;
        bool isIntrinsic = false;
        bool isGetter = false;
        bool isSetter = false;
        bool isInline = false;
        bool isPrivate = false;
        bool isInternal = false;
        bool isAbstract = false;
        bool isFinal = false;
        bool isAtomic = false;
        bool isHotcode = false;
        bool isDiscrete = false;
        bool isNotNull = false;
        bool isPrimitive = false;
        VexAnnotUse *mAnnots = nullptr;
        bytes mAnnotCount = 0u;

        while (VexParser_check(p, VEX_TOK_DIR_OVERRIDE) ||
               VexParser_check(p, VEX_TOK_DIR_ANNOTATION) ||
               VexParser_check(p, VEX_TOK_KW_PRIVATE) ||
               VexParser_check(p, VEX_TOK_KW_INTERNAL) ||
               VexParser_check(p, VEX_TOK_KW_ABSTRACT) ||
               VexParser_check(p, VEX_TOK_KW_ATOMIC)) {
            if (VexParser_match(p, VEX_TOK_DIR_OVERRIDE)) {
                isOverride = true;
            } else if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                VexAnnotUse use = VexParser_parseAnnotationUse(p);
                VexParser_pushAnnot(arena, &mAnnots, &mAnnotCount, use);
                if (VexStr_equalsC(use.name, "hotcode")) {
                    isHotcode = true;
                } else if (VexStr_equalsC(use.name, "discrete")) {
                    isDiscrete = true;
                } else if (VexStr_equalsC(use.name, "notnull")) {
                    isNotNull = true;
                } else if (VexStr_equalsC(use.name, "final") || VexStr_equalsC(use.name, "sealed")) {
                    isFinal = true;
                } else if (VexStr_equalsC(use.name, "intrinsic")) {
                    isIntrinsic = true;
                } else if (VexStr_equalsC(use.name, "getter")) {
                    isGetter = true;
                } else if (VexStr_equalsC(use.name, "setter")) {
                    isSetter = true;
                } else if (VexStr_equalsC(use.name, "inline")) {
                    isInline = true;
                } else if (VexStr_equalsC(use.name, "primitive")) {
                    isPrimitive = true;
                }
            } else if (VexParser_match(p, VEX_TOK_KW_PRIVATE)) {
                isPrivate = true;
            } else if (VexParser_match(p, VEX_TOK_KW_INTERNAL)) {
                isInternal = true;
            } else if (VexParser_match(p, VEX_TOK_KW_ABSTRACT)) {
                isAbstract = true;
            } else if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                isAtomic = true;
            }
        }

        if (VexParser_check(p, VEX_TOK_IDENT) &&
            VexStr_equalsC(VexParser_tokStr(VexParser_peek(p)), "Annotation") &&
            (VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_ANNOTATION ||
             VexParser_peekAt(p, 1u).kind == VEX_TOK_DIR_OVERRIDE)) {
            (discard) VexParser_advance(p);
            VexParser_annotationFieldDecl(p, out, isInternal, isPrivate);
            continue;
        }

        if (VexParser_check(p, VEX_TOK_KW_CONSTRUCT)) {
            VexToken kw = VexParser_advance(p);
            if (isAbstract || isOverride || isFinal || isAtomic || isIntrinsic ||
                isGetter || isSetter || isNotNull || isPrimitive) {
                fprintf(stderr, "%s:%u:%u: parse error [CTOR]: invalid modifier or annotation on construct\n",
                        filename, kw.line, kw.col);
                (*p).hadError = true;
            }
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.name = VexParser_tokStr(kw);
            m.isConstruct = true;
            m.isPrivate = isPrivate;
            m.isInternal = isInternal;
            m.isInline = isInline;
            m.isHotcode = isHotcode;
            m.isDiscrete = isDiscrete;
            m.annots = mAnnots;
            m.annotCount = mAnnotCount;
            m.line = kw.line;
            VexParser_paramList(p, &m);
            if (VexParser_match(p, VEX_TOK_SEMI)) {
                m.body = nullptr;
                m.bodyCount = 0u;
            } else {
                m.body = VexParser_blockStmts(p, &m.bodyCount);
            }
            VexParser_pushMethod(p, out, m);
            continue;
        }

        if (VexParser_match(p, VEX_TOK_KW_CLASS)) {
            VexFile nested;
            memset(&nested, 0, sizeof(VexFile));
            nested.filename = (*rootFile).filename;
            nested.source = (*rootFile).source;
            nested.packageName = (*rootFile).packageName;
            nested.imports = (*rootFile).imports;
            nested.importCount = (*rootFile).importCount;
            nested.outerClassName = (*out).className;
            nested.isPrivate = isPrivate;
            nested.isInternal = isInternal;
            nested.isAbstract = isAbstract;
            nested.isFinal = isFinal;
            nested.isHotcode = isHotcode;
            nested.isDiscrete = isDiscrete;
            nested.isPrimitive = isPrimitive;
            nested.annots = mAnnots;
            nested.annotCount = mAnnotCount;
            VexToken nname = VexParser_expect(p, VEX_TOK_IDENT, "expected nested class name");
            nested.className = VexParser_tokStr(nname);
            if (VexParser_match(p, VEX_TOK_LT)) {
                bytes gcap = 0u;
                if (!VexParser_check(p, VEX_TOK_GT)) {
                    do {
                        bool gpIsHandle = false;
                        while (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                            VexToken at = VexParser_advance(p);
                            if (VexStr_equalsC(VexParser_tokStr(at), "#handle")) {
                                gpIsHandle = true;
                            } else {
                                fprintf(stderr, "%s:%u:%u: parse error [PARSE]: unsupported annotation '%.*s' on generic type parameter (only '#handle' is allowed)\n",
                                        (*p).filename, at.line, at.col, (i32) at.len, at.start);
                                (*p).hadError = true;
                            }
                        }
                        VexToken gp = VexParser_expect(p, VEX_TOK_IDENT, "expected generic type parameter");
                        bool isPack = VexParser_match(p, VEX_TOK_ELLIPSIS);
                        if (nested.genericParamCount == gcap) {
                            bytes next = gcap > 0u ? gcap * 2u : 4u;
                            nested.genericParams = (VexStr*) VexCompilerArena_grow(
                                arena, nested.genericParams,
                                gcap * sizeof(VexStr), next * sizeof(VexStr));
                            nested.genericParamIsHandle = (bool*) VexCompilerArena_grow(
                                arena, nested.genericParamIsHandle,
                                gcap * sizeof(bool), next * sizeof(bool));
                            gcap = next;
                        }
                        nested.genericParams[nested.genericParamCount] = VexParser_tokStr(gp);
                        nested.genericParamIsHandle[nested.genericParamCount] = gpIsHandle;
                        nested.genericParamCount = nested.genericParamCount + 1u;
                        if (isPack) {
                            nested.hasVariadicGeneric = true;
                            break;
                        }
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
                (discard) VexParser_expect(p, VEX_TOK_GT, "expected '>' after generic type parameters");
            }
            if (VexParser_match(p, VEX_TOK_COLON)) {
                VexToken npname = VexParser_expect(p, VEX_TOK_IDENT, "expected parent class name after ':'");
                nested.parentName = VexParser_tokStr(npname);
                VexStr *pgArgs = nullptr;
                bytes pgCount = 0u;
                (discard) VexParser_parseGenericArgs(p, &pgArgs, &pgCount);
            }
            VexParser_parseClassBody(p, rootFile, &nested);
            (*rootFile).nestedClasses = (VexFile*) VexCompilerArena_grow(
                arena, (*rootFile).nestedClasses,
                (*rootFile).nestedClassCount * sizeof(VexFile),
                ((*rootFile).nestedClassCount + 1u) * sizeof(VexFile));
            (*rootFile).nestedClasses[(*rootFile).nestedClassCount] = nested;
            (*rootFile).nestedClassCount = (*rootFile).nestedClassCount + 1u;
            continue;
        }

        if (VexParser_match(p, VEX_TOK_KW_FN)) {
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected function name after 'fn'");
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.name = VexParser_tokStr(nm);
            m.isPrivate = isPrivate;
            m.isInternal = isInternal;
            m.isAbstract = isAbstract;
            m.isFinal = isFinal;
            m.isOverride = isOverride;
            m.isIntrinsic = isIntrinsic;
            m.isPrimitive = isPrimitive;
            m.isGetter = isGetter;
            m.isSetter = isSetter;
            m.isInline = isInline;
            m.isHotcode = isHotcode;
            m.isDiscrete = isDiscrete;
            m.isNotNull = isNotNull;
            m.annots = mAnnots;
            m.annotCount = mAnnotCount;
            m.line = nm.line;
            VexParser_paramList(p, &m);
            if (isIntrinsic) {
                if (VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    VexParser_error(p, VexParser_peek(p), "[INTRINSIC]: #intrinsic method must be bodyless and end with ';'");
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
            } else if (isAbstract && VexParser_match(p, VEX_TOK_SEMI)) {
                m.body = nullptr;
                m.bodyCount = 0u;
            } else if (VexParser_check(p, VEX_TOK_SEMI)) {
                VexParser_error(p, VexParser_advance(p), "[INTRINSIC]: bodyless method requires #intrinsic or abstract");
                m.body = nullptr;
                m.bodyCount = 0u;
            } else {
                m.body = VexParser_blockStmts(p, &m.bodyCount);
            }
            VexParser_pushMethod(p, out, m);
            continue;
        }

        if (VexParser_check(p, VEX_TOK_IDENT)) {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected type name");
            VexStr arrayLen;
            arrayLen.data = nullptr;
            arrayLen.len = 0u;
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            (discard) VexParser_parseGenericArgs(p, &gargs, &gcount);
            bool retIsSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected member name");
            if (VexParser_check(p, VEX_TOK_LPAREN)) {
                VexMethod m;
                memset(&m, 0, sizeof(VexMethod));
                m.returnType = VexParser_tokStr(ty);
                m.returnGenericArgs = gargs;
                m.returnGenericArgCount = gcount;
                m.returnIsSlice = retIsSlice;
                m.name = VexParser_tokStr(nm);
                m.isPrivate = isPrivate;
                m.isInternal = isInternal;
                m.isAbstract = isAbstract;
                m.isFinal = isFinal;
                m.isOverride = isOverride;
                m.isIntrinsic = isIntrinsic;
                m.isPrimitive = isPrimitive;
                m.isGetter = isGetter;
                m.isSetter = isSetter;
                m.isInline = isInline;
                m.isHotcode = isHotcode;
                m.isDiscrete = isDiscrete;
                m.isNotNull = isNotNull;
                m.annots = mAnnots;
                m.annotCount = mAnnotCount;
                m.line = ty.line;
                VexParser_paramList(p, &m);
                if (isIntrinsic) {
                    if (VexParser_match(p, VEX_TOK_SEMI)) {
                        m.body = nullptr;
                        m.bodyCount = 0u;
                    } else {
                        VexParser_error(p, VexParser_peek(p), "[INTRINSIC]: #intrinsic method must be bodyless and end with ';'");
                        m.body = VexParser_blockStmts(p, &m.bodyCount);
                    }
                } else if (isAbstract && VexParser_match(p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else if (VexParser_check(p, VEX_TOK_SEMI)) {
                    VexParser_error(p, VexParser_advance(p), "[INTRINSIC]: bodyless method requires #intrinsic or abstract");
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    m.body = VexParser_blockStmts(p, &m.bodyCount);
                }
                VexParser_pushMethod(p, out, m);
            } else {
                VexModuleVar mv;
                memset(&mv, 0, sizeof(VexModuleVar));
                mv.typeName = VexParser_tokStr(ty);
                mv.genericArgs = gargs;
                mv.genericArgCount = gcount;
                mv.name = VexParser_tokStr(nm);
                mv.arrayLen = arrayLen;
                mv.isSlice = retIsSlice;
                mv.isFinal = isFinal;
                mv.isAtomic = isAtomic;
                mv.isIntrinsic = isIntrinsic;
                mv.line = ty.line;
                if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                    mv.init = VexParser_expr(p);
                }
                (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after module variable");
                (*out).modVars = (VexModuleVar*) VexCompilerArena_grow(
                    arena, (*out).modVars,
                    (*out).modVarCount * sizeof(VexModuleVar),
                    ((*out).modVarCount + 1u) * sizeof(VexModuleVar));
                (*out).modVars[(*out).modVarCount] = mv;
                (*out).modVarCount = (*out).modVarCount + 1u;
            }
            continue;
        }

        VexParser_error(p, VexParser_peek(p), "unexpected token in class body");
        (discard) VexParser_advance(p);
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' to close class");
    (*p).depth = (*p).depth - 1u;
}

/**
 * Parses a lexed token stream into a VexFile AST (including nested classes).
 * @param arena    compiler arena
 * @param tokens   token list from vex_lex_all
 * @param filename source filename for diagnostics
 * @param source   raw source buffer
 * @param out      receives populated VexFile AST
 * @return true when parsing succeeded without syntax errors
 */
bool vex_parse_file(VexCompilerArena *arena, readonly VexTokenList *tokens,
                    string filename, string source, VexFile *out)
{
    memset(out, 0, sizeof(VexFile));
    (*out).filename = filename;
    (*out).source = source;

    VexParser p;
    p.arena = arena;
    p.tokens = (*tokens).items;
    p.count = (*tokens).count;
    p.pos = 0u;
    p.depth = 0u;
    p.nextLambdaId = 1u;
    p.filename = filename;
    p.hadError = false;

    while (VexParser_check(&p, VEX_TOK_DIR_PACKAGE) ||
           VexParser_check(&p, VEX_TOK_DIR_IMPORT) ||
           VexParser_check(&p, VEX_TOK_DIR_ANNOTATION)) {
        if (VexParser_match(&p, VEX_TOK_DIR_PACKAGE)) {
            (*out).packageName = VexParser_dottedPath(&p, nullptr);
            (discard) VexParser_match(&p, VEX_TOK_SEMI);
        } else if (VexParser_match(&p, VEX_TOK_DIR_IMPORT)) {
            VexImport imp;
            memset(&imp, 0, sizeof(VexImport));
            imp.line = VexParser_peek(&p).line;
            imp.path = VexParser_dottedPath(&p, &imp.className);
            while (VexParser_match(&p, VEX_TOK_COLON_COLON)) {
                VexToken nseg = VexParser_expect(&p, VEX_TOK_IDENT, "expected nested class name after '::'");
                imp.className = VexParser_tokStr(nseg);
            }
            (discard) VexParser_match(&p, VEX_TOK_SEMI);
            (*out).imports = (VexImport*) VexCompilerArena_grow(
                arena, (*out).imports,
                (*out).importCount * sizeof(VexImport),
                ((*out).importCount + 1u) * sizeof(VexImport));
            (*out).imports[(*out).importCount] = imp;
            (*out).importCount = (*out).importCount + 1u;
        } else {
            VexAnnotUse use = VexParser_parseAnnotationUse(&p);
            VexParser_pushAnnot(arena, &(*out).annots, &(*out).annotCount, use);
            if (VexStr_equalsC(use.name, "hotcode")) {
                (*out).isHotcode = true;
            } else if (VexStr_equalsC(use.name, "discrete")) {
                (*out).isDiscrete = true;
            } else if (VexStr_equalsC(use.name, "final") || VexStr_equalsC(use.name, "sealed")) {
                (*out).isFinal = true;
            } else if (VexStr_equalsC(use.name, "primitive")) {
                (*out).isPrimitive = true;
            }
        }
    }

    while (VexParser_check(&p, VEX_TOK_KW_PRIVATE) ||
           VexParser_check(&p, VEX_TOK_KW_INTERNAL) ||
           VexParser_check(&p, VEX_TOK_KW_ABSTRACT)) {
        if (VexParser_match(&p, VEX_TOK_KW_PRIVATE)) { (*out).isPrivate = true; }
        if (VexParser_match(&p, VEX_TOK_KW_INTERNAL)) { (*out).isInternal = true; }
        if (VexParser_match(&p, VEX_TOK_KW_ABSTRACT)) { (*out).isAbstract = true; }
    }

    (discard) VexParser_expect(&p, VEX_TOK_KW_CLASS, "expected top-level 'class'");
    VexToken cname = VexParser_check(&p, VEX_TOK_KW_ATOMIC)
                         ? VexParser_advance(&p)
                         : VexParser_expect(&p, VEX_TOK_IDENT, "expected class name");
    (*out).className = VexParser_tokStr(cname);
    if (VexParser_match(&p, VEX_TOK_LT)) {
        bytes gcap = 0u;
        if (!VexParser_check(&p, VEX_TOK_GT)) {
            do {
                bool gpIsHandle = false;
                while (VexParser_check(&p, VEX_TOK_DIR_ANNOTATION)) {
                    VexToken at = VexParser_advance(&p);
                    if (VexStr_equalsC(VexParser_tokStr(at), "#handle")) {
                        gpIsHandle = true;
                    } else {
                        fprintf(stderr, "%s:%u:%u: parse error [PARSE]: unsupported annotation '%.*s' on generic type parameter (only '#handle' is allowed)\n",
                                p.filename, at.line, at.col, (i32) at.len, at.start);
                        p.hadError = true;
                    }
                }
                VexToken gp = VexParser_expect(&p, VEX_TOK_IDENT, "expected generic type parameter");
                bool isPack = VexParser_match(&p, VEX_TOK_ELLIPSIS);
                if ((*out).genericParamCount == gcap) {
                    bytes next = gcap > 0u ? gcap * 2u : 4u;
                    (*out).genericParams = (VexStr*) VexCompilerArena_grow(
                        arena, (*out).genericParams,
                        gcap * sizeof(VexStr), next * sizeof(VexStr));
                    (*out).genericParamIsHandle = (bool*) VexCompilerArena_grow(
                        arena, (*out).genericParamIsHandle,
                        gcap * sizeof(bool), next * sizeof(bool));
                    gcap = next;
                }
                (*out).genericParams[(*out).genericParamCount] = VexParser_tokStr(gp);
                (*out).genericParamIsHandle[(*out).genericParamCount] = gpIsHandle;
                (*out).genericParamCount = (*out).genericParamCount + 1u;
                if (isPack) {
                    (*out).hasVariadicGeneric = true;
                    break;
                }
            } while (VexParser_match(&p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(&p, VEX_TOK_GT, "expected '>' after generic type parameters");
    }
    if (VexParser_match(&p, VEX_TOK_COLON)) {
        VexToken pname = VexParser_expect(&p, VEX_TOK_IDENT, "expected parent class name after ':'");
        (*out).parentName = VexParser_tokStr(pname);
        VexStr *pgArgs = nullptr;
        bytes pgCount = 0u;
        (discard) VexParser_parseGenericArgs(&p, &pgArgs, &pgCount);
    }

    VexParser_parseClassBody(&p, out, out);
    if (!VexParser_check(&p, VEX_TOK_EOF)) {
        VexToken extra = VexParser_peek(&p);
        if (extra.kind == VEX_TOK_RBRACE) {
            VexParser_error(&p, extra, "[PARSE-BRACES]: unmatched closing brace '}' at top level");
        } else {
            VexParser_error(&p, extra, "[PARSE-TOP]: unexpected top-level token after class body (only one top-level class per file is allowed)");
        }
    }
    return !p.hadError;
}

/**
 * Prints a human-readable AST summary for a parsed VexFile.
 * @param f parsed VexFile
 */
fn vex_file_dump_ast(readonly VexFile *f)
{
    printf("File: %s\n", (*f).filename);
    if ((*f).packageName.len > 0u) {
        printf("  #package %.*s\n", (i32) (*f).packageName.len, (*f).packageName.data);
    }
    for (bytes i = 0u; i < (*f).importCount; i++) {
        printf("  #import %.*s (class %.*s)\n",
               (i32) (*f).imports[i].path.len, (*f).imports[i].path.data,
               (i32) (*f).imports[i].className.len, (*f).imports[i].className.data);
    }
    printf("  %sclass %.*s", (*f).isFinal ? "final " : "",
           (i32) (*f).className.len, (*f).className.data);
    if ((*f).parentName.len > 0u) {
        printf(" : %.*s", (i32) (*f).parentName.len, (*f).parentName.data);
    }
    printf("\n");
    if ((*f).hasStruct) {
        printf("    struct (inherits=%s, generics=%zu, %zu fields)\n",
               (*f).inheritsStruct ? "true" : "false",
               (*f).genericParamCount, (*f).fieldCount);
    }
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        printf("    %s%s%s%s%s%.*s %.*s(%zu params)\n",
               (*m).isIntrinsic ? "#intrinsic " : "",
               (*m).isGetter ? "#getter " : ((*m).isSetter ? "#setter " : ""),
               (*m).isOverride ? "#override " : "",
               (*m).isPrivate ? "private " : "",
               (*m).isFinal ? "final " : "",
               (i32) (*m).returnType.len, (*m).returnType.data ? (*m).returnType.data : "fn",
               (i32) (*m).name.len, (*m).name.data,
               (*m).paramCount);
    }
}
