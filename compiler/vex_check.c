#include "vex_check.h"

#include <ctype.h>

static bool VexCheck_isReservedPrimitive(VexStr name)
{
    static const char *const prims[] = {
        "i8", "i16", "i32", "i64", "i128",
        "u8", "u16", "u32", "u64", "u128", "bytes",
        "b16", "f16", "f32", "f64",
        "bool", "utf8", "string", "chars", "any",
        "vec2f", "vec3f", "vec4f", "vec2d", "vec3d", "vec4d",
        "vec2i", "vec3i", "vec4i", "vec2u", "vec3u", "vec4u",
        "mat2f", "mat3f", "mat4f", "mat2d", "mat3d", "mat4d"
    };
    for (bytes i = 0u; i < sizeof(prims) / sizeof(prims[0]); i++) {
        if (VexStr_equalsC(name, prims[i])) {
            return true;
        }
    }
    return false;
}

static bool VexCheck_isIntType(VexStr ty)
{
    return VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "i16") ||
           VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "i64") ||
           VexStr_equalsC(ty, "i128") ||
           VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "u16") ||
           VexStr_equalsC(ty, "u32") || VexStr_equalsC(ty, "u64") ||
           VexStr_equalsC(ty, "u128") || VexStr_equalsC(ty, "bytes");
}

static bool VexCheck_isFloatType(VexStr ty)
{
    return VexStr_equalsC(ty, "b16") || VexStr_equalsC(ty, "f16") ||
           VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "f64");
}

static VexLocalVar *VexScope_find(VexScope *sc, VexStr name)
{
    for (bytes i = (*sc).count; i > 0u; i--) {
        if (VexStr_equals((*sc).vars[i - 1u].name, name)) {
            return &(*sc).vars[i - 1u];
        }
    }
    return nullptr;
}

static u32 VexScope_nextGroup(VexScope *sc)
{
    (*sc).nextGroupId = (*sc).nextGroupId + 1u;
    if ((*sc).nextGroupId == 0u) {
        (*sc).nextGroupId = 1u;
    }
    return (*sc).nextGroupId;
}

static fn VexScope_add(VexScope *sc, VexStr name, VexStr typeName, bool isSlice,
                       bool isFinal, bool isAtomic, bool isNotNull, bool isNullKnown,
                       u32 groupId, u32 line)
{
    if ((*sc).count == (*sc).cap) {
        bytes next = (*sc).cap > 0u ? (*sc).cap * 2u : 16u;
        (*sc).vars = (VexLocalVar*) VexCompilerArena_grow(
            (*sc).arena,
            (*sc).vars,
            (*sc).cap * sizeof(VexLocalVar),
            next * sizeof(VexLocalVar));
        (*sc).cap = next;
    }

    VexLocalVar entry;
    entry.name = name;
    entry.typeName = typeName;
    entry.isSlice = isSlice;
    entry.state = VEX_LIVE_ALIVE;
    entry.isFinal = isFinal;
    entry.isAtomic = isAtomic;
    entry.isNullKnown = isNullKnown;
    entry.isNotNull = isNotNull;
    entry.liveGroupId = groupId > 0u ? groupId : VexScope_nextGroup(sc);
    entry.declLine = line;
    entry.deconLine = 0u;
    (*sc).vars[(*sc).count] = entry;
    (*sc).count = (*sc).count + 1u;
}

static fn VexScope_markGroupDeconstructed(VexScope *sc, u32 groupId, u32 line)
{
    for (bytes i = 0u; i < (*sc).count; i++) {
        if ((*sc).vars[i].liveGroupId == groupId) {
            (*sc).vars[i].state = VEX_LIVE_DECONSTRUCTED;
            (*sc).vars[i].deconLine = line;
        }
    }
}

static readonly VexFile *VexCheck_findClass(readonly VexFile *files, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equals(files[i].className, name)) {
            return &files[i];
        }
    }
    return nullptr;
}

static readonly VexEnumDecl *VexCheck_findEnum(readonly VexFile *files, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        for (bytes e = 0u; e < files[i].enumCount; e++) {
            if (VexStr_equals(files[i].enums[e].name, name)) {
                return &files[i].enums[e];
            }
        }
    }
    return nullptr;
}

static readonly VexMethod *VexCheck_findMethod(readonly VexFile *cls, VexStr name)
{
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            return m;
        }
    }
    return nullptr;
}

static bool VexCheck_isBuiltinTypeName(VexStr name)
{
    return VexStr_equalsC(name, "u8") || VexStr_equalsC(name, "u16") ||
           VexStr_equalsC(name, "u32") || VexStr_equalsC(name, "u64") ||
           VexStr_equalsC(name, "u128") || VexStr_equalsC(name, "i8") ||
           VexStr_equalsC(name, "i16") || VexStr_equalsC(name, "i32") ||
           VexStr_equalsC(name, "i64") || VexStr_equalsC(name, "i128") ||
           VexStr_equalsC(name, "b16") || VexStr_equalsC(name, "f16") ||
           VexStr_equalsC(name, "f32") || VexStr_equalsC(name, "f64") ||
           VexStr_equalsC(name, "bool") || VexStr_equalsC(name, "bytes") ||
           VexStr_equalsC(name, "utf8") || VexStr_equalsC(name, "string") ||
           VexStr_equalsC(name, "any") || VexStr_equalsC(name, "chars");
}

static bool VexCheck_isTypeName(VexScope *sc, VexStr name)
{
    if (name.len == 0u || VexScope_find(sc, name) != nullptr) {
        return false;
    }
    if (VexCheck_isBuiltinTypeName(name)) {
        return true;
    }
    if (VexCheck_findClass((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], name)) {
                return true;
            }
        }
    }
    return false;
}

