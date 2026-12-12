#include "compactor/compactor.h"

#include <stdlib.h>

static u64 VexComp_fnvUpdate(u64 h, const void *data, bytes len)
{
    const u8 *p = (const u8 *) data;
    for (bytes i = 0u; i < len; i++) {
        h = h ^ (u64) p[i];
        h = h * 1099511628211ULL;
    }
    return h;
}

static u64 VexComp_fnvStr(u64 h, VexStr s)
{
    u32 len32 = (u32) s.len;
    h = VexComp_fnvUpdate(h, &len32, sizeof(len32));
    if (s.len > 0u && s.data) {
        h = VexComp_fnvUpdate(h, s.data, s.len);
    }
    return h;
}

static u16 VexComp_internName(VexCompLowerer *lo, u8 kind, VexStr text, u8 flags, u16 auxA, u16 auxB)
{
    VexCompUnit *u = (*lo).unit;
    for (u32 i = 0u; i < (*u).nameCount; i++) {
        if ((*u).names[i].kind == kind &&
            (*u).names[i].flags == flags &&
            (*u).names[i].auxA == auxA &&
            (*u).names[i].auxB == auxB &&
            VexStr_equals((*u).names[i].text, text)) {
            return (u16) i;
        }
    }
    if ((*u).nameCount == (*lo).nameCap) {
        u32 next = (*lo).nameCap > 0u ? (*lo).nameCap * 2u : 32u;
        (*u).names = (VexCompNameEntry *) VexCompilerArena_grow(
            (*lo).arena, (*u).names,
            (bytes) (*lo).nameCap * sizeof(VexCompNameEntry),
            (bytes) next * sizeof(VexCompNameEntry));
        (*lo).nameCap = next;
    }
    u16 idx = (u16) (*u).nameCount;
    VexCompNameEntry ent;
    memset(&ent, 0, sizeof(VexCompNameEntry));
    ent.kind = kind;
    ent.flags = flags;
    ent.auxA = auxA;
    ent.auxB = auxB;
    ent.text = text;
    (*u).names[idx] = ent;
    (*u).nameCount = (*u).nameCount + 1u;
    return idx;
}

static u16 VexComp_internType(VexCompLowerer *lo, VexStr ty)
{
    if (ty.len == 0u) {
        return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, VexStr_fromC("void"), 0u, 0u, 0u);
    }
    return VexComp_internName(lo, (u8) VEX_CNAME_TYPE, ty, 0u, 0u, 0u);
}

static u16 VexComp_allocReg(VexCompLowerer *lo, u16 typeIdx, bool isSlice)
{
    if ((*lo).regCount == (*lo).regCap) {
        u16 next = (*lo).regCap > 0u ? (u16) ((*lo).regCap * 2u) : 16u;
        (*lo).regTypes = (VexCompRegType *) VexCompilerArena_grow(
            (*lo).arena, (*lo).regTypes,
            (bytes) (*lo).regCap * sizeof(VexCompRegType),
            (bytes) next * sizeof(VexCompRegType));
        (*lo).regCap = next;
    }
    u16 r = (*lo).regCount;
    (*lo).regTypes[r].typeIdx = typeIdx;
    (*lo).regTypes[r].isSlice = isSlice;
    (*lo).regCount = (u16) ((*lo).regCount + 1u);
    return r;
}

static fn VexComp_emit(VexCompLowerer *lo, VexCompInstr ins)
{
    if ((*lo).instrCount == (*lo).instrCap) {
        u32 next = (*lo).instrCap > 0u ? (*lo).instrCap * 2u : 32u;
        (*lo).instrs = (VexCompInstr *) VexCompilerArena_grow(
            (*lo).arena, (*lo).instrs,
            (bytes) (*lo).instrCap * sizeof(VexCompInstr),
            (bytes) next * sizeof(VexCompInstr));
        (*lo).instrCap = next;
    }
    (*lo).instrs[(*lo).instrCount] = ins;
    (*lo).instrCount = (*lo).instrCount + 1u;
}

static fn VexComp_pushLocal(VexCompLowerer *lo, VexStr name, u16 reg, u16 typeIdx, bool isSlice)
{
    if ((*lo).localCount == (*lo).localCap) {
        bytes next = (*lo).localCap > 0u ? (*lo).localCap * 2u : 16u;
        (*lo).locals = (VexCompLocal *) VexCompilerArena_grow(
            (*lo).arena, (*lo).locals,
            (*lo).localCap * sizeof(VexCompLocal),
            next * sizeof(VexCompLocal));
        (*lo).localCap = next;
    }
    (*lo).locals[(*lo).localCount].name = name;
    (*lo).locals[(*lo).localCount].reg = reg;
    (*lo).locals[(*lo).localCount].typeIdx = typeIdx;
    (*lo).locals[(*lo).localCount].isSlice = isSlice;
    (*lo).localCount = (*lo).localCount + 1u;
}

static readonly VexCompLocal *VexComp_findLocal(readonly VexCompLowerer *lo, VexStr name)
{
    for (bytes i = (*lo).localCount; i > 0u; i--) {
        if (VexStr_equals((*lo).locals[i - 1u].name, name)) {
            return &(*lo).locals[i - 1u];
        }
    }
    return nullptr;
}

static i64 VexComp_parseIntLit(VexStr lit)
{
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < lit.len && p + 1u < sizeof(buf); i++) {
        char c = lit.data[i];
        if (c != '_') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    if (p > 2u && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
        i64 acc = 0;
        for (bytes i = 2u; i < p; i++) {
            acc = (acc << 1) | (buf[i] == '1' ? 1 : 0);
        }
        return acc;
    }
    return (i64) strtoll(buf, nullptr, 0);
}

static u64 VexComp_parseFloatBits(VexStr lit)
{
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < lit.len && p + 1u < sizeof(buf); i++) {
        char c = lit.data[i];
        if (c != '_' && c != 'f' && c != 'F' && c != 'd' && c != 'D') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    f64 val = strtod(buf, nullptr);
    u64 bits = 0u;
    memcpy(&bits, &val, sizeof(bits));
    return bits;
}

static VexStr VexComp_stripQuotes(VexStr raw)
{
    if (raw.len >= 2u && raw.data[0] == '"' && raw.data[raw.len - 1u] == '"') {
        VexStr out;
        out.data = raw.data + 1;
        out.len = raw.len - 2u;
        return out;
    }
    return raw;
}

