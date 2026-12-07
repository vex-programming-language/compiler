#include "vex_parse.h"

static VexToken VexParser_peek(readonly VexParser *p)
{
    if ((*p).pos < (*p).count) {
        return (*p).tokens[(*p).pos];
    }
    return (*p).tokens[(*p).count - 1u];
}

static VexToken VexParser_peekAt(readonly VexParser *p, bytes offset)
{
    if ((*p).pos + offset < (*p).count) {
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
    string start = first.start;
    string end = first.start + first.len;
    if (lastSeg) {
        *lastSeg = VexParser_tokStr(first);
    }

    while (VexParser_match(p, VEX_TOK_DOT)) {
        VexToken seg = VexParser_expectPathSeg(p, "expected identifier after '.'");
        end = seg.start + seg.len;
        if (lastSeg) {
            *lastSeg = VexParser_tokStr(seg);
        }
    }

    VexStr full;
    full.data = start;
    full.len = (bytes) (end - start);
    return full;
}

static bool VexParser_parseGenericArgs(VexParser *p, VexStr **outArgs, bytes *outCount)
{
    *outArgs = nullptr;
    *outCount = 0u;
    if (!VexParser_check(p, VEX_TOK_LT)) {
        return false;
    }
    bytes save = (*p).pos;
    (discard) VexParser_advance(p);
    VexStr *args = nullptr;
    bytes count = 0u;
    bytes cap = 0u;
    while (!VexParser_check(p, VEX_TOK_GT) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (!VexParser_check(p, VEX_TOK_IDENT)) {
            (*p).pos = save;
            return false;
        }
        VexToken id = VexParser_advance(p);
        if (count == cap) {
            bytes next = cap > 0u ? cap * 2u : 4u;
            args = (VexStr*) VexCompilerArena_grow(
                (*p).arena, args, cap * sizeof(VexStr), next * sizeof(VexStr));
            cap = next;
        }
        args[count] = VexParser_tokStr(id);
        count = count + 1u;
        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            break;
        }
    }
    if (!VexParser_match(p, VEX_TOK_GT)) {
        (*p).pos = save;
        return false;
    }
    *outArgs = args;
    *outCount = count;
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
        case VEX_TOK_KW_SIZEOF:
        case VEX_TOK_KW_ALIGNOF:
        case VEX_TOK_IDENT:
        case VEX_TOK_LPAREN:
        case VEX_TOK_LBRACE:
        case VEX_TOK_MINUS:
        case VEX_TOK_BANG:
        case VEX_TOK_TILDE:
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
        while (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FINAL ||
               VexParser_peekAt(p, off).kind == VEX_TOK_KW_ATOMIC) {
            off = off + 1u;
        }
        if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
            return false;
        }
        off = off + 1u;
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
            while (VexParser_check(p, VEX_TOK_KW_FINAL) || VexParser_check(p, VEX_TOK_KW_ATOMIC)) {
                if (VexParser_match(p, VEX_TOK_KW_FINAL)) {
                    pr.isFinal = true;
                }
                if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                    pr.isAtomic = true;
                }
            }
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter type");
            if (VexParser_match(p, VEX_TOK_LBRACKET)) {
                (discard) VexParser_expect(p, VEX_TOK_RBRACKET, "expected ']'");
                pr.isSlice = true;
            }
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected lambda parameter name");
            pr.typeName = VexParser_tokStr(ty);
            pr.name = VexParser_tokStr(nm);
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
    if (VexParser_match(p, VEX_TOK_KW_SELF)) {
        return VexParser_allocExpr(p, VEX_EXPR_SELF, t);
    }
    if (VexParser_match(p, VEX_TOK_KW_SIZEOF) || VexParser_match(p, VEX_TOK_KW_ALIGNOF)) {
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after sizeof/alignof");
        VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected type name inside sizeof/alignof");
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after type name");
        VexExpr *sq = VexParser_allocExpr(p, VEX_EXPR_SIZEOF, t);
        (*sq).as.sizeQuery.typeName = VexParser_tokStr(ty);
        (*sq).as.sizeQuery.isAlign = (t.kind == VEX_TOK_KW_ALIGNOF);
        return sq;
    }
    if (VexParser_match(p, VEX_TOK_KW_CONSTRUCT) || VexParser_match(p, VEX_TOK_KW_CONTEXT)) {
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

static VexExpr *VexParser_unary(VexParser *p)
{
    VexToken t = VexParser_peek(p);
    if (t.kind == VEX_TOK_LPAREN && !VexParser_looksLikeLambda(p)) {
        VexToken t1 = VexParser_peekAt(p, 1u);
        VexToken t2 = VexParser_peekAt(p, 2u);
        VexToken t3 = VexParser_peekAt(p, 3u);
        if (t1.kind == VEX_TOK_KW_DISCARD && t2.kind == VEX_TOK_RPAREN) {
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
        if (t1.kind == VEX_TOK_IDENT && t2.kind == VEX_TOK_RPAREN && VexParser_isExprStart(t3.kind)) {
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            (discard) VexParser_advance(p);
            VexExpr *c = VexParser_allocExpr(p, VEX_EXPR_CAST, t);
            (*c).as.cast.typeName = VexParser_tokStr(t1);
            (*c).as.cast.operand = VexParser_unary(p);
            return c;
        }
    }
    if (t.kind == VEX_TOK_MINUS || t.kind == VEX_TOK_BANG || t.kind == VEX_TOK_TILDE) {
        (discard) VexParser_advance(p);
        VexExpr *u = VexParser_allocExpr(p, VEX_EXPR_UNARY, t);
        (*u).as.unary.op = t.kind;
        (*u).as.unary.operand = VexParser_unary(p);
        return u;
    }
    return VexParser_postfix(p);
}

static VexExpr *VexParser_power(VexParser *p)
{
    VexExpr *left = VexParser_unary(p);
    if (VexParser_check(p, VEX_TOK_STAR_STAR)) {
        VexToken op = VexParser_advance(p);
        VexExpr *right = VexParser_power(p);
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

static VexExpr *VexParser_expr(VexParser *p)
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
    while (VexParser_peekAt(p, off).kind == VEX_TOK_KW_FINAL ||
           VexParser_peekAt(p, off).kind == VEX_TOK_KW_ATOMIC) {
        off = off + 1u;
    }
    if (VexParser_peekAt(p, off).kind != VEX_TOK_IDENT) {
        return false;
    }
    off = off + 1u;
    if (VexParser_peekAt(p, off).kind == VEX_TOK_LT) {
        i32 depth = 1;
        off = off + 1u;
        while (depth > 0 && VexParser_peekAt(p, off).kind != VEX_TOK_EOF) {
            VexTokenKind k = VexParser_peekAt(p, off).kind;
            if (k == VEX_TOK_LT) {
                depth = depth + 1;
            } else if (k == VEX_TOK_GT) {
                depth = depth - 1;
            } else if (k != VEX_TOK_IDENT && k != VEX_TOK_COMMA &&
                       k != VEX_TOK_LBRACKET && k != VEX_TOK_RBRACKET) {
                return false;
            }
            off = off + 1u;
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

static VexStmt *VexParser_forStmt(VexParser *p, VexToken kw)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'for'");

    bool isForInTyped = VexParser_check(p, VEX_TOK_IDENT) &&
                        ((VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT &&
                          VexParser_peekAt(p, 2u).kind == VEX_TOK_COLON) ||
                         (VexParser_peekAt(p, 1u).kind == VEX_TOK_LBRACKET &&
                          VexParser_peekAt(p, 2u).kind == VEX_TOK_RBRACKET &&
                          VexParser_peekAt(p, 3u).kind == VEX_TOK_IDENT &&
                          VexParser_peekAt(p, 4u).kind == VEX_TOK_COLON));
    bool isForInUntyped = VexParser_check(p, VEX_TOK_IDENT) &&
                          VexParser_peekAt(p, 1u).kind == VEX_TOK_COLON;

    if (isForInTyped || isForInUntyped) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_IN, kw);
        if (isForInTyped) {
            VexToken ty = VexParser_advance(p);
            (*s).as.forIn.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.typeName = VexParser_tokStr(ty);
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        } else {
            VexToken nm = VexParser_advance(p);
            (*s).as.forIn.varName = VexParser_tokStr(nm);
        }
        (discard) VexParser_expect(p, VEX_TOK_COLON, "expected ':' in for-in loop");
        (*s).as.forIn.iterable = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for-in iterable");
        (*s).as.forIn.body = VexParser_blockStmts(p, &(*s).as.forIn.bodyCount);
        return s;
    }

    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_FOR_C, kw);
    if (!VexParser_check(p, VEX_TOK_SEMI)) {
        VexStr sharedType;
        sharedType.data = nullptr;
        sharedType.len = 0u;
        if (VexParser_check(p, VEX_TOK_IDENT) && VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT) {
            VexToken ty = VexParser_advance(p);
            sharedType = VexParser_tokStr(ty);
        }
        bytes cap = 0u;
        do {
            VexForInitVar iv;
            memset(&iv, 0, sizeof(VexForInitVar));
            if (sharedType.len == 0u &&
                VexParser_check(p, VEX_TOK_IDENT) &&
                VexParser_peekAt(p, 1u).kind == VEX_TOK_IDENT) {
                VexToken ty = VexParser_advance(p);
                iv.typeName = VexParser_tokStr(ty);
            } else {
                iv.typeName = sharedType;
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
    }
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after for-condition");
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        (*s).as.forC.step = VexParser_expr(p);
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after for header");
    (*s).as.forC.body = VexParser_blockStmts(p, &(*s).as.forC.bodyCount);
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
            arm.value = VexParser_expr(p);
            (discard) VexParser_match(p, VEX_TOK_COLON);
            arm.body = VexParser_blockStmts(p, &arm.bodyCount);
        } else if (VexParser_match(p, VEX_TOK_KW_DEFAULT)) {
            arm.isDefault = true;
            (discard) VexParser_match(p, VEX_TOK_COLON);
            arm.body = VexParser_blockStmts(p, &arm.bodyCount);
        } else {
            VexParser_error(p, VexParser_peek(p), "expected 'case' or 'default' in switch");
            (discard) VexParser_advance(p);
            continue;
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

static VexStmt *VexParser_asmStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_ASM, kw);
    VexToken lp = VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'asm'");
    string bodyStart = lp.start + lp.len;
    i32 depth = 1;
    string bodyEnd = bodyStart;
    while (depth > 0 && !VexParser_check(p, VEX_TOK_EOF)) {
        VexToken tok = VexParser_advance(p);
        if (tok.kind == VEX_TOK_LPAREN) {
            depth = depth + 1;
        } else if (tok.kind == VEX_TOK_RPAREN) {
            depth = depth - 1;
            if (depth == 0) {
                bodyEnd = tok.start;
                break;
            }
        }
    }
    (*s).as.asmStmt.rawBody.data = bodyStart;
    (*s).as.asmStmt.rawBody.len = (bytes) (bodyEnd - bodyStart);
    (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after asm(...)");
    return s;
}

static VexStmt *VexParser_ifStmt(VexParser *p, VexToken kw)
{
    VexStmt *s = VexParser_allocStmt(p, VEX_STMT_IF, kw);
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'if'");
    (*s).as.ifStmt.cond = VexParser_expr(p);
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after if condition");
    (*s).as.ifStmt.thenStmts = VexParser_blockStmts(p, &(*s).as.ifStmt.thenCount);
    if (VexParser_match(p, VEX_TOK_KW_ELSE)) {
        if (VexParser_check(p, VEX_TOK_KW_IF)) {
            VexToken nestedIf = VexParser_advance(p);
            VexStmt **elseArr = (VexStmt**) VexCompilerArena_alloc((*p).arena, sizeof(VexStmt*));
            elseArr[0] = VexParser_ifStmt(p, nestedIf);
            (*s).as.ifStmt.elseStmts = elseArr;
            (*s).as.ifStmt.elseCount = 1u;
        } else {
            (*s).as.ifStmt.elseStmts = VexParser_blockStmts(p, &(*s).as.ifStmt.elseCount);
        }
    }
    return s;
}

static VexStmt *VexParser_stmt(VexParser *p)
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
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after while condition");
        (*s).as.whileStmt.body = VexParser_blockStmts(p, &(*s).as.whileStmt.bodyCount);
        return s;
    }

    if (VexParser_match(p, VEX_TOK_KW_DO)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_DO_WHILE, t);
        (*s).as.whileStmt.body = VexParser_blockStmts(p, &(*s).as.whileStmt.bodyCount);
        (discard) VexParser_expect(p, VEX_TOK_KW_WHILE, "expected 'while' after do block");
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'while'");
        (*s).as.whileStmt.cond = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after do-while condition");
        (discard) VexParser_expect(p, VEX_TOK_SEMI, "expected ';' after do-while");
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

    if (VexParser_match(p, VEX_TOK_KW_ASM)) {
        return VexParser_asmStmt(p, t);
    }

    if (VexParser_match(p, VEX_TOK_KW_PUSH_CONTEXT)) {
        VexStmt *s = VexParser_allocStmt(p, VEX_STMT_PUSH_CONTEXT, t);
        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'push_context'");
        (*s).as.pushCtx.arenaExpr = VexParser_expr(p);
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after push_context arena");
        (*s).as.pushCtx.body = VexParser_blockStmts(p, &(*s).as.pushCtx.bodyCount);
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
        bool isSlice = false;
        while (VexParser_check(p, VEX_TOK_KW_FINAL) || VexParser_check(p, VEX_TOK_KW_ATOMIC)) {
            if (VexParser_match(p, VEX_TOK_KW_FINAL)) {
                isFinal = true;
            }
            if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                isAtomic = true;
            }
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
        if (VexParser_match(p, VEX_TOK_ASSIGN)) {
            (*s).as.varDecl.init = VexParser_expr(p);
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

static fn VexParser_paramList(VexParser *p, VexMethod *m)
{
    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' for parameter list");
    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
        do {
            VexParam param;
            memset(&param, 0, sizeof(VexParam));
            param.line = VexParser_peek(p).line;
            if (VexParser_match(p, VEX_TOK_KW_SELF)) {
                param.isSelf = true;
                param.name.data = "self";
                param.name.len = 4u;
                (*m).hasSelf = true;
            } else if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                param.isVariadic = true;
                (*m).isVariadic = true;
            } else {
                while (VexParser_check(p, VEX_TOK_KW_FINAL) ||
                       VexParser_check(p, VEX_TOK_KW_ATOMIC) ||
                       VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                    if (VexParser_match(p, VEX_TOK_KW_FINAL)) {
                        param.isFinal = true;
                    }
                    if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) {
                        param.isAtomic = true;
                    }
                    if (VexParser_check(p, VEX_TOK_DIR_ANNOTATION)) {
                        VexToken at = VexParser_advance(p);
                        if (VexStr_equalsC(VexParser_tokStr(at), "#notnull")) {
                            param.isNotNull = true;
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
                                 VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN;
                bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);
                if (isTypedFn || isVoidFn) {
                    param.isFnParam = true;
                    if (isTypedFn) {
                        VexToken rt = VexParser_advance(p);
                        param.fnReturnType = VexParser_tokStr(rt);
                    }
                    (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
                    (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'fn'");
                    bytes fcap = 0u;
                    if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                        do {
                            VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn param type");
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
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after parameter list");
}

static fn VexParser_enumDecl(VexParser *p, VexFile *f)
{
    VexToken kw = VexParser_expect(p, VEX_TOK_KW_ENUM, "expected 'enum'");
    VexEnumDecl ed;
    memset(&ed, 0, sizeof(VexEnumDecl));
    ed.line = kw.line;
    if (VexParser_check(p, VEX_TOK_IDENT)) {
        VexToken name = VexParser_advance(p);
        ed.name = VexParser_tokStr(name);
    } else {
        ed.name = (*f).className;
    }
    (discard) VexParser_match(p, VEX_TOK_ASSIGN);
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' for enum");

    bytes cap = 0u;
    if (!VexParser_check(p, VEX_TOK_RBRACE)) {
        do {
            if (VexParser_check(p, VEX_TOK_RBRACE)) {
                break;
            }
            VexToken v = VexParser_expect(p, VEX_TOK_IDENT, "expected enum variant name");
            if (ed.variantCount == cap) {
                bytes next = cap > 0u ? cap * 2u : 8u;
                ed.variants = (VexStr*) VexCompilerArena_grow(
                    (*p).arena, ed.variants,
                    cap * sizeof(VexStr), next * sizeof(VexStr));
                ed.variantValues = (i64*) VexCompilerArena_grow(
                    (*p).arena, ed.variantValues,
                    cap * sizeof(i64), next * sizeof(i64));
                ed.hasVariantValue = (bool*) VexCompilerArena_grow(
                    (*p).arena, ed.hasVariantValue,
                    cap * sizeof(bool), next * sizeof(bool));
                cap = next;
            }
            ed.variants[ed.variantCount] = VexParser_tokStr(v);
            ed.variantValues[ed.variantCount] = 0;
            ed.hasVariantValue[ed.variantCount] = false;
            if (VexParser_match(p, VEX_TOK_ASSIGN)) {
                bool neg = VexParser_match(p, VEX_TOK_MINUS);
                VexToken valTok = VexParser_expect(p, VEX_TOK_INT, "expected integer enum value");
                string valStr = VexStr_dupC((*p).arena, VexParser_tokStr(valTok));
                i64 parsedVal = (i64) strtoll(valStr, nullptr, 0);
                ed.variantValues[ed.variantCount] = neg ? -parsedVal : parsedVal;
                ed.hasVariantValue[ed.variantCount] = true;
            }
            ed.variantCount = ed.variantCount + 1u;
        } while (VexParser_match(p, VEX_TOK_COMMA));
    }
    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after enum");
    (discard) VexParser_match(p, VEX_TOK_SEMI);

    (*f).enums = (VexEnumDecl*) VexCompilerArena_grow(
        (*p).arena, (*f).enums,
        (*f).enumCount * sizeof(VexEnumDecl),
        ((*f).enumCount + 1u) * sizeof(VexEnumDecl));
    (*f).enums[(*f).enumCount] = ed;
    (*f).enumCount = (*f).enumCount + 1u;
}

static fn VexParser_annotationBlock(VexParser *p, VexFile *f)
{
    (discard) VexParser_expect(p, VEX_TOK_KW_ANNOTATION, "expected 'annotation'");
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after 'annotation'");

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (!VexParser_check(p, VEX_TOK_IDENT) &&
            !(VexParser_peek(p).kind >= VEX_TOK_KW_CLASS && VexParser_peek(p).kind <= VEX_TOK_KW_NULL)) {
            VexParser_error(p, VexParser_peek(p), "expected annotation name");
            (discard) VexParser_advance(p);
            continue;
        }
        VexToken nm = VexParser_advance(p);
        VexAnnotationItem item;
        memset(&item, 0, sizeof(VexAnnotationItem));
        item.name = VexParser_tokStr(nm);
        item.line = nm.line;

        (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after annotation name");
        bytes cap = 0u;
        if (!VexParser_check(p, VEX_TOK_RPAREN)) {
            do {
                VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected annotation param type");
                VexToken pn = VexParser_expect(p, VEX_TOK_IDENT, "expected annotation param name");
                VexParam pr;
                memset(&pr, 0, sizeof(VexParam));
                pr.typeName = VexParser_tokStr(ty);
                pr.name = VexParser_tokStr(pn);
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
        (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after annotation params");

        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            (discard) VexParser_match(p, VEX_TOK_SEMI);
        }

        (*f).annotations = (VexAnnotationItem*) VexCompilerArena_grow(
            (*p).arena, (*f).annotations,
            (*f).annotationCount * sizeof(VexAnnotationItem),
            ((*f).annotationCount + 1u) * sizeof(VexAnnotationItem));
        (*f).annotations[(*f).annotationCount] = item;
        (*f).annotationCount = (*f).annotationCount + 1u;
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after annotation block");
    (discard) VexParser_match(p, VEX_TOK_SEMI);
}

static fn VexParser_structBlock(VexParser *p, VexFile *f)
{
    (discard) VexParser_expect(p, VEX_TOK_KW_STRUCT, "expected 'struct'");
    if (VexParser_match(p, VEX_TOK_LT)) {
        bytes gcap = 0u;
        if (!VexParser_check(p, VEX_TOK_GT)) {
            do {
                VexToken gp = VexParser_expect(p, VEX_TOK_IDENT, "expected generic type parameter");
                if ((*f).genericParamCount == gcap) {
                    bytes next = gcap > 0u ? gcap * 2u : 4u;
                    (*f).genericParams = (VexStr*) VexCompilerArena_grow(
                        (*p).arena, (*f).genericParams,
                        gcap * sizeof(VexStr), next * sizeof(VexStr));
                    gcap = next;
                }
                (*f).genericParams[(*f).genericParamCount] = VexParser_tokStr(gp);
                (*f).genericParamCount = (*f).genericParamCount + 1u;
            } while (VexParser_match(p, VEX_TOK_COMMA));
        }
        (discard) VexParser_expect(p, VEX_TOK_GT, "expected '>' after generic type parameters");
    }
    (discard) VexParser_expect(p, VEX_TOK_LBRACE, "expected '{' after 'struct'");
    (*f).hasStruct = true;

    while (!VexParser_check(p, VEX_TOK_RBRACE) && !VexParser_check(p, VEX_TOK_EOF)) {
        if (VexParser_match(p, VEX_TOK_KW_INHERITS)) {
            (*f).inheritsStruct = true;
            if (!VexParser_match(p, VEX_TOK_COMMA)) {
                (discard) VexParser_match(p, VEX_TOK_SEMI);
            }
            continue;
        }

        VexField fld;
        memset(&fld, 0, sizeof(VexField));
        fld.line = VexParser_peek(p).line;
        while (VexParser_check(p, VEX_TOK_KW_PUBLIC) ||
               VexParser_check(p, VEX_TOK_KW_FINAL) ||
               VexParser_check(p, VEX_TOK_KW_ATOMIC)) {
            if (VexParser_match(p, VEX_TOK_KW_PUBLIC)) { fld.isPublic = true; }
            if (VexParser_match(p, VEX_TOK_KW_FINAL)) { fld.isFinal = true; }
            if (VexParser_match(p, VEX_TOK_KW_ATOMIC)) { fld.isAtomic = true; }
        }

        bool isTypedFn = VexParser_check(p, VEX_TOK_IDENT) &&
                         VexParser_peekAt(p, 1u).kind == VEX_TOK_KW_FN;
        bool isVoidFn = VexParser_check(p, VEX_TOK_KW_FN);

        if (isTypedFn || isVoidFn) {
            fld.isFnField = true;
            if (isTypedFn) {
                VexToken rt = VexParser_advance(p);
                fld.fnReturnType = VexParser_tokStr(rt);
            }
            (discard) VexParser_expect(p, VEX_TOK_KW_FN, "expected 'fn'");
            (discard) VexParser_expect(p, VEX_TOK_LPAREN, "expected '(' after 'fn'");
            bytes cap = 0u;
            if (!VexParser_check(p, VEX_TOK_RPAREN)) {
                if (VexParser_match(p, VEX_TOK_ELLIPSIS)) {
                    fld.fnVariadic = true;
                } else {
                    do {
                        VexToken pt = VexParser_expect(p, VEX_TOK_IDENT, "expected fn parameter type");
                        if (fld.fnParamCount == cap) {
                            bytes next = cap > 0u ? cap * 2u : 4u;
                            fld.fnParamTypes = (VexStr*) VexCompilerArena_grow(
                                (*p).arena, fld.fnParamTypes,
                                cap * sizeof(VexStr), next * sizeof(VexStr));
                            cap = next;
                        }
                        fld.fnParamTypes[fld.fnParamCount] = VexParser_tokStr(pt);
                        fld.fnParamCount = fld.fnParamCount + 1u;
                    } while (VexParser_match(p, VEX_TOK_COMMA));
                }
            }
            (discard) VexParser_expect(p, VEX_TOK_RPAREN, "expected ')' after fn parameter types");
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        } else {
            VexToken ty = VexParser_expect(p, VEX_TOK_IDENT, "expected field type");
            fld.typeName = VexParser_tokStr(ty);
            (discard) VexParser_parseGenericArgs(p, &fld.genericArgs, &fld.genericArgCount);
            fld.isSlice = VexParser_parsePostfixBlock(p);
            VexToken nm = VexParser_expect(p, VEX_TOK_IDENT, "expected field name");
            fld.name = VexParser_tokStr(nm);
        }

        (*f).fields = (VexField*) VexCompilerArena_grow(
            (*p).arena, (*f).fields,
            (*f).fieldCount * sizeof(VexField),
            ((*f).fieldCount + 1u) * sizeof(VexField));
        (*f).fields[(*f).fieldCount] = fld;
        (*f).fieldCount = (*f).fieldCount + 1u;

        if (!VexParser_match(p, VEX_TOK_COMMA)) {
            (discard) VexParser_match(p, VEX_TOK_SEMI);
        }
    }

    (discard) VexParser_expect(p, VEX_TOK_RBRACE, "expected '}' after struct");
    (discard) VexParser_match(p, VEX_TOK_SEMI);
}

static fn VexParser_externBlock(VexParser *p, VexFile *f)
{
    VexToken kw = VexParser_expect(p, VEX_TOK_KW_EXTERN, "expected 'extern'");
    VexExternBlock eb;
    memset(&eb, 0, sizeof(VexExternBlock));
    eb.line = kw.line;
    if (VexParser_check(p, VEX_TOK_STRING)) {
        eb.header = VexParser_stripQuotes(VexParser_advance(p));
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

/**
 * Parses a lexed token stream into a single-class VexFile AST.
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
            }
        }
    }

    if (VexParser_match(&p, VEX_TOK_KW_FINAL)) {
        (*out).isFinal = true;
    }

    (discard) VexParser_expect(&p, VEX_TOK_KW_CLASS, "expected top-level 'class'");
    VexToken cname = VexParser_expect(&p, VEX_TOK_IDENT, "expected class name");
    (*out).className = VexParser_tokStr(cname);
    if (VexParser_match(&p, VEX_TOK_COLON)) {
        VexToken pname = VexParser_expect(&p, VEX_TOK_IDENT, "expected parent class name after ':'");
        (*out).parentName = VexParser_tokStr(pname);
    }
    (discard) VexParser_expect(&p, VEX_TOK_LBRACE, "expected '{' to open class body");

    while (!VexParser_check(&p, VEX_TOK_RBRACE) && !VexParser_check(&p, VEX_TOK_EOF)) {
        if (VexParser_check(&p, VEX_TOK_KW_ENUM)) {
            VexParser_enumDecl(&p, out);
            continue;
        }
        if (VexParser_check(&p, VEX_TOK_KW_ANNOTATION)) {
            VexParser_annotationBlock(&p, out);
            continue;
        }
        if (VexParser_check(&p, VEX_TOK_KW_STRUCT)) {
            VexParser_structBlock(&p, out);
            continue;
        }
        if (VexParser_check(&p, VEX_TOK_KW_EXTERN)) {
            VexParser_externBlock(&p, out);
            continue;
        }
        if (VexParser_check(&p, VEX_TOK_KW_CONSTRUCT)) {
            VexToken kw = VexParser_advance(&p);
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.name = VexParser_tokStr(kw);
            m.isConstruct = true;
            m.line = kw.line;
            VexParser_paramList(&p, &m);
            m.body = VexParser_blockStmts(&p, &m.bodyCount);
            VexParser_pushMethod(&p, out, m);
            continue;
        }
        if (VexParser_check(&p, VEX_TOK_KW_DECONSTRUCT)) {
            VexToken kw = VexParser_advance(&p);
            fprintf(stderr,
                    "%s:%u:%u: parse error [LIFE-004]: custom deconstruct(self) declarations are forbidden; "
                    "use universal deconstruct(obj) and declare close(self) for OS handles\n",
                    filename, kw.line, kw.col);
            p.hadError = true;
            VexMethod dummy;
            memset(&dummy, 0, sizeof(VexMethod));
            VexParser_paramList(&p, &dummy);
            (discard) VexParser_blockStmts(&p, &dummy.bodyCount);
            continue;
        }

        bool isOverride = false;
        bool isNative = false;
        bool isIntrinsic = false;
        bool isPrivate = false;
        bool isFinal = false;
        bool isAtomic = false;
        bool isHotcode = false;
        bool isNotNull = false;
        VexAnnotUse *mAnnots = nullptr;
        bytes mAnnotCount = 0u;

        while (VexParser_check(&p, VEX_TOK_DIR_OVERRIDE) ||
               VexParser_check(&p, VEX_TOK_DIR_NATIVE) ||
               VexParser_check(&p, VEX_TOK_DIR_ANNOTATION) ||
               VexParser_check(&p, VEX_TOK_KW_PRIVATE) ||
               VexParser_check(&p, VEX_TOK_KW_FINAL) ||
               VexParser_check(&p, VEX_TOK_KW_ATOMIC) ||
               VexParser_check(&p, VEX_TOK_KW_INTRINSIC)) {
            if (VexParser_match(&p, VEX_TOK_DIR_OVERRIDE)) {
                isOverride = true;
            } else if (VexParser_match(&p, VEX_TOK_DIR_NATIVE)) {
                isNative = true;
            } else if (VexParser_check(&p, VEX_TOK_DIR_ANNOTATION)) {
                VexAnnotUse use = VexParser_parseAnnotationUse(&p);
                VexParser_pushAnnot(arena, &mAnnots, &mAnnotCount, use);
                if (VexStr_equalsC(use.name, "hotcode")) {
                    isHotcode = true;
                } else if (VexStr_equalsC(use.name, "notnull")) {
                    isNotNull = true;
                }
            } else if (VexParser_match(&p, VEX_TOK_KW_PRIVATE)) {
                isPrivate = true;
            } else if (VexParser_match(&p, VEX_TOK_KW_FINAL)) {
                isFinal = true;
            } else if (VexParser_match(&p, VEX_TOK_KW_ATOMIC)) {
                isAtomic = true;
            } else if (VexParser_match(&p, VEX_TOK_KW_INTRINSIC)) {
                isIntrinsic = true;
            }
        }

        if (VexParser_match(&p, VEX_TOK_KW_FN)) {
            VexToken nm = VexParser_expect(&p, VEX_TOK_IDENT, "expected function name after 'fn'");
            VexMethod m;
            memset(&m, 0, sizeof(VexMethod));
            m.name = VexParser_tokStr(nm);
            m.isPrivate = isPrivate;
            m.isFinal = isFinal;
            m.isOverride = isOverride;
            m.isNative = isNative;
            m.isIntrinsic = isIntrinsic;
            m.isHotcode = isHotcode;
            m.isNotNull = isNotNull;
            m.annots = mAnnots;
            m.annotCount = mAnnotCount;
            m.line = nm.line;
            VexParser_paramList(&p, &m);
            if (isIntrinsic && VexParser_match(&p, VEX_TOK_SEMI)) {
                m.body = nullptr;
                m.bodyCount = 0u;
            } else {
                m.body = VexParser_blockStmts(&p, &m.bodyCount);
            }
            VexParser_pushMethod(&p, out, m);
            continue;
        }

        if (VexParser_check(&p, VEX_TOK_IDENT)) {
            VexToken ty = VexParser_expect(&p, VEX_TOK_IDENT, "expected type name");
            VexStr arrayLen;
            arrayLen.data = nullptr;
            arrayLen.len = 0u;
            VexStr *gargs = nullptr;
            bytes gcount = 0u;
            (discard) VexParser_parseGenericArgs(&p, &gargs, &gcount);
            bool retIsSlice = VexParser_parsePostfixBlock(&p);
            VexToken nm = VexParser_expect(&p, VEX_TOK_IDENT, "expected member name");
            if (VexParser_check(&p, VEX_TOK_LPAREN)) {
                VexMethod m;
                memset(&m, 0, sizeof(VexMethod));
                m.returnType = VexParser_tokStr(ty);
                m.returnGenericArgs = gargs;
                m.returnGenericArgCount = gcount;
                m.returnIsSlice = retIsSlice;
                m.name = VexParser_tokStr(nm);
                m.isPrivate = isPrivate;
                m.isFinal = isFinal;
                m.isOverride = isOverride;
                m.isNative = isNative;
                m.isIntrinsic = isIntrinsic;
                m.isHotcode = isHotcode;
                m.isNotNull = isNotNull;
                m.annots = mAnnots;
                m.annotCount = mAnnotCount;
                m.line = ty.line;
                VexParser_paramList(&p, &m);
                if (isIntrinsic && VexParser_match(&p, VEX_TOK_SEMI)) {
                    m.body = nullptr;
                    m.bodyCount = 0u;
                } else {
                    m.body = VexParser_blockStmts(&p, &m.bodyCount);
                }
                VexParser_pushMethod(&p, out, m);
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
                mv.line = ty.line;
                if (VexParser_match(&p, VEX_TOK_ASSIGN)) {
                    mv.init = VexParser_expr(&p);
                }
                (discard) VexParser_expect(&p, VEX_TOK_SEMI, "expected ';' after module variable");
                (*out).modVars = (VexModuleVar*) VexCompilerArena_grow(
                    arena, (*out).modVars,
                    (*out).modVarCount * sizeof(VexModuleVar),
                    ((*out).modVarCount + 1u) * sizeof(VexModuleVar));
                (*out).modVars[(*out).modVarCount] = mv;
                (*out).modVarCount = (*out).modVarCount + 1u;
            }
            continue;
        }

        VexParser_error(&p, VexParser_peek(&p), "unexpected token in class body");
        (discard) VexParser_advance(&p);
    }

    (discard) VexParser_expect(&p, VEX_TOK_RBRACE, "expected '}' to close class");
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
               (*m).isNative ? "#native " : "",
               (*m).isIntrinsic ? "intrinsic " : "",
               (*m).isOverride ? "#override " : "",
               (*m).isPrivate ? "private " : "",
               (*m).isFinal ? "final " : "",
               (i32) (*m).returnType.len, (*m).returnType.data ? (*m).returnType.data : "fn",
               (i32) (*m).name.len, (*m).name.data,
               (*m).paramCount);
    }
}