static readonly VexField *VexCheck_findField(readonly VexScope *sc, readonly VexFile *cls, VexStr name)
{
    readonly VexFile *cur = cls;
    u32 depth = 0u;
    while (cur && depth < 16u) {
        for (bytes i = 0u; i < (*cur).fieldCount; i++) {
            if (VexStr_equals((*cur).fields[i].name, name)) {
                return &(*cur).fields[i];
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = VexCheck_findClass((*sc).files, (*sc).fileCount, (*cur).parentName);
        depth = depth + 1u;
    }
    return nullptr;
}

static bool VexCheck_isClassTypeName(VexScope *sc, VexStr typeName)
{
    if (typeName.len == 0u ||
        VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "chars") ||
        VexStr_equalsC(typeName, "Class")) {
        return false;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    return cls && (*cls).hasStruct;
}

static bool VexCheck_isClassInstanceExpr(VexScope *sc, readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_IDENT) {
        return false;
    }
    VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
    if (!v || (*v).isSlice) {
        return false;
    }
    return VexCheck_isClassTypeName(sc, (*v).typeName);
}

static bool VexCheck_exprIsAtomic(VexScope *sc, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CAST && (*e).as.cast.isAtomicCast) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
        if (v && (*v).isAtomic) {
            return true;
        }
    }
    return false;
}

typedef struct VexInferredType {
    VexStr name;
    bool   isSlice;
    bool   isLiteral;
    bool   isKnown;
} VexInferredType;

static VexInferredType VexCheck_inferType(VexScope *sc, readonly VexExpr *e)
{
    VexInferredType t;
    memset(&t, 0, sizeof(VexInferredType));
    if (!e) {
        return t;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
            t.name = VexStr_fromC("int_lit");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_FLOAT:
            t.name = VexStr_fromC("float_lit");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_STRING:
            t.name = VexStr_fromC("string");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_CHAR:
            t.name = VexStr_fromC("utf8");
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        case VEX_EXPR_BOOL:
            t.name = VexStr_fromC("bool");
            t.isKnown = true;
            return t;
        case VEX_EXPR_NULL:
            t.name = VexStr_fromC("null");
            t.isKnown = true;
            return t;
        case VEX_EXPR_EMPTY_BLOCK:
            t.name = VexStr_fromC("empty_block");
            t.isKnown = true;
            return t;
        case VEX_EXPR_INDEX:
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit)) {
                t.name = (*(*e).as.index.object).as.lit;
                t.isSlice = true;
                t.isKnown = true;
            }
            return t;
        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                t.name = (*v).typeName;
                t.isSlice = (*v).isSlice;
                t.isKnown = (*v).typeName.len > 0u;
            }
            return t;
        }
        case VEX_EXPR_SLICE:
            return VexCheck_inferType(sc, (*e).as.slice.object);
        case VEX_EXPR_CAST:
            if (!(*e).as.cast.isAtomicCast && !(*e).as.cast.isDiscard && (*e).as.cast.typeName.len > 0u) {
                t.name = (*e).as.cast.typeName;
                t.isSlice = (*e).as.cast.isSlice;
                t.isKnown = true;
            }
            return t;
        case VEX_EXPR_BINARY:
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                t.name = VexStr_fromC("f64");
                t.isKnown = true;
                return t;
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ ||
                (*e).as.binary.op == VEX_TOK_LT || (*e).as.binary.op == VEX_TOK_LTE ||
                (*e).as.binary.op == VEX_TOK_GT || (*e).as.binary.op == VEX_TOK_GTE ||
                (*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                t.name = VexStr_fromC("bool");
                t.isKnown = true;
                return t;
            }
            return VexCheck_inferType(sc, (*e).as.binary.left);
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr cal = (*(*e).as.call.callee).as.lit;
                if (VexStr_equalsC(cal, "chars") && (*e).as.call.argCount == 1u) {
                    t.name = VexStr_fromC("chars");
                    t.isKnown = true;
                    return t;
                }
                readonly VexFile *ctorCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                if (ctorCls && (*ctorCls).hasStruct) {
                    t.name = (*ctorCls).className;
                    t.isKnown = true;
                    return t;
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                VexStr mname = (*(*e).as.call.callee).as.member.field;
                if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                    if (VexStr_equalsC((*obj).as.lit, "Array") &&
                        VexStr_equalsC(mname, "copy") &&
                        (*e).as.call.argCount == 1u) {
                        return VexCheck_inferType(sc, (*e).as.call.args[0]);
                    }
                    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                    if (cls) {
                        readonly VexMethod *m = VexCheck_findMethod(cls, mname);
                        if (m && (*m).returnType.len > 0u) {
                            t.name = (*m).returnType;
                            t.isSlice = (*m).returnIsSlice;
                            t.isKnown = true;
                            return t;
                        }
                    }
                }
            }
            return t;
        default:
            return t;
    }
}

static bool VexCheck_typesCompatible(VexStr dstTy, bool dstSlice, VexInferredType src)
{
    if (!src.isKnown || dstTy.len == 0u) {
        return true;
    }
    if (VexStr_equalsC(dstTy, "any") || VexStr_equalsC(src.name, "any")) {
        return true;
    }
    if (VexStr_equalsC(src.name, "null")) {
        return true;
    }
    if (VexStr_equalsC(src.name, "empty_block")) {
        return dstSlice || VexStr_equalsC(dstTy, "chars");
    }
    if (dstSlice || src.isSlice) {
        return dstSlice == src.isSlice && VexStr_equals(dstTy, src.name);
    }
    if (VexStr_equalsC(dstTy, "chars")) {
        return VexStr_equalsC(src.name, "chars") ||
               (src.isLiteral && VexStr_equalsC(src.name, "string"));
    }
    if (VexStr_equalsC(dstTy, "string")) {
        return VexStr_equalsC(src.name, "string");
    }
    if (VexStr_equalsC(src.name, "int_lit")) {
        return VexCheck_isIntType(dstTy) || VexCheck_isFloatType(dstTy);
    }
    if (VexStr_equalsC(src.name, "float_lit")) {
        return VexCheck_isFloatType(dstTy);
    }
    return VexStr_equals(dstTy, src.name);
}