static bool VexComp_isBuiltinClass(VexStr name)
{
    return VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Math") || VexStr_equalsC(name, "String") ||
           VexStr_equalsC(name, "Array") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "UTF8") ||
           VexStr_equalsC(name, "Bool");
}

static readonly VexExternFn *VexComp_findExternFn(readonly VexFile *f, VexStr name)
{
    for (bytes b = 0u; b < (*f).externCount; b++) {
        for (bytes k = 0u; k < (*f).externs[b].fnCount; k++) {
            if (VexStr_equals((*f).externs[b].fns[k].name, name)) {
                return &(*f).externs[b].fns[k];
            }
        }
    }
    return nullptr;
}

static bool VexComp_isFileExternFn(readonly VexFile *f, VexStr name)
{
    for (bytes m = 0u; m < (*f).methodCount; m++) {
        if ((*f).methods[m].isExtern && VexStr_equals((*f).methods[m].name, name)) {
            return true;
        }
    }
    if (VexComp_findExternFn(f, name) != nullptr) {
        return true;
    }
    return false;
}

static u16 VexComp_lowerExpr(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx);
static fn VexComp_emitLabel(VexCompLowerer *lo, u16 lbl);

static u16 VexComp_lowerExpr(VexCompLowerer *lo, readonly VexExpr *e, u16 hintTypeIdx)
{
    u16 i64Ty = VexComp_internType(lo, VexStr_fromC("i64"));
    u16 i32Ty = VexComp_internType(lo, VexStr_fromC("i32"));
    u16 f64Ty = VexComp_internType(lo, VexStr_fromC("f64"));
    u16 strTy = VexComp_internType(lo, VexStr_fromC("string"));
    u16 boolTy = VexComp_internType(lo, VexStr_fromC("bool"));
    u16 voidTy = VexComp_internType(lo, VexStr_fromC("void"));

    if (!e) {
        u16 r = VexComp_allocReg(lo, i32Ty, false);
        VexCompInstr ins;
        memset(&ins, 0, sizeof(ins));
        ins.op = (u8) VEX_OP_CONST_I64;
        ins.dst = r;
        ins.imm = 0;
        VexComp_emit(lo, ins);
        return r;
    }

    switch ((*e).kind) {
        case VEX_EXPR_INT: {
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = VexComp_parseIntLit((*e).as.lit);
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_FLOAT: {
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : f64Ty;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_F64;
            ins.dst = r;
            ins.imm = (i64) VexComp_parseFloatBits((*e).as.lit);
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_STRING: {
            VexStr inner = VexComp_stripQuotes((*e).as.lit);
            u16 sid = VexComp_internName(lo, (u8) VEX_CNAME_STR, inner, 0u, 0u, 0u);
            u16 r = VexComp_allocReg(lo, strTy, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_STR;
            ins.dst = r;
            ins.a = sid;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_BOOL: {
            u16 r = VexComp_allocReg(lo, boolTy, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_BOOL;
            ins.dst = r;
            ins.a = (*e).as.boolVal ? 1u : 0u;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_NULL: {
            u16 rty = (hintTypeIdx != 0xFFFFu) ? hintTypeIdx : VexComp_internType(lo, VexStr_fromC("any"));
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_NULL;
            ins.dst = r;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_SELF: {
            readonly VexCompLocal *sl = VexComp_findLocal(lo, VexStr_fromC("self"));
            if (sl) {
                return (*sl).reg;
            }
            return 0u;
        }
        case VEX_EXPR_IDENT: {
            readonly VexCompLocal *loc = VexComp_findLocal(lo, (*e).as.lit);
            if (loc) {
                return (*loc).reg;
            }
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_MEMBER: {
            u16 objReg = VexComp_lowerExpr(lo, (*e).as.member.object, 0xFFFFu);
            u16 fldIdx = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*e).as.member.field, 0u, 0u, 0u);
            u16 rty = (hintTypeIdx != 0xFFFFu && hintTypeIdx != voidTy) ? hintTypeIdx : i64Ty;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_GET_FIELD;
            ins.dst = r;
            ins.a = objReg;
            ins.b = fldIdx;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_UNARY: {
            u16 opReg = VexComp_lowerExpr(lo, (*e).as.unary.operand, hintTypeIdx);
            u16 rty = (*e).as.unary.op == VEX_TOK_BANG ? boolTy : (*lo).regTypes[opReg].typeIdx;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.dst = r;
            ins.a = opReg;
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                ins.op = (u8) VEX_OP_NEG;
            } else if ((*e).as.unary.op == VEX_TOK_BANG) {
                ins.op = (u8) VEX_OP_NOT;
            } else if ((*e).as.unary.op == VEX_TOK_TILDE) {
                ins.op = (u8) VEX_OP_BNOT;
            } else {
                ins.op = (u8) VEX_OP_MOV;
            }
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_CAST: {
            u16 opReg = VexComp_lowerExpr(lo, (*e).as.cast.operand, 0xFFFFu);
            if ((*e).as.cast.isDiscard || (*e).as.cast.typeName.len == 0u) {
                return opReg;
            }
            u16 dstTy = VexComp_internType(lo, (*e).as.cast.typeName);
            u16 r = VexComp_allocReg(lo, dstTy, (*e).as.cast.isSlice);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            VexStr srcTyName = (*(*lo).unit).names[(*lo).regTypes[opReg].typeIdx].text;
            ins.op = (vex_prim_is_bits((*e).as.cast.typeName) || vex_prim_is_bits(srcTyName))
                         ? (u8) VEX_OP_BITCAST
                         : (u8) VEX_OP_CAST;
            ins.dst = r;
            ins.a = opReg;
            ins.b = dstTy;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_BINARY: {
            u16 lr = VexComp_lowerExpr(lo, (*e).as.binary.left, hintTypeIdx);
            u16 rr = VexComp_lowerExpr(lo, (*e).as.binary.right, (*lo).regTypes[lr].typeIdx);
            u8 op = (u8) VEX_OP_ADD;
            bool isCmp = false;
            switch ((*e).as.binary.op) {
                case VEX_TOK_PLUS:    op = (u8) VEX_OP_ADD; break;
                case VEX_TOK_MINUS:   op = (u8) VEX_OP_SUB; break;
                case VEX_TOK_STAR:    op = (u8) VEX_OP_MUL; break;
                case VEX_TOK_SLASH:   op = (u8) VEX_OP_DIV; break;
                case VEX_TOK_PERCENT: op = (u8) VEX_OP_MOD; break;
                case VEX_TOK_AMP:     op = (u8) VEX_OP_BAND; break;
                case VEX_TOK_PIPE:    op = (u8) VEX_OP_BOR; break;
                case VEX_TOK_CARET:   op = (u8) VEX_OP_BXOR; break;
                case VEX_TOK_SHL:     op = (u8) VEX_OP_SHL; break;
                case VEX_TOK_SHR:     op = (u8) VEX_OP_SHR; break;
                case VEX_TOK_EQ:      op = (u8) VEX_OP_CMP_EQ; isCmp = true; break;
                case VEX_TOK_NEQ:     op = (u8) VEX_OP_CMP_NEQ; isCmp = true; break;
                case VEX_TOK_LT:      op = (u8) VEX_OP_CMP_LT; isCmp = true; break;
                case VEX_TOK_LTE:     op = (u8) VEX_OP_CMP_LTE; isCmp = true; break;
                case VEX_TOK_GT:      op = (u8) VEX_OP_CMP_GT; isCmp = true; break;
                case VEX_TOK_GTE:     op = (u8) VEX_OP_CMP_GTE; isCmp = true; break;
                case VEX_TOK_AND:     op = (u8) VEX_OP_AND; isCmp = true; break;
                case VEX_TOK_OR:      op = (u8) VEX_OP_OR; isCmp = true; break;
                default: break;
            }
            u16 rty = isCmp ? boolTy : (*lo).regTypes[lr].typeIdx;
            u16 r = VexComp_allocReg(lo, rty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = op;
            ins.dst = r;
            ins.a = lr;
            ins.b = rr;
            VexComp_emit(lo, ins);
            return r;
        }
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr methName = (*cal).as.member.field;
                if (VexStr_equalsC(objName, "Bool")) {
                    if (VexStr_equalsC(methName, "or") || VexStr_equalsC(methName, "none")) {
                        bool isNone = VexStr_equalsC(methName, "none");
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        if ((*e).as.call.argCount == 0u) {
                            VexCompInstr ci;
                            memset(&ci, 0, sizeof(ci));
                            ci.op = (u8) VEX_OP_CONST_BOOL;
                            ci.dst = res;
                            ci.a = isNone ? 1u : 0u;
                            VexComp_emit(lo, ci);
                            return res;
                        }
                        u16 endLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            u16 ar = VexComp_lowerExpr(lo, (*e).as.call.args[i], boolTy);
                            u16 nextLbl = (*lo).nextLabel;
                            (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = nextLbl;
                            br.a = ar;
                            VexComp_emit(lo, br);
                            VexCompInstr setHit;
                            memset(&setHit, 0, sizeof(setHit));
                            setHit.op = (u8) VEX_OP_CONST_BOOL;
                            setHit.dst = res;
                            setHit.a = isNone ? 0u : 1u;
                            VexComp_emit(lo, setHit);
                            VexCompInstr jmp;
                            memset(&jmp, 0, sizeof(jmp));
                            jmp.op = (u8) VEX_OP_JMP;
                            jmp.dst = endLbl;
                            VexComp_emit(lo, jmp);
                            VexComp_emitLabel(lo, nextLbl);
                        }
                        VexCompInstr setMiss;
                        memset(&setMiss, 0, sizeof(setMiss));
                        setMiss.op = (u8) VEX_OP_CONST_BOOL;
                        setMiss.dst = res;
                        setMiss.a = isNone ? 1u : 0u;
                        VexComp_emit(lo, setMiss);
                        VexComp_emitLabel(lo, endLbl);
                        return res;
                    }
                    if (VexStr_equalsC(methName, "and")) {
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        if ((*e).as.call.argCount == 0u) {
                            VexCompInstr ci;
                            memset(&ci, 0, sizeof(ci));
                            ci.op = (u8) VEX_OP_CONST_BOOL;
                            ci.dst = res;
                            ci.a = 1u;
                            VexComp_emit(lo, ci);
                            return res;
                        }
                        u16 falseLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        u16 endLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            u16 ar = VexComp_lowerExpr(lo, (*e).as.call.args[i], boolTy);
                            VexCompInstr br;
                            memset(&br, 0, sizeof(br));
                            br.op = (u8) VEX_OP_BR_IF_FALSE;
                            br.dst = falseLbl;
                            br.a = ar;
                            VexComp_emit(lo, br);
                        }
                        VexCompInstr setT;
                        memset(&setT, 0, sizeof(setT));
                        setT.op = (u8) VEX_OP_CONST_BOOL;
                        setT.dst = res;
                        setT.a = 1u;
                        VexComp_emit(lo, setT);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, falseLbl);
                        VexCompInstr setF;
                        memset(&setF, 0, sizeof(setF));
                        setF.op = (u8) VEX_OP_CONST_BOOL;
                        setF.dst = res;
                        setF.a = 0u;
                        VexComp_emit(lo, setF);
                        VexComp_emitLabel(lo, endLbl);
                        return res;
                    }
                    if (VexStr_equalsC(methName, "xor") && (*e).as.call.argCount == 2u) {
                        u16 ra = VexComp_lowerExpr(lo, (*e).as.call.args[0], boolTy);
                        u16 rb = VexComp_lowerExpr(lo, (*e).as.call.args[1], boolTy);
                        u16 z = VexComp_allocReg(lo, i64Ty, false);
                        VexCompInstr cz;
                        memset(&cz, 0, sizeof(cz));
                        cz.op = (u8) VEX_OP_CONST_I64;
                        cz.dst = z;
                        cz.imm = 0;
                        VexComp_emit(lo, cz);
                        u16 ba = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr ca;
                        memset(&ca, 0, sizeof(ca));
                        ca.op = (u8) VEX_OP_CMP_NEQ;
                        ca.dst = ba;
                        ca.a = ra;
                        ca.b = z;
                        VexComp_emit(lo, ca);
                        u16 bb = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cb;
                        memset(&cb, 0, sizeof(cb));
                        cb.op = (u8) VEX_OP_CMP_NEQ;
                        cb.dst = bb;
                        cb.a = rb;
                        cb.b = z;
                        VexComp_emit(lo, cb);
                        u16 res = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr cx;
                        memset(&cx, 0, sizeof(cx));
                        cx.op = (u8) VEX_OP_CMP_NEQ;
                        cx.dst = res;
                        cx.a = ba;
                        cx.b = bb;
                        VexComp_emit(lo, cx);
                        return res;
                    }
                }
                if (VexStr_equalsC(objName, "String") &&
                    (VexStr_equalsC(methName, "are") || VexStr_equalsC(methName, "none") ||
                     VexStr_equalsC(methName, "areIgnoreCase"))) {
                    bool isNone = VexStr_equalsC(methName, "none");
                    bool isIcase = VexStr_equalsC(methName, "areIgnoreCase");
                    u16 res = VexComp_allocReg(lo, boolTy, false);
                    if ((*e).as.call.argCount <= 1u) {
                        VexCompInstr ci;
                        memset(&ci, 0, sizeof(ci));
                        ci.op = (u8) VEX_OP_CONST_BOOL;
                        ci.dst = res;
                        ci.a = isNone ? 1u : 0u;
                        VexComp_emit(lo, ci);
                        return res;
                    }
                    u16 sReg = VexComp_lowerExpr(lo, (*e).as.call.args[0], strTy);
                    u16 strObjId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, VexStr_fromC("String"), 0u, 0u, 0u);
                    u16 eqMethId = VexComp_internName(lo, (u8) VEX_CNAME_STR,
                                                      VexStr_fromC(isIcase ? "equalsIgnoreCase" : "equals"),
                                                      0u, 0u, 0u);
                    u16 endLbl = (*lo).nextLabel;
                    (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                    for (bytes i = 1u; i < (*e).as.call.argCount; i++) {
                        u16 cReg = VexComp_lowerExpr(lo, (*e).as.call.args[i], strTy);
                        VexCompInstr a0;
                        memset(&a0, 0, sizeof(a0));
                        a0.op = (u8) VEX_OP_ARG;
                        a0.dst = 0u;
                        a0.a = sReg;
                        VexComp_emit(lo, a0);
                        VexCompInstr a1;
                        memset(&a1, 0, sizeof(a1));
                        a1.op = (u8) VEX_OP_ARG;
                        a1.dst = 1u;
                        a1.a = cReg;
                        VexComp_emit(lo, a1);
                        u16 eqReg = VexComp_allocReg(lo, boolTy, false);
                        VexCompInstr eqCall;
                        memset(&eqCall, 0, sizeof(eqCall));
                        eqCall.op = (u8) VEX_OP_CALL_BUILTIN;
                        eqCall.dst = eqReg;
                        eqCall.a = strObjId;
                        eqCall.b = eqMethId;
                        eqCall.c = 0u;
                        eqCall.d = 2u;
                        VexComp_emit(lo, eqCall);
                        u16 nextLbl = (*lo).nextLabel;
                        (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                        VexCompInstr br;
                        memset(&br, 0, sizeof(br));
                        br.op = (u8) VEX_OP_BR_IF_FALSE;
                        br.dst = nextLbl;
                        br.a = eqReg;
                        VexComp_emit(lo, br);
                        VexCompInstr setHit;
                        memset(&setHit, 0, sizeof(setHit));
                        setHit.op = (u8) VEX_OP_CONST_BOOL;
                        setHit.dst = res;
                        setHit.a = isNone ? 0u : 1u;
                        VexComp_emit(lo, setHit);
                        VexCompInstr jmp;
                        memset(&jmp, 0, sizeof(jmp));
                        jmp.op = (u8) VEX_OP_JMP;
                        jmp.dst = endLbl;
                        VexComp_emit(lo, jmp);
                        VexComp_emitLabel(lo, nextLbl);
                    }
                    VexCompInstr setMiss;
                    memset(&setMiss, 0, sizeof(setMiss));
                    setMiss.op = (u8) VEX_OP_CONST_BOOL;
                    setMiss.dst = res;
                    setMiss.a = isNone ? 1u : 0u;
                    VexComp_emit(lo, setMiss);
                    VexComp_emitLabel(lo, endLbl);
                    return res;
                }
            }
            u16 argRegs[16];
            bytes argc = (*e).as.call.argCount < 16u ? (*e).as.call.argCount : 16u;
            for (bytes i = 0u; i < argc; i++) {
                argRegs[i] = VexComp_lowerExpr(lo, (*e).as.call.args[i], 0xFFFFu);
            }
            for (bytes i = 0u; i < argc; i++) {
                VexCompInstr ains;
                memset(&ains, 0, sizeof(ains));
                ains.op = (u8) VEX_OP_ARG;
                ains.dst = (u16) i;
                ains.a = argRegs[i];
                VexComp_emit(lo, ains);
            }
            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                VexStr fnName = (*cal).as.lit;
                bool isExt = VexComp_isFileExternFn((*lo).file, fnName);
                u16 rty = voidTy;
                bool rSlice = false;
                readonly VexMethod *lm = vex_overseer_find_method((*lo).file, fnName);
                if (lm && (*lm).returnType.len > 0u) {
                    rty = VexComp_internType(lo, (*lm).returnType);
                    rSlice = (*lm).returnIsSlice;
                } else {
                    readonly VexExternFn *ef = VexComp_findExternFn((*lo).file, fnName);
                    if (ef && (*ef).returnType.len > 0u) {
                        rty = VexComp_internType(lo, (*ef).returnType);
                        rSlice = (*ef).returnIsSlice;
                    } else if (hintTypeIdx != 0xFFFFu) {
                        rty = hintTypeIdx;
                    }
                }
                u16 fnId = VexComp_internName(lo, isExt ? (u8) VEX_CNAME_EXTERN_FN : (u8) VEX_CNAME_STR,
                                              fnName, 0u, 0u, 0u);
                u16 r = VexComp_allocReg(lo, rty, rSlice);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = isExt ? (u8) VEX_OP_CALL_EXTERN : (u8) VEX_OP_CALL_LOCAL;
                ins.dst = r;
                ins.a = fnId;
                ins.b = 0u;
                ins.c = (u16) argc;
                VexComp_emit(lo, ins);
                return r;
            }
            if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr objName = (*(*cal).as.member.object).as.lit;
                VexStr methName = (*cal).as.member.field;
                bool isBuiltin = VexComp_isBuiltinClass(objName);
                VexStr targetPrefix = objName;
                u16 rty = voidTy;
                bool rSlice = false;
                if (!isBuiltin && (*lo).ov) {
                    readonly VexFile *tcls = vex_overseer_find_class((*lo).ov, objName);
                    if (tcls) {
                        targetPrefix = (*tcls).vexcSymbolPrefix.len > 0u
                                           ? (*tcls).vexcSymbolPrefix
                                           : (*tcls).className;
                        readonly VexMethod *tm = vex_overseer_find_method(tcls, methName);
                        if (tm && (*tm).returnType.len > 0u) {
                            rty = VexComp_internType(lo, (*tm).returnType);
                            rSlice = (*tm).returnIsSlice;
                        }
                    }
                } else if (VexStr_equalsC(objName, "String") &&
                           (VexStr_equalsC(methName, "equals") || VexStr_equalsC(methName, "equalsIgnoreCase"))) {
                    rty = boolTy;
                } else if (hintTypeIdx != 0xFFFFu) {
                    rty = hintTypeIdx;
                }
                u16 objId = VexComp_internName(lo, (u8) VEX_CNAME_OBJ, targetPrefix, 0u, 0u, 0u);
                u16 mId = VexComp_internName(lo, (u8) VEX_CNAME_STR, methName, 0u, 0u, 0u);
                u16 r = VexComp_allocReg(lo, rty, rSlice);
                VexCompInstr ins;
                memset(&ins, 0, sizeof(ins));
                ins.op = isBuiltin ? (u8) VEX_OP_CALL_BUILTIN : (u8) VEX_OP_CALL_CLASS;
                ins.dst = r;
                ins.a = objId;
                ins.b = mId;
                ins.c = 0u;
                ins.d = (u16) argc;
                VexComp_emit(lo, ins);
                return r;
            }
            u16 r = VexComp_allocReg(lo, voidTy, false);
            return r;
        }
        default: {
            u16 r = VexComp_allocReg(lo, i32Ty, false);
            VexCompInstr ins;
            memset(&ins, 0, sizeof(ins));
            ins.op = (u8) VEX_OP_CONST_I64;
            ins.dst = r;
            ins.imm = 0;
            VexComp_emit(lo, ins);
            return r;
        }
    }
}

static fn VexComp_emitLabel(VexCompLowerer *lo, u16 lbl)
{
    VexCompInstr ins;
    memset(&ins, 0, sizeof(ins));
    ins.op = (u8) VEX_OP_LABEL;
    ins.dst = lbl;
    VexComp_emit(lo, ins);
}

static fn VexComp_lowerStmts(VexCompLowerer *lo, VexStmt *readonly *stmts, bytes count, u16 retTypeIdx)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                u16 vty = VexComp_internType(lo, (*s).as.varDecl.typeName);
                u16 vreg = VexComp_allocReg(lo, vty, (*s).as.varDecl.isSlice);
                if ((*s).as.varDecl.init) {
                    u16 rhs = VexComp_lowerExpr(lo, (*s).as.varDecl.init, vty);
                    VexCompInstr mov;
                    memset(&mov, 0, sizeof(mov));
                    mov.op = (u8) VEX_OP_MOV;
                    mov.dst = vreg;
                    mov.a = rhs;
                    VexComp_emit(lo, mov);
                }
                VexComp_pushLocal(lo, (*s).as.varDecl.varName, vreg, vty, (*s).as.varDecl.isSlice);
                break;
            }
            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    readonly VexCompLocal *loc = VexComp_findLocal(lo, (*tgt).as.lit);
                    if (loc) {
                        u16 rhs = VexComp_lowerExpr(lo, (*s).as.assign.value, (*loc).typeIdx);
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexCompInstr mov;
                            memset(&mov, 0, sizeof(mov));
                            mov.op = (u8) VEX_OP_MOV;
                            mov.dst = (*loc).reg;
                            mov.a = rhs;
                            VexComp_emit(lo, mov);
                        } else {
                            u8 bop = (u8) VEX_OP_ADD;
                            if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN) { bop = (u8) VEX_OP_SUB; }
                            else if ((*s).as.assign.op == VEX_TOK_STAR_ASSIGN) { bop = (u8) VEX_OP_MUL; }
                            else if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN) { bop = (u8) VEX_OP_DIV; }
                            else if ((*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) { bop = (u8) VEX_OP_MOD; }
                            VexCompInstr bin;
                            memset(&bin, 0, sizeof(bin));
                            bin.op = bop;
                            bin.dst = (*loc).reg;
                            bin.a = (*loc).reg;
                            bin.b = rhs;
                            VexComp_emit(lo, bin);
                        }
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER) {
                    u16 objReg = VexComp_lowerExpr(lo, (*tgt).as.member.object, 0xFFFFu);
                    u16 valReg = VexComp_lowerExpr(lo, (*s).as.assign.value, 0xFFFFu);
                    u16 fldId = VexComp_internName(lo, (u8) VEX_CNAME_STR, (*tgt).as.member.field, 0u, 0u, 0u);
                    VexCompInstr sf;
                    memset(&sf, 0, sizeof(sf));
                    sf.op = (u8) VEX_OP_SET_FIELD;
                    sf.dst = objReg;
                    sf.a = fldId;
                    sf.b = valReg;
                    VexComp_emit(lo, sf);
                }
                break;
            }
            case VEX_STMT_RETURN: {
                if ((*s).as.ret.value) {
                    u16 vr = VexComp_lowerExpr(lo, (*s).as.ret.value, retTypeIdx);
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET;
                    ret.a = vr;
                    VexComp_emit(lo, ret);
                } else {
                    VexCompInstr ret;
                    memset(&ret, 0, sizeof(ret));
                    ret.op = (u8) VEX_OP_RET_VOID;
                    VexComp_emit(lo, ret);
                }
                break;
            }
            case VEX_STMT_IF: {
                u16 condReg = VexComp_lowerExpr(lo, (*s).as.ifStmt.cond, 0xFFFFu);
                u16 elseLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);

                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = (*s).as.ifStmt.elseCount > 0u ? elseLbl : endLbl;
                br.a = condReg;
                VexComp_emit(lo, br);

                bytes savedLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, retTypeIdx);
                (*lo).localCount = savedLocs;

                if ((*s).as.ifStmt.elseCount > 0u) {
                    VexCompInstr jmp;
                    memset(&jmp, 0, sizeof(jmp));
                    jmp.op = (u8) VEX_OP_JMP;
                    jmp.dst = endLbl;
                    VexComp_emit(lo, jmp);

                    VexComp_emitLabel(lo, elseLbl);
                    VexComp_lowerStmts(lo, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, retTypeIdx);
                    (*lo).localCount = savedLocs;
                }
                VexComp_emitLabel(lo, endLbl);
                break;
            }
            case VEX_STMT_WHILE: {
                u16 topLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 endLbl = (*lo).nextLabel;
                (*lo).nextLabel = (u16) ((*lo).nextLabel + 1u);
                u16 prevBrk = (*lo).breakLabel;
                u16 prevCont = (*lo).continueLabel;
                (*lo).breakLabel = endLbl;
                (*lo).continueLabel = topLbl;

                VexComp_emitLabel(lo, topLbl);
                u16 condReg = VexComp_lowerExpr(lo, (*s).as.whileStmt.cond, 0xFFFFu);
                VexCompInstr br;
                memset(&br, 0, sizeof(br));
                br.op = (u8) VEX_OP_BR_IF_FALSE;
                br.dst = endLbl;
                br.a = condReg;
                VexComp_emit(lo, br);

                bytes savedLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, retTypeIdx);
                (*lo).localCount = savedLocs;

                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = topLbl;
                VexComp_emit(lo, jmp);
                VexComp_emitLabel(lo, endLbl);

                (*lo).breakLabel = prevBrk;
                (*lo).continueLabel = prevCont;
                break;
            }
            case VEX_STMT_BREAK: {
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = (*lo).breakLabel;
                VexComp_emit(lo, jmp);
                break;
            }
            case VEX_STMT_CONTINUE: {
                VexCompInstr jmp;
                memset(&jmp, 0, sizeof(jmp));
                jmp.op = (u8) VEX_OP_JMP;
                jmp.dst = (*lo).continueLabel;
                VexComp_emit(lo, jmp);
                break;
            }
            case VEX_STMT_EXPR:
                (discard) VexComp_lowerExpr(lo, (*s).as.exprStmt.expr, 0xFFFFu);
                break;
            case VEX_STMT_BLOCK: {
                bytes savedLocs = (*lo).localCount;
                VexComp_lowerStmts(lo, (*s).as.block.stmts, (*s).as.block.count, retTypeIdx);
                (*lo).localCount = savedLocs;
                break;
            }
            default:
                break;
        }
    }
}

static VexStr VexComp_buildSymbolPrefix(VexCompilerArena *arena, VexStr pkg, VexStr clsName)
{
    if (pkg.len == 0u) {
        return clsName;
    }
    bytes total = pkg.len + 1u + clsName.len;
    char *buf = (char *) VexCompilerArena_alloc(arena, total + 1u);
    for (bytes i = 0u; i < pkg.len; i++) {
        buf[i] = pkg.data[i] == '.' ? '_' : pkg.data[i];
    }
    buf[pkg.len] = '_';
    memcpy(buf + pkg.len + 1u, clsName.data, clsName.len);
    buf[total] = '\0';
    VexStr out;
    out.data = buf;
    out.len = total;
    return out;
}

/**
 * Packs a checked VexFile into a VexCompUnit (header, deps, names, opcodes).
 * @param arena compiler arena
 * @param ov    populated overseer state
 * @param mir   doctor MIR program (optional)
 * @param f     parsed and checked VexFile
 * @param out   receives populated VexCompUnit
 * @return true on success
 */
bool vex_compactor_pack_file(VexCompilerArena *arena,
                             readonly VexOverseer *ov,
                             readonly VexMirProgram *mir,
                             readonly VexFile *f,
                             VexCompUnit *out)
{
    (discard) mir;
    memset(out, 0, sizeof(VexCompUnit));
    (*out).versionMajor = VEX_COMP_VERSION_MAJOR;
    (*out).versionMinor = VEX_COMP_VERSION_MINOR;
    (*out).className = (*f).className;
    (*out).packageName = (*f).packageName;
    (*out).symbolPrefix = VexComp_buildSymbolPrefix(arena, (*f).packageName, (*f).className);

    if ((*f).hasStruct) { (*out).flags |= VEX_CUNIT_HAS_STRUCT; }
    if ((*f).isScalar) { (*out).flags |= VEX_CUNIT_IS_SCALAR; }
    if ((*f).isFinal) { (*out).flags |= VEX_CUNIT_IS_FINAL; }
    if ((*f).isAbstract) { (*out).flags |= VEX_CUNIT_IS_ABSTRACT; }

    VexCompLowerer lo;
    memset(&lo, 0, sizeof(VexCompLowerer));
    lo.arena = arena;
    lo.ov = ov;
    lo.file = f;
    lo.unit = out;

    u32 depCap = 0u;
    for (bytes i = 0u; i < (*f).importCount; i++) {
        readonly VexImport *imp = &(*f).imports[i];
        if (!(*imp).isExtern) {
            continue;
        }
        if ((*out).depCount == depCap) {
            u32 next = depCap > 0u ? depCap * 2u : 8u;
            (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                arena, (*out).deps,
                (bytes) depCap * sizeof(VexCompDep),
                (bytes) next * sizeof(VexCompDep));
            depCap = next;
        }
        VexCompDep d;
        memset(&d, 0, sizeof(VexCompDep));
        d.kind = (*imp).isVexc ? (u8) VEX_CDEP_VEXC : (u8) VEX_CDEP_FOREIGN;
        d.path = (*imp).path;
        d.alias = (*imp).externAlias;
        if ((*imp).isVexc && ov) {
            readonly VexFile *ic = vex_overseer_find_class(ov, (*imp).externAlias);
            if (ic) {
                d.targetPrefix = (*ic).vexcSymbolPrefix.len > 0u ? (*ic).vexcSymbolPrefix : (*ic).className;
            }
        }
        (*out).deps[(*out).depCount] = d;
        (*out).depCount = (*out).depCount + 1u;
    }
    for (bytes i = 0u; i < (*f).externCount; i++) {
        if ((*f).externs[i].header.len == 0u) {
            continue;
        }
        if ((*out).depCount == depCap) {
            u32 next = depCap > 0u ? depCap * 2u : 8u;
            (*out).deps = (VexCompDep *) VexCompilerArena_grow(
                arena, (*out).deps,
                (bytes) depCap * sizeof(VexCompDep),
                (bytes) next * sizeof(VexCompDep));
            depCap = next;
        }
        VexCompDep d;
        memset(&d, 0, sizeof(VexCompDep));
        d.kind = (u8) VEX_CDEP_FOREIGN;
        d.path = (*f).externs[i].header;
        (*out).deps[(*out).depCount] = d;
        (*out).depCount = (*out).depCount + 1u;
    }

    if ((*f).fieldCount > 0u) {
        (*out).fields = (VexCompField *) VexCompilerArena_alloc(arena, (*f).fieldCount * sizeof(VexCompField));
        (*out).fieldCount = (u32) (*f).fieldCount;
        for (bytes i = 0u; i < (*f).fieldCount; i++) {
            u16 tyIdx = VexComp_internType(&lo, (*f).fields[i].typeName);
            u16 nmIdx = VexComp_internName(&lo, (u8) VEX_CNAME_FIELD, (*f).fields[i].name,
                                           (*f).fields[i].isSlice ? 1u : 0u, tyIdx, 0u);
            (*out).fields[i].nameIdx = nmIdx;
            (*out).fields[i].typeIdx = tyIdx;
            (*out).fields[i].isSlice = (*f).fields[i].isSlice;
            (*out).fields[i].isPrivate = (*f).fields[i].isPrivate;
            (*out).fields[i].isFinal = (*f).fields[i].isFinal;
        }
    }

    if ((*f).methodCount > 0u) {
        (*out).methods = (VexCompMethod *) VexCompilerArena_alloc(arena, (*f).methodCount * sizeof(VexCompMethod));
        (*out).methodCount = (u32) (*f).methodCount;
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            VexCompMethod *cm = &(*out).methods[m];
            memset(cm, 0, sizeof(VexCompMethod));
            u16 retTyIdx = VexComp_internType(&lo, (*meth).returnType);
            u16 nmIdx = VexComp_internName(&lo, (*meth).isExtern ? (u8) VEX_CNAME_EXTERN_FN : (u8) VEX_CNAME_FN,
                                           (*meth).name, (*meth).returnIsSlice ? 1u : 0u,
                                           retTyIdx, (u16) (*meth).paramCount);
            (*cm).nameIdx = nmIdx;
            (*cm).retTypeIdx = retTyIdx;
            (*cm).retIsSlice = (*meth).returnIsSlice;
            if ((*meth).isPrivate) { (*cm).flags |= VEX_CFN_PRIVATE; }
            if ((*meth).isInternal) { (*cm).flags |= VEX_CFN_INTERNAL; }
            if ((*meth).isExtern) { (*cm).flags |= VEX_CFN_EXTERN; }
            if ((*meth).isConstruct) { (*cm).flags |= VEX_CFN_CONSTRUCT; }
            if ((*meth).hasSelf) { (*cm).flags |= VEX_CFN_HAS_SELF; }
            if ((*meth).isHotcode || (*meth).isDiscrete) { (*cm).flags |= VEX_CFN_NO_ALLOC; }
            if ((*meth).isIntrinsic) { (*cm).flags |= VEX_CFN_INTRINSIC; }
            (*cm).flags |= VEX_CFN_PROVED_SAFE;
            if ((*meth).externAlias.len > 0u) {
                (*cm).externAliasIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*meth).externAlias, 0u, 0u, 0u);
            }

            if ((*meth).paramCount > 0u) {
                (*cm).params = (VexCompParam *) VexCompilerArena_alloc(arena, (*meth).paramCount * sizeof(VexCompParam));
                (*cm).paramCount = (u16) (*meth).paramCount;
                for (bytes p = 0u; p < (*meth).paramCount; p++) {
                    VexStr pty = (*meth).params[p].isSelf ? (*f).className : (*meth).params[p].typeName;
                    (*cm).params[p].nameIdx = VexComp_internName(&lo, (u8) VEX_CNAME_STR, (*meth).params[p].name, 0u, 0u, 0u);
                    (*cm).params[p].typeIdx = VexComp_internType(&lo, pty);
                    (*cm).params[p].isSlice = (*meth).params[p].isSlice;
                    (*cm).params[p].isSelf = (*meth).params[p].isSelf;
                }
            }

            if (!(*meth).isExtern && !(*meth).isIntrinsic && !(*meth).isAbstract) {
                lo.regTypes = nullptr;
                lo.regCount = 0u;
                lo.regCap = 0u;
                lo.instrs = nullptr;
                lo.instrCount = 0u;
                lo.instrCap = 0u;
                lo.locals = nullptr;
                lo.localCount = 0u;
                lo.localCap = 0u;
                lo.nextLabel = 1u;
                lo.breakLabel = 0u;
                lo.continueLabel = 0u;

                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    u16 preg = VexComp_allocReg(&lo, (*cm).params[p].typeIdx, (*cm).params[p].isSlice);
                    VexStr pname = (*out).names[(*cm).params[p].nameIdx].text;
                    VexComp_pushLocal(&lo, pname, preg, (*cm).params[p].typeIdx, (*cm).params[p].isSlice);
                }
                VexComp_lowerStmts(&lo, (*meth).body, (*meth).bodyCount, retTyIdx);
                if (lo.instrCount == 0u ||
                    (lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET &&
                     lo.instrs[lo.instrCount - 1u].op != (u8) VEX_OP_RET_VOID)) {
                    VexCompInstr rv;
                    memset(&rv, 0, sizeof(rv));
                    rv.op = (u8) VEX_OP_RET_VOID;
                    VexComp_emit(&lo, rv);
                }
                (*cm).regTypes = lo.regTypes;
                (*cm).regCount = lo.regCount;
                (*cm).instrs = lo.instrs;
                (*cm).instrCount = lo.instrCount;
            }
        }
    }

    u64 h = 14695981039346656037ULL;
    h = VexComp_fnvStr(h, (*out).className);
    h = VexComp_fnvStr(h, (*out).packageName);
    for (u32 i = 0u; i < (*out).fieldCount; i++) {
        h = VexComp_fnvStr(h, (*out).names[(*out).fields[i].nameIdx].text);
        h = VexComp_fnvStr(h, (*out).names[(*out).fields[i].typeIdx].text);
    }
    for (u32 m = 0u; m < (*out).methodCount; m++) {
        if (((*out).methods[m].flags & VEX_CFN_PRIVATE) != 0u) {
            continue;
        }
        h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].nameIdx].text);
        h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].retTypeIdx].text);
        for (u16 p = 0u; p < (*out).methods[m].paramCount; p++) {
            h = VexComp_fnvStr(h, (*out).names[(*out).methods[m].params[p].typeIdx].text);
        }
    }
    (*out).abiHash = h;
    return true;
}