static fn VexCheck_stmts(VexScope *sc, VexStmt *readonly *stmts, bytes count);

static fn VexCheck_exprLiveness(VexScope *sc, readonly VexExpr *e)
{
    if (!e) {
        return;
    }

    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v && (*v).state == VEX_LIVE_DECONSTRUCTED) {
                fprintf(stderr,
                        "%s:%u:%u: lifetime error [UAF]: use of '%.*s' after deconstruct (deconstructed at line %u)\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*v).name.len, (*v).name.data, (*v).deconLine);
                (*sc).hadError = true;
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexCheck_exprLiveness(sc, (*e).as.member.object);
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*(*e).as.member.object).as.lit);
                if (v && (*v).isNullKnown && !VexStr_equalsC((*e).as.member.field, "len")) {
                    fprintf(stderr,
                            "%s:%u:%u: nullability error [NULL]: dereference of provably null handle '%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*v).name.len, (*v).name.data);
                    (*sc).hadError = true;
                }
            }
            break;

        case VEX_EXPR_INDEX:
            if ((*sc).inHotcode && (*e).as.index.object &&
                (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit)) {
                fprintf(stderr,
                        "%s:%u:%u: hotcode error [HOT]: cannot allocate block '%.*s[]' inside #hotcode function\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*(*e).as.index.object).as.lit.len, (*(*e).as.index.object).as.lit.data);
                (*sc).hadError = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.index.object);
            VexCheck_exprLiveness(sc, (*e).as.index.index);
            break;

        case VEX_EXPR_SLICE:
            VexCheck_exprLiveness(sc, (*e).as.slice.object);
            VexCheck_exprLiveness(sc, (*e).as.slice.start);
            VexCheck_exprLiveness(sc, (*e).as.slice.end);
            break;

        case VEX_EXPR_CAST:
            if ((*e).as.cast.isDiscard &&
                (!(*e).as.cast.operand || (*(*e).as.cast.operand).kind != VEX_EXPR_CALL)) {
                fprintf(stderr,
                        "%s:%u:%u: discard error [DISCARD]: (discard) can only discard a function call return value\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.cast.operand);
            break;

        case VEX_EXPR_TERNARY:
            VexCheck_exprLiveness(sc, (*e).as.ternary.cond);
            VexCheck_exprLiveness(sc, (*e).as.ternary.thenExpr);
            VexCheck_exprLiveness(sc, (*e).as.ternary.elseExpr);
            break;

        case VEX_EXPR_LAMBDA: {
            VexScope lamSc;
            lamSc.arena = (*sc).arena;
            lamSc.files = (*sc).files;
            lamSc.fileCount = (*sc).fileCount;
            lamSc.currentFile = (*sc).currentFile;
            lamSc.currentMethod = (*sc).currentMethod;
            lamSc.inHotcode = (*sc).inHotcode;
            lamSc.vars = nullptr;
            lamSc.count = 0u;
            lamSc.cap = 0u;
            lamSc.filename = (*sc).filename;
            lamSc.loopDepth = 0u;
            lamSc.nextGroupId = (*sc).nextGroupId;
            lamSc.hadError = false;
            for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                VexScope_add(&lamSc,
                             (*e).as.lambda.params[p].name,
                             (*e).as.lambda.params[p].typeName,
                             (*e).as.lambda.params[p].isSlice,
                             (*e).as.lambda.params[p].isFinal,
                             (*e).as.lambda.params[p].isAtomic,
                             (*e).as.lambda.params[p].isNotNull,
                             false, 0u,
                             (*e).as.lambda.params[p].line);
            }
            VexCheck_stmts(&lamSc, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            (*sc).nextGroupId = lamSc.nextGroupId;
            if (lamSc.hadError) {
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            VexCheck_exprLiveness(sc, op);
            if (op && (*op).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*op).as.lit);
                if (v && (*v).isFinal) {
                    fprintf(stderr,
                            "%s:%u:%u: qualifier error [FINAL]: cannot mutate final variable '%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*v).name.len, (*v).name.data);
                    (*sc).hadError = true;
                }
            }
            break;
        }

        case VEX_EXPR_CALL: {
            if ((*sc).inHotcode && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    readonly VexFile *targetCls = VexCheck_findClass(
                        (*sc).files, (*sc).fileCount, (*(*e).as.call.callee).as.lit);
                    if (targetCls && (*targetCls).hasStruct) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot allocate '%.*s' inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*targetCls).className.len, (*targetCls).className.data);
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC((*(*e).as.call.callee).as.lit, "chars") &&
                               (*e).as.call.argCount == 1u) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot allocate 'chars' inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col);
                        (*sc).hadError = true;
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                           VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Console") &&
                           (VexStr_equalsC((*(*e).as.call.callee).as.member.field, "print") ||
                            VexStr_equalsC((*(*e).as.call.callee).as.member.field, "throw"))) {
                    fprintf(stderr,
                            "%s:%u:%u: hotcode error [HOT]: cannot call Console.%.*s inside #hotcode function\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*(*e).as.call.callee).as.member.field.len,
                            (*(*e).as.call.callee).as.member.field.data);
                    (*sc).hadError = true;
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                           VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Array") &&
                           VexStr_equalsC((*(*e).as.call.callee).as.member.field, "copy")) {
                    fprintf(stderr,
                            "%s:%u:%u: hotcode error [HOT]: cannot allocate block copy inside #hotcode function\n",
                            (*sc).filename, (*e).line, (*e).col);
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.call.callee) {
                readonly VexFile *cls = nullptr;
                VexStr mname;
                memset(&mname, 0, sizeof(VexStr));
                if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
                    readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                    mname = (*(*e).as.call.callee).as.member.field;
                    if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                        cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    cls = (*sc).currentFile;
                    mname = (*(*e).as.call.callee).as.lit;
                }
                if (cls && mname.len > 0u) {
                    readonly VexMethod *m = VexCheck_findMethod(cls, mname);
                    if (m) {
                        for (bytes a = 0u; a < (*e).as.call.argCount && a < (*m).paramCount; a++) {
                            if ((*m).params[a].isNotNull) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argNull = arg && (*arg).kind == VEX_EXPR_NULL;
                                if (!argNull && arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isNullKnown) {
                                        argNull = true;
                                    }
                                }
                                if (argNull) {
                                    fprintf(stderr,
                                            "%s:%u:%u: nullability error [NULL]: passing null to #notnull parameter '%.*s'\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*m).params[a].name.len, (*m).params[a].name.data);
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                }
            }
            VexCheck_exprLiveness(sc, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexCheck_exprLiveness(sc, (*e).as.call.args[i]);
            }
            break;
        }

        case VEX_EXPR_UNARY:
            VexCheck_exprLiveness(sc, (*e).as.unary.operand);
            break;

        case VEX_EXPR_BINARY:
            VexCheck_exprLiveness(sc, (*e).as.binary.left);
            VexCheck_exprLiveness(sc, (*e).as.binary.right);
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ) {
                bool lClass = VexCheck_isClassInstanceExpr(sc, (*e).as.binary.left);
                bool rClass = VexCheck_isClassInstanceExpr(sc, (*e).as.binary.right);
                if (lClass && rClass) {
                    fprintf(stderr,
                            "%s:%u:%u: equality error [EQ]: cannot compare class instances with '==' or '!='; use Class.equals(a, b)\n",
                            (*sc).filename, (*e).line, (*e).col);
                    (*sc).hadError = true;
                }
            }
            break;

        default:
            break;
    }
}