static fn VexCompBuf_reserve(VexCompBuf *b, bytes need)
{
    if ((*b).len + need <= (*b).cap) {
        return;
    }
    bytes next = (*b).cap > 0u ? (*b).cap * 2u : 1024u;
    while (next < (*b).len + need) {
        next = next * 2u;
    }
    (*b).data = (u8 *) VexCompilerArena_grow((*b).arena, (*b).data, (*b).cap, next);
    (*b).cap = next;
}

static fn VexCompBuf_putU8(VexCompBuf *b, u8 v)
{
    VexCompBuf_reserve(b, 1u);
    (*b).data[(*b).len] = v;
    (*b).len = (*b).len + 1u;
}

static fn VexCompBuf_putU16(VexCompBuf *b, u16 v)
{
    VexCompBuf_reserve(b, 2u);
    (*b).data[(*b).len] = (u8) (v & 0xFFu);
    (*b).data[(*b).len + 1u] = (u8) ((v >> 8u) & 0xFFu);
    (*b).len = (*b).len + 2u;
}

static fn VexCompBuf_putU32(VexCompBuf *b, u32 v)
{
    VexCompBuf_reserve(b, 4u);
    for (u32 i = 0u; i < 4u; i++) {
        (*b).data[(*b).len + i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
    (*b).len = (*b).len + 4u;
}

static fn VexCompBuf_putU64(VexCompBuf *b, u64 v)
{
    VexCompBuf_reserve(b, 8u);
    for (u32 i = 0u; i < 8u; i++) {
        (*b).data[(*b).len + i] = (u8) ((v >> (i * 8u)) & 0xFFu);
    }
    (*b).len = (*b).len + 8u;
}

static fn VexCompBuf_putStr(VexCompBuf *b, VexStr s)
{
    VexCompBuf_putU32(b, (u32) s.len);
    if (s.len > 0u && s.data) {
        VexCompBuf_reserve(b, s.len);
        memcpy((*b).data + (*b).len, s.data, s.len);
        (*b).len = (*b).len + s.len;
    }
}

/**
 * Serializes a VexCompUnit to a binary .vexc file on disk.
 * @param arena   compiler arena for temporary buffer allocation
 * @param unit    compacted unit to serialize
 * @param outPath destination .vexc file path
 * @return true on success
 */
bool vex_compactor_write_file(VexCompilerArena *arena,
                              readonly VexCompUnit *unit,
                              string outPath)
{
    VexCompBuf b;
    memset(&b, 0, sizeof(VexCompBuf));
    b.arena = arena;

    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_0);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_1);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_2);
    VexCompBuf_putU8(&b, (u8) VEX_COMP_MAGIC_3);
    VexCompBuf_putU16(&b, (*unit).versionMajor);
    VexCompBuf_putU16(&b, (*unit).versionMinor);
    VexCompBuf_putU32(&b, (*unit).flags);
    VexCompBuf_putU64(&b, (*unit).abiHash);
    VexCompBuf_putStr(&b, (*unit).className);
    VexCompBuf_putStr(&b, (*unit).packageName);
    VexCompBuf_putStr(&b, (*unit).symbolPrefix);

    VexCompBuf_putU32(&b, (*unit).depCount);
    for (u32 i = 0u; i < (*unit).depCount; i++) {
        VexCompBuf_putU8(&b, (*unit).deps[i].kind);
        VexCompBuf_putStr(&b, (*unit).deps[i].path);
        VexCompBuf_putStr(&b, (*unit).deps[i].alias);
        VexCompBuf_putStr(&b, (*unit).deps[i].targetPrefix);
    }

    VexCompBuf_putU32(&b, (*unit).nameCount);
    for (u32 i = 0u; i < (*unit).nameCount; i++) {
        VexCompBuf_putU8(&b, (*unit).names[i].kind);
        VexCompBuf_putU8(&b, (*unit).names[i].flags);
        VexCompBuf_putU16(&b, (*unit).names[i].auxA);
        VexCompBuf_putU16(&b, (*unit).names[i].auxB);
        VexCompBuf_putStr(&b, (*unit).names[i].text);
    }

    VexCompBuf_putU32(&b, (*unit).fieldCount);
    for (u32 i = 0u; i < (*unit).fieldCount; i++) {
        VexCompBuf_putU16(&b, (*unit).fields[i].nameIdx);
        VexCompBuf_putU16(&b, (*unit).fields[i].typeIdx);
        u8 fflags = (u8) (((*unit).fields[i].isSlice ? 1u : 0u) |
                          ((*unit).fields[i].isPrivate ? 2u : 0u) |
                          ((*unit).fields[i].isFinal ? 4u : 0u));
        VexCompBuf_putU8(&b, fflags);
    }

    VexCompBuf_putU32(&b, (*unit).methodCount);
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        VexCompBuf_putU16(&b, (*cm).nameIdx);
        VexCompBuf_putU16(&b, (*cm).retTypeIdx);
        VexCompBuf_putU8(&b, (*cm).retIsSlice ? 1u : 0u);
        VexCompBuf_putU32(&b, (*cm).flags);
        VexCompBuf_putU16(&b, (*cm).externAliasIdx);

        VexCompBuf_putU16(&b, (*cm).paramCount);
        for (u16 p = 0u; p < (*cm).paramCount; p++) {
            VexCompBuf_putU16(&b, (*cm).params[p].nameIdx);
            VexCompBuf_putU16(&b, (*cm).params[p].typeIdx);
            u8 pflags = (u8) (((*cm).params[p].isSlice ? 1u : 0u) |
                              ((*cm).params[p].isSelf ? 2u : 0u));
            VexCompBuf_putU8(&b, pflags);
        }

        VexCompBuf_putU16(&b, (*cm).regCount);
        for (u16 r = 0u; r < (*cm).regCount; r++) {
            VexCompBuf_putU16(&b, (*cm).regTypes[r].typeIdx);
            VexCompBuf_putU8(&b, (*cm).regTypes[r].isSlice ? 1u : 0u);
        }

        VexCompBuf_putU32(&b, (*cm).instrCount);
        for (u32 k = 0u; k < (*cm).instrCount; k++) {
            readonly VexCompInstr *ins = &(*cm).instrs[k];
            VexCompBuf_putU8(&b, (*ins).op);
            VexCompBuf_putU8(&b, (*ins).flags);
            VexCompBuf_putU16(&b, (*ins).dst);
            VexCompBuf_putU16(&b, (*ins).a);
            VexCompBuf_putU16(&b, (*ins).b);
            VexCompBuf_putU16(&b, (*ins).c);
            VexCompBuf_putU16(&b, (*ins).d);
            VexCompBuf_putU64(&b, (u64) (*ins).imm);
        }
    }

    FILE *fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "error: [COMPACTOR]: cannot open '%s' for writing\n", outPath);
        return false;
    }
    bytes written = fwrite(b.data, 1u, b.len, fp);
    fclose(fp);
    if (written != b.len) {
        fprintf(stderr, "error: [COMPACTOR]: short write to '%s'\n", outPath);
        return false;
    }
    return true;
}