static fn VexCheck_switchExhaustive(VexScope *sc, readonly VexStmt *s)
{
    readonly VexExpr *swExpr = (*s).as.switchStmt.expr;
    if (!swExpr || (*swExpr).kind != VEX_EXPR_IDENT) {
        return;
    }
    VexLocalVar *v = VexScope_find(sc, (*swExpr).as.lit);
    if (!v || (*v).typeName.len == 0u) {
        return;
    }
    readonly VexEnumDecl *ed = VexCheck_findEnum((*sc).files, (*sc).fileCount, (*v).typeName);
    if (!ed) {
        return;
    }
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            return;
        }
    }
    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
        VexStr vname = (*ed).variants[vi];
        bool covered = false;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            readonly VexExpr *val = (*s).as.switchStmt.cases[c].value;
            if (val && (*val).kind == VEX_EXPR_MEMBER && VexStr_equals((*val).as.member.field, vname)) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            fprintf(stderr,
                    "%s:%u:%u: switch error [SWITCH]: non-exhaustive switch on enum '%.*s' (missing '%.*s.%.*s')\n",
                    (*sc).filename, (*s).line, (*s).col,
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) vname.len, vname.data);
            (*sc).hadError = true;
        }
    }
}

static fn VexCheck_checkLoopBody(VexScope *sc, VexStmt *readonly *body, bytes bodyCount)
{
    bytes snapN = (*sc).count;
    VexLiveState *before = nullptr;
    if (snapN > 0u) {
        before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
        for (bytes k = 0u; k < snapN; k++) {
            before[k] = (*sc).vars[k].state;
        }
    }
    (*sc).loopDepth = (*sc).loopDepth + 1u;
    VexCheck_stmts(sc, body, bodyCount);
    bool anyNewlyFreed = false;
    for (bytes k = 0u; k < snapN; k++) {
        if (before[k] == VEX_LIVE_ALIVE && (*sc).vars[k].state == VEX_LIVE_DECONSTRUCTED) {
            anyNewlyFreed = true;
        }
    }
    if (anyNewlyFreed && !(*sc).hadError) {
        VexCheck_stmts(sc, body, bodyCount);
    }
    (*sc).loopDepth = (*sc).loopDepth - 1u;
}

static fn VexCheck_stmts(VexScope *sc, VexStmt *readonly *stmts, bytes count)
{
    bytes savedCount = (*sc).count;
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if (VexCheck_isReservedPrimitive((*s).as.varDecl.varName)) {
                    fprintf(stderr,
                            "%s:%u:%u: lexical error [LEX-004]: variable '%.*s' shadows reserved primitive type\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    (*sc).hadError = true;
                }
                if ((*sc).inHotcode && VexStr_equalsC((*s).as.varDecl.typeName, "chars") &&
                    (*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_STRING) {
                    fprintf(stderr,
                            "%s:%u:%u: hotcode error [HOT]: cannot allocate chars literal inside #hotcode function\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                if ((*s).as.varDecl.isAtomic && (*s).as.varDecl.init &&
                    !VexCheck_exprIsAtomic(sc, (*s).as.varDecl.init)) {
                    fprintf(stderr,
                            "%s:%u:%u: atomic error [ATOMIC]: initializing atomic '%.*s' from non-atomic value requires '(atomic)' cast\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    (*sc).hadError = true;
                }
                if ((*s).as.varDecl.init) {
                    VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.varDecl.init);
                    if (!VexCheck_typesCompatible((*s).as.varDecl.typeName, (*s).as.varDecl.isSlice, rhsTy)) {
                        fprintf(stderr,
                                "%s:%u:%u: type error [CAST]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                                (*s).as.varDecl.isSlice ? "[]" : "",
                                (i32) rhsTy.name.len, rhsTy.name.data,
                                rhsTy.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                }
                u32 groupId = 0u;
                bool initNull = false;
                if (!(*s).as.varDecl.init && !(*s).as.varDecl.isSlice &&
                    VexCheck_isClassTypeName(sc, (*s).as.varDecl.typeName)) {
                    initNull = true;
                } else if ((*s).as.varDecl.init) {
                    if ((*(*s).as.varDecl.init).kind == VEX_EXPR_NULL) {
                        initNull = true;
                    } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *srcVar = VexScope_find(sc, (*(*s).as.varDecl.init).as.lit);
                        if (srcVar && ((*srcVar).isSlice ||
                                       VexStr_equalsC((*srcVar).typeName, "chars") ||
                                       VexCheck_isClassTypeName(sc, (*srcVar).typeName))) {
                            groupId = (*srcVar).liveGroupId;
                            initNull = (*srcVar).isNullKnown;
                        }
                    }
                }
                VexScope_add(sc,
                             (*s).as.varDecl.varName,
                             (*s).as.varDecl.typeName,
                             (*s).as.varDecl.isSlice,
                             (*s).as.varDecl.isFinal,
                             (*s).as.varDecl.isAtomic,
                             false, initNull, groupId,
                             (*s).line);
                break;
            }

            case VEX_STMT_ASSIGN:
                VexCheck_exprLiveness(sc, (*s).as.assign.value);
                if ((*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*(*s).as.assign.target).as.lit);
                    if (v) {
                        if ((*v).isFinal) {
                            fprintf(stderr,
                                    "%s:%u:%u: qualifier error [FINAL]: cannot reassign final variable '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
                            (*sc).hadError = true;
                        }
                        if ((*v).isAtomic && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic(sc, (*s).as.assign.value)) {
                            fprintf(stderr,
                                    "%s:%u:%u: atomic error [ATOMIC]: assigning non-atomic value to atomic '%.*s' requires '(atomic)' cast\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
                            (*sc).hadError = true;
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                            if (!VexCheck_typesCompatible((*v).typeName, (*v).isSlice, rhsTy)) {
                                fprintf(stderr,
                                        "%s:%u:%u: type error [CAST]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) (*v).typeName.len, (*v).typeName.data,
                                        (*v).isSlice ? "[]" : "",
                                        (i32) rhsTy.name.len, rhsTy.name.data,
                                        rhsTy.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                            (*v).state = VEX_LIVE_ALIVE;
                            (*v).deconLine = 0u;
                            (*v).liveGroupId = VexScope_nextGroup(sc);
                            (*v).isNullKnown = (*s).as.assign.value &&
                                               (*(*s).as.assign.value).kind == VEX_EXPR_NULL;
                        } else {
                            VexCheck_exprLiveness(sc, (*s).as.assign.target);
                        }
                    } else {
                        VexCheck_exprLiveness(sc, (*s).as.assign.target);
                    }
                } else {
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_MEMBER &&
                        (*(*s).as.assign.target).as.member.object &&
                        (*(*(*s).as.assign.target).as.member.object).kind == VEX_EXPR_SELF &&
                        (*sc).currentFile &&
                        (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
                        VexStr fName = (*(*s).as.assign.target).as.member.field;
                        for (bytes fi = 0u; fi < (*(*sc).currentFile).fieldCount; fi++) {
                            if (VexStr_equals((*(*sc).currentFile).fields[fi].name, fName) &&
                                (*(*sc).currentFile).fields[fi].isFinal) {
                                fprintf(stderr,
                                        "%s:%u:%u: qualifier error [FINAL]: cannot mutate final field '%.*s' outside construct\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) fName.len, fName.data);
                                (*sc).hadError = true;
                            }
                        }
                    }
                    VexCheck_exprLiveness(sc, (*s).as.assign.target);
                }
                break;

            case VEX_STMT_RETURN:
                if ((*sc).currentMethod && (*(*sc).currentMethod).isNotNull &&
                    (*s).as.ret.value && (*(*s).as.ret.value).kind == VEX_EXPR_NULL) {
                    fprintf(stderr,
                            "%s:%u:%u: nullability error [NULL]: returning null from #notnull method '%.*s'\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*(*sc).currentMethod).name.len, (*(*sc).currentMethod).name.data);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.ret.value);
                break;

            case VEX_STMT_DECONSTRUCT: {
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*tgt).as.lit);
                    if (v) {
                        bool isBlockOrChars = (*v).isSlice || VexStr_equalsC((*v).typeName, "chars");
                        if (!isBlockOrChars && !VexCheck_isClassTypeName(sc, (*v).typeName)) {
                            fprintf(stderr,
                                    "%s:%u:%u: lifetime error [LIFE]: deconstruct(obj) accepts class handles or blocks only, not '%.*s%s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).typeName.len, (*v).typeName.data,
                                    (*v).isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        } else if ((*v).state == VEX_LIVE_DECONSTRUCTED) {
                            fprintf(stderr,
                                    "%s:%u:%u: lifetime error [DOUBLE-FREE]: '%.*s' was already deconstructed at line %u\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data, (*v).deconLine);
                            (*sc).hadError = true;
                        } else {
                            VexScope_markGroupDeconstructed(sc, (*v).liveGroupId, (*s).line);
                        }
                    } else {
                        fprintf(stderr,
                                "%s:%u:%u: lifetime error [LIFE]: cannot deconstruct unknown variable '%.*s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        (*sc).hadError = true;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                           (*tgt).as.member.object &&
                           (*(*tgt).as.member.object).kind == VEX_EXPR_SELF &&
                           (*sc).currentFile) {
                    readonly VexField *fld = VexCheck_findField(sc, (*sc).currentFile, (*tgt).as.member.field);
                    if (!fld) {
                        fprintf(stderr,
                                "%s:%u:%u: lifetime error [LIFE]: unknown field 'self.%.*s' in deconstruct(...)\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data);
                        (*sc).hadError = true;
                    } else if (!(*fld).isSlice &&
                               !VexStr_equalsC((*fld).typeName, "chars") &&
                               !VexCheck_isClassTypeName(sc, (*fld).typeName)) {
                        fprintf(stderr,
                                "%s:%u:%u: lifetime error [LIFE]: deconstruct(self.%.*s) accepts class handles or blocks only, not '%.*s%s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data,
                                (i32) (*fld).typeName.len, (*fld).typeName.data,
                                (*fld).isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                } else {
                    fprintf(stderr,
                            "%s:%u:%u: lifetime error [LIFE]: deconstruct(...) requires a class handle or block variable\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
                }
                break;
            }

            case VEX_STMT_IF: {
                VexCheck_exprLiveness(sc, (*s).as.ifStmt.cond);
                bytes snapN = (*sc).count;
                VexLiveState *before = nullptr;
                VexLiveState *afterThen = nullptr;
                bool *beforeNull = nullptr;
                if (snapN > 0u) {
                    before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    afterThen = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    beforeNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    for (bytes k = 0u; k < snapN; k++) {
                        before[k] = (*sc).vars[k].state;
                        beforeNull[k] = (*sc).vars[k].isNullKnown;
                    }
                }
                if ((*s).as.ifStmt.cond && (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BINARY &&
                    (*(*s).as.ifStmt.cond).as.binary.op == VEX_TOK_NEQ &&
                    (*(*s).as.ifStmt.cond).as.binary.left &&
                    (*(*(*s).as.ifStmt.cond).as.binary.left).kind == VEX_EXPR_IDENT &&
                    (*(*s).as.ifStmt.cond).as.binary.right &&
                    (*(*(*s).as.ifStmt.cond).as.binary.right).kind == VEX_EXPR_NULL) {
                    VexLocalVar *nv = VexScope_find(sc, (*(*(*s).as.ifStmt.cond).as.binary.left).as.lit);
                    if (nv) {
                        (*nv).isNullKnown = false;
                    }
                }
                VexCheck_stmts(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                for (bytes k = 0u; k < snapN; k++) {
                    afterThen[k] = (*sc).vars[k].state;
                    (*sc).vars[k].state = before[k];
                    (*sc).vars[k].isNullKnown = beforeNull[k];
                }
                VexCheck_stmts(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                for (bytes k = 0u; k < snapN; k++) {
                    if (afterThen[k] == VEX_LIVE_DECONSTRUCTED) {
                        (*sc).vars[k].state = VEX_LIVE_DECONSTRUCTED;
                    }
                }
                break;
            }

            case VEX_STMT_WHILE:
            case VEX_STMT_DO_WHILE:
                VexCheck_exprLiveness(sc, (*s).as.whileStmt.cond);
                VexCheck_checkLoopBody(sc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;

            case VEX_STMT_FOR_C: {
                bytes loopSaved = (*sc).count;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexCheck_exprLiveness(sc, (*s).as.forC.inits[k].init);
                    VexScope_add(sc,
                                 (*s).as.forC.inits[k].varName,
                                 (*s).as.forC.inits[k].typeName,
                                 (*s).as.forC.inits[k].isSlice,
                                 false, false, false, false, 0u, (*s).line);
                }
                VexCheck_exprLiveness(sc, (*s).as.forC.cond);
                VexCheck_exprLiveness(sc, (*s).as.forC.step);
                VexCheck_checkLoopBody(sc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                bytes loopSaved = (*sc).count;
                VexCheck_exprLiveness(sc, (*s).as.forIn.iterable);
                VexScope_add(sc, (*s).as.forIn.varName, (*s).as.forIn.typeName,
                             (*s).as.forIn.isSlice, false, false, false, false, 0u, (*s).line);
                VexCheck_checkLoopBody(sc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_SWITCH:
                VexCheck_exprLiveness(sc, (*s).as.switchStmt.expr);
                VexCheck_switchExhaustive(sc, s);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    VexCheck_exprLiveness(sc, (*s).as.switchStmt.cases[c].value);
                    VexCheck_stmts(sc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;

            case VEX_STMT_BREAK:
            case VEX_STMT_CONTINUE:
                if ((*sc).loopDepth == 0u) {
                    fprintf(stderr,
                            "%s:%u:%u: control-flow error [CTRL]: '%s' is only valid inside a loop\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (*s).kind == VEX_STMT_BREAK ? "break" : "continue");
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_ASM:
                break;

            case VEX_STMT_PUSH_CONTEXT:
                VexCheck_exprLiveness(sc, (*s).as.pushCtx.arenaExpr);
                VexCheck_stmts(sc, (*s).as.pushCtx.body, (*s).as.pushCtx.bodyCount);
                break;

            case VEX_STMT_EXPR:
                VexCheck_exprLiveness(sc, (*s).as.exprStmt.expr);
                break;

            case VEX_STMT_BLOCK:
                VexCheck_stmts(sc, (*s).as.block.stmts, (*s).as.block.count);
                break;
        }
    }
    (*sc).count = savedCount;
}

static bool VexCheck_filenameMatchesClass(string path, VexStr className)
{
    string slash = strrchr(path, '/');
    string base = slash ? slash + 1 : path;
    string dot = strrchr(base, '.');
    bytes stemLen = dot ? (bytes) (dot - base) : strlen(base);
    if (stemLen >= 4u && memcmp(base, "err_", 4u) == 0) {
        return true;
    }
    if (stemLen != className.len) {
        return false;
    }
    return memcmp(base, className.data, stemLen) == 0;
}

static bool VexCheck_samePathCaseInsensitive(string a, string b)
{
    bytes la = strlen(a);
    bytes lb = strlen(b);
    if (la != lb) {
        return false;
    }
    for (bytes i = 0u; i < la; i++) {
        if (tolower((unsigned char) a[i]) != tolower((unsigned char) b[i])) {
            return false;
        }
    }
    return true;
}

static bool VexCheck_packageValidFormat(VexStr pkg)
{
    if (pkg.len == 0u) {
        return true;
    }
    bool segStart = true;
    for (bytes i = 0u; i < pkg.len; i++) {
        char c = pkg.data[i];
        if (c == '.') {
            if (segStart || i + 1u == pkg.len) {
                return false;
            }
            segStart = true;
            continue;
        }
        if (segStart) {
            if (c < 'a' || c > 'z') {
                return false;
            }
            segStart = false;
        } else {
            if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
                return false;
            }
        }
    }
    return true;
}

static bool VexCheck_packageMatchesPath(string path, VexStr pkg)
{
    if (pkg.len == 0u) {
        return true;
    }
    string slash = strrchr(path, '/');
    if (!slash) {
        return true;
    }
    bytes dirLen = (bytes) (slash - path);
    if (dirLen >= 6u && memcmp(path + dirLen - 6u, "corpus", 6u) == 0) {
        return true;
    }
    if (dirLen >= 4u && memcmp(path + dirLen - 4u, "test", 4u) == 0) {
        return true;
    }
    if (dirLen < pkg.len) {
        return false;
    }
    bytes start = dirLen - pkg.len;
    if (start > 0u && path[start - 1u] != '/') {
        return false;
    }
    for (bytes i = 0u; i < pkg.len; i++) {
        char expected = pkg.data[i] == '.' ? '/' : pkg.data[i];
        if (path[start + i] != expected) {
            return false;
        }
    }
    return true;
}

static bool VexCheck_isBuiltinAnnot(VexStr name)
{
    return VexStr_equalsC(name, "override") ||
           VexStr_equalsC(name, "intention") ||
           VexStr_equalsC(name, "overload") ||
           VexStr_equalsC(name, "notnull") ||
           VexStr_equalsC(name, "hotcode") ||
           VexStr_equalsC(name, "packed") ||
           VexStr_equalsC(name, "inline");
}

static fn VexCheck_annotUses(readonly VexFile *files, bytes fileCount, readonly VexFile *f,
                             readonly VexAnnotUse *annots, bytes annotCount, bool *ok)
{
    for (bytes a = 0u; a < annotCount; a++) {
        VexAnnotUse use = annots[a];
        if (use.owner.len > 0u) {
            readonly VexFile *owner = VexCheck_findClass(files, fileCount, use.owner);
            bool found = false;
            if (owner) {
                for (bytes k = 0u; k < (*owner).annotationCount; k++) {
                    if (VexStr_equals((*owner).annotations[k].name, use.name)) {
                        found = true;
                        break;
                    }
                }
            }
            if (!found) {
                fprintf(stderr, "%s:%u: annotation error [ANNOT]: unknown annotation '#%.*s.%.*s'\n",
                        (*f).filename, use.line,
                        (i32) use.owner.len, use.owner.data,
                        (i32) use.name.len, use.name.data);
                *ok = false;
            }
            continue;
        }
        if (VexCheck_isBuiltinAnnot(use.name)) {
            continue;
        }
        u32 matches = 0u;
        for (bytes imp = 0u; imp < (*f).importCount; imp++) {
            readonly VexFile *ic = VexCheck_findClass(files, fileCount, (*f).imports[imp].className);
            if (!ic) {
                continue;
            }
            for (bytes k = 0u; k < (*ic).annotationCount; k++) {
                if (VexStr_equals((*ic).annotations[k].name, use.name)) {
                    matches = matches + 1u;
                }
            }
        }
        for (bytes k = 0u; k < (*f).annotationCount; k++) {
            if (VexStr_equals((*f).annotations[k].name, use.name)) {
                matches = matches + 1u;
            }
        }
        if (matches > 1u) {
            fprintf(stderr,
                    "%s:%u: annotation error [ANNOT]: ambiguous '#%.*s' across imports; qualify as #ClassName.%.*s\n",
                    (*f).filename, use.line,
                    (i32) use.name.len, use.name.data,
                    (i32) use.name.len, use.name.data);
            *ok = false;
        }
    }
}

/**
 * Validates case-sensitive file/class naming, duplicate directory collisions,
 * package rules, primitive shadowing, annotations, final/atomic qualifiers,
 * exhaustive enum switch, primitive-only ==, #hotcode, #notnull, and UAF/DF.
 * @param arena     compiler arena
 * @param files     array of parsed VexFile units
 * @param fileCount number of files
 * @return true when all checks pass with zero errors
 */
bool vex_check_program(VexCompilerArena *arena, readonly VexFile *files, bytes fileCount)
{
    bool ok = true;

    for (bytes i = 0u; i < fileCount; i++) {
        for (bytes j = i + 1u; j < fileCount; j++) {
            if (VexCheck_samePathCaseInsensitive(files[i].filename, files[j].filename)) {
                fprintf(stderr, "%s: error [NAME]: case-insensitive duplicate file collision with '%s'\n",
                        files[j].filename, files[i].filename);
                ok = false;
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];
        readonly VexFile *parent = nullptr;

        if (!VexCheck_filenameMatchesClass((*f).filename, (*f).className)) {
            fprintf(stderr, "%s: error [NAME]: filename must match class '%.*s' case-sensitively\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }

        if (VexCheck_isReservedPrimitive((*f).className)) {
            fprintf(stderr, "%s: lexical error [LEX-004]: class '%.*s' shadows reserved primitive type\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }

        if (!VexCheck_packageValidFormat((*f).packageName)) {
            fprintf(stderr, "%s: package error [PKG]: invalid #package format '%.*s'\n",
                    (*f).filename, (i32) (*f).packageName.len, (*f).packageName.data);
            ok = false;
        } else if (!VexCheck_packageMatchesPath((*f).filename, (*f).packageName)) {
            fprintf(stderr, "%s: package error [PKG]: #package '%.*s' does not match directory path\n",
                    (*f).filename, (i32) (*f).packageName.len, (*f).packageName.data);
            ok = false;
        }

        for (bytes imp = 0u; imp < (*f).importCount; imp++) {
            for (bytes j = imp + 1u; j < (*f).importCount; j++) {
                if (VexStr_equals((*f).imports[imp].path, (*f).imports[j].path)) {
                    fprintf(stderr, "%s:%u: package error [PKG]: duplicate #import '%.*s'\n",
                            (*f).filename, (*f).imports[j].line,
                            (i32) (*f).imports[j].path.len, (*f).imports[j].path.data);
                    ok = false;
                }
            }
        }

        VexCheck_annotUses(files, fileCount, f, (*f).annots, (*f).annotCount, &ok);

        if ((*f).parentName.len > 0u) {
            parent = VexCheck_findClass(files, fileCount, (*f).parentName);
            if (!parent) {
                fprintf(stderr, "%s: error: parent class '%.*s' not found in build units\n",
                        (*f).filename, (i32) (*f).parentName.len, (*f).parentName.data);
                ok = false;
            } else if ((*parent).isFinal) {
                fprintf(stderr, "%s: error [FINAL]: cannot inherit from final class '%.*s'\n",
                        (*f).filename, (i32) (*parent).className.len, (*parent).className.data);
                ok = false;
            }
        }

        if ((*f).inheritsStruct && (*f).parentName.len == 0u) {
            fprintf(stderr, "%s: error: 'inherits' inside struct requires a parent class\n",
                    (*f).filename);
            ok = false;
        }

        for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
            if (VexCheck_isReservedPrimitive((*f).fields[fi].name)) {
                fprintf(stderr, "%s:%u: lexical error [LEX-004]: field '%.*s' shadows reserved primitive\n",
                        (*f).filename, (*f).fields[fi].line,
                        (i32) (*f).fields[fi].name.len, (*f).fields[fi].name.data);
                ok = false;
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            VexCheck_annotUses(files, fileCount, f, (*meth).annots, (*meth).annotCount, &ok);
            if ((*meth).isIntrinsic) {
                continue;
            }

            if ((*meth).isOverride) {
                if (!parent) {
                    fprintf(stderr, "%s:%u: error: #override on '%.*s' without a parent class\n",
                            (*f).filename, (*meth).line, (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                } else {
                    readonly VexMethod *pm = VexCheck_findMethod(parent, (*meth).name);
                    if (!pm) {
                        fprintf(stderr, "%s:%u: error: #override '%.*s' not found in parent class '%.*s'\n",
                                (*f).filename, (*meth).line,
                                (i32) (*meth).name.len, (*meth).name.data,
                                (i32) (*parent).className.len, (*parent).className.data);
                        ok = false;
                    } else if ((*pm).isFinal) {
                        fprintf(stderr, "%s:%u: error [FINAL]: cannot #override final method '%.*s' from '%.*s'\n",
                                (*f).filename, (*meth).line,
                                (i32) (*meth).name.len, (*meth).name.data,
                                (i32) (*parent).className.len, (*parent).className.data);
                        ok = false;
                    }
                }
            }

            if ((*meth).isConstruct) {
                for (bytes k = m + 1u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if ((*other).isConstruct &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        fprintf(stderr, "%s:%u: error: duplicate construct(...) with %zu parameter(s)\n",
                                (*f).filename, (*other).line, (*meth).paramCount);
                        ok = false;
                    }
                }
            }

            VexScope sc;
            sc.arena = arena;
            sc.files = files;
            sc.fileCount = fileCount;
            sc.currentFile = f;
            sc.currentMethod = meth;
            sc.inHotcode = (*f).isHotcode || (*meth).isHotcode;
            sc.vars = nullptr;
            sc.count = 0u;
            sc.cap = 0u;
            sc.filename = (*f).filename;
            sc.loopDepth = 0u;
            sc.nextGroupId = 1u;
            sc.hadError = false;

            for (bytes p = 0u; p < (*meth).paramCount; p++) {
                if (!(*meth).params[p].isVariadic) {
                    if (!(*meth).params[p].isSelf && VexCheck_isReservedPrimitive((*meth).params[p].name)) {
                        fprintf(stderr, "%s:%u: lexical error [LEX-004]: param '%.*s' shadows reserved primitive\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) (*meth).params[p].name.len, (*meth).params[p].name.data);
                        ok = false;
                    }
                    VexScope_add(&sc,
                                 (*meth).params[p].name,
                                 (*meth).params[p].typeName,
                                 (*meth).params[p].isSlice,
                                 (*meth).params[p].isFinal,
                                 (*meth).params[p].isAtomic,
                                 (*meth).params[p].isNotNull,
                                 false, 0u,
                                 (*meth).params[p].line);
                }
            }
            VexCheck_stmts(&sc, (*meth).body, (*meth).bodyCount);
            if (sc.hadError) {
                ok = false;
            }
        }
    }

    return ok;
}
