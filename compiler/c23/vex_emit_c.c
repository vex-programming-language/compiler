#include "vex_emit_c.h"

#include <sys/stat.h>

static readonly VexFile *VexEmit_findClass(readonly VexEmitCtx *ctx, VexStr name)
{
    if (!ctx) {
        return nullptr;
    }
    return vex_overseer_find_class((*ctx).overseer, name);
}

static bool VexEmit_isBuiltinIntrinsicClass(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Function") ||
           VexStr_equalsC(name, "ObjC");
}

static u64 VexEmit_classTag(VexStr name)
{
    u64 h = 2166136261u;
    for (bytes i = 0u; i < name.len; i++) {
        h = h ^ (u64) (u8) name.data[i];
        h = h * 16777619u;
    }
    u64 tag = (h ^ (h >> 16u)) & 0xFFFFULL;
    if (tag < 0x0100u) {
        tag = tag + 0x0100u;
    }
    return tag;
}

static bool VexEmit_classHasExternFn(readonly VexFile *cls, VexStr fnName)
{
    for (bytes i = 0u; i < (*cls).externCount; i++) {
        for (bytes j = 0u; j < (*cls).externs[i].fnCount; j++) {
            if (VexStr_equals((*cls).externs[i].fns[j].name, fnName)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexEmit_classHasEnum(readonly VexFile *cls, VexStr enumName)
{
    for (bytes i = 0u; i < (*cls).enumCount; i++) {
        if (VexStr_equals((*cls).enums[i].name, enumName)) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_classHasOwnField(readonly VexFile *cls, VexStr fieldName)
{
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        if (VexStr_equals((*cls).fields[i].name, fieldName)) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_classHasOwnFnField(readonly VexFile *cls, VexStr fieldName)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        if ((*cls).fields[i].isFnField && VexStr_equals((*cls).fields[i].name, fieldName)) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_classHasMethod(readonly VexFile *cls, VexStr name)
{
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            return true;
        }
    }
    return false;
}

static bytes VexEmit_methodOverloadCount(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return 0u;
    }
    bytes n = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            n = n + 1u;
        }
    }
    return n;
}

static bool VexEmit_isHeaderConstExpr(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_STRING:
        case VEX_EXPR_CHAR:
        case VEX_EXPR_BOOL:
            return true;
        case VEX_EXPR_UNARY:
            return VexEmit_isHeaderConstExpr((*e).as.unary.operand);
        case VEX_EXPR_CAST:
            return VexEmit_isHeaderConstExpr((*e).as.cast.operand);
        case VEX_EXPR_BINARY:
            return VexEmit_isHeaderConstExpr((*e).as.binary.left) &&
                   VexEmit_isHeaderConstExpr((*e).as.binary.right);
        default:
            return false;
    }
}

static bool VexEmit_classHasExportedConst(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).modVarCount; i++) {
        readonly VexModuleVar *mv = &(*cls).modVars[i];
        if ((*mv).isFinal && !(*mv).isAtomic && !(*mv).isSlice &&
            (*mv).arrayLen.len == 0u && VexEmit_isHeaderConstExpr((*mv).init) &&
            VexStr_equals((*mv).name, name)) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_classHasClose(readonly VexFile *cls)
{
    if (!cls) {
        return false;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (VexStr_equalsC((*m).name, "close") && (*m).hasSelf && (*m).paramCount == 1u) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_isVecType(VexStr ty)
{
    return VexStr_equalsC(ty, "vec2f") || VexStr_equalsC(ty, "vec3f") || VexStr_equalsC(ty, "vec4f") ||
           VexStr_equalsC(ty, "vec2d") || VexStr_equalsC(ty, "vec3d") || VexStr_equalsC(ty, "vec4d") ||
           VexStr_equalsC(ty, "vec2i") || VexStr_equalsC(ty, "vec3i") || VexStr_equalsC(ty, "vec4i") ||
           VexStr_equalsC(ty, "vec2u") || VexStr_equalsC(ty, "vec3u") || VexStr_equalsC(ty, "vec4u");
}

static VexStr VexEmit_substType(readonly VexEmitCtx *ctx, VexStr ty)
{
    if (!ctx) {
        return ty;
    }
    VexStr out = ty;
    for (bytes i = 0u; i < (*ctx).substCount; i++) {
        if (VexStr_equals((*ctx).substParams[i], ty)) {
            out = (*ctx).substArgs[i];
            break;
        }
    }
    if (out.len > 0u && (*ctx).arena) {
        bytes sep = out.len;
        for (bytes i = 0u; i < out.len; i++) {
            if (out.data[i] == '_') {
                sep = i;
                break;
            }
        }
        if (sep < out.len && sep > 0u) {
            VexStr prefix;
            prefix.data = out.data;
            prefix.len = sep;
            readonly VexFile *pCls = VexEmit_findClass(ctx, prefix);
            if (pCls && !VexStr_equals(prefix, (*pCls).className)) {
                bytes restLen = out.len - sep;
                bytes newLen = (*pCls).className.len + restLen;
                char *buf = (char*) VexCompilerArena_alloc((*ctx).arena, newLen + 1u);
                memcpy(buf, (*pCls).className.data, (*pCls).className.len);
                memcpy(buf + (*pCls).className.len, out.data + sep, restLen);
                buf[newLen] = '\0';
                out.data = buf;
                out.len = newLen;
            }
        }
    }
    return out;
}

static bool VexEmit_isVariadicPackType(readonly VexEmitCtx *ctx, VexStr ty, bytes *outPackIdx)
{
    if (!ctx || !(*ctx).cur || !(*(*ctx).cur).hasVariadicGeneric || (*(*ctx).cur).genericParamCount == 0u) {
        return false;
    }
    bytes packIdx = (*(*ctx).cur).genericParamCount - 1u;
    if (VexStr_equals((*(*ctx).cur).genericParams[packIdx], ty)) {
        if (outPackIdx) {
            *outPackIdx = packIdx;
        }
        return true;
    }
    return false;
}

static VexStr VexEmit_mangleGeneric(VexCompilerArena *arena, VexStr cls,
                                    const VexStr *args, bytes argCount)
{
    bytes total = cls.len;
    for (bytes i = 0u; i < argCount; i++) {
        bool isSl = args[i].len >= 2u &&
                    args[i].data[args[i].len - 2u] == '[' &&
                    args[i].data[args[i].len - 1u] == ']';
        total = total + 1u + (isSl ? (args[i].len - 2u + 6u) : args[i].len);
    }
    char *buf = (char*) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, cls.data, cls.len);
    pos = pos + cls.len;
    for (bytes i = 0u; i < argCount; i++) {
        buf[pos] = '_';
        pos = pos + 1u;
        bool isSl = args[i].len >= 2u &&
                    args[i].data[args[i].len - 2u] == '[' &&
                    args[i].data[args[i].len - 1u] == ']';
        if (isSl) {
            memcpy(buf + pos, args[i].data, args[i].len - 2u);
            pos = pos + args[i].len - 2u;
            memcpy(buf + pos, "_slice", 6u);
            pos = pos + 6u;
        } else {
            memcpy(buf + pos, args[i].data, args[i].len);
            pos = pos + args[i].len;
        }
    }
    buf[pos] = '\0';
    VexStr out;
    out.data = buf;
    out.len = pos;
    return out;
}

static readonly VexEmitLocal *VexEmit_findLocal(readonly VexEmitCtx *ctx, VexStr name)
{
    for (bytes i = (*ctx).localCount; i > 0u; i--) {
        if (VexStr_equals((*ctx).locals[i - 1u].name, name)) {
            return &(*ctx).locals[i - 1u];
        }
    }
    return nullptr;
}

static VexStr VexEmit_findLocalType(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    if (loc) {
        return (*loc).typeName;
    }
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    return empty;
}

static VexStr VexEmit_findLocalMangledType(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    if (loc && (*loc).mangledType.len > 0u) {
        return (*loc).mangledType;
    }
    if (loc) {
        return (*loc).typeName;
    }
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    return empty;
}

static bool VexEmit_isLocalAtomic(readonly VexEmitCtx *ctx, VexStr name)
{
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, name);
    return loc && (*loc).isAtomic;
}

static fn VexEmit_pushLocal(VexEmitCtx *ctx, VexStr name, VexStr typeName,
                            VexStr mangledType, VexStr arrayLen,
                            bool isSlice, bool isAtomic)
{
    if ((*ctx).localCount == (*ctx).localCap) {
        bytes next = (*ctx).localCap > 0u ? (*ctx).localCap * 2u : 16u;
        (*ctx).locals = (VexEmitLocal*) VexCompilerArena_grow(
            (*ctx).arena,
            (*ctx).locals,
            (*ctx).localCap * sizeof(VexEmitLocal),
            next * sizeof(VexEmitLocal));
        (*ctx).localCap = next;
    }
    VexEmitLocal loc;
    memset(&loc, 0, sizeof(VexEmitLocal));
    loc.name = name;
    loc.typeName = typeName;
    loc.mangledType = mangledType;
    loc.arrayLen = arrayLen;
    loc.isSlice = isSlice;
    loc.isAtomic = isAtomic;
    (*ctx).locals[(*ctx).localCount] = loc;
    (*ctx).localCount = (*ctx).localCount + 1u;
}

static bool VexEmit_isStatelessAbstract(readonly VexFile *cls)
{
    return cls && (*cls).isAbstract && !(*cls).hasStruct;
}

static bool VexEmit_isSubclassOf(readonly VexEmitCtx *ctx, VexStr subName, VexStr baseName)
{
    if (!ctx) {
        return false;
    }
    return vex_overseer_is_subclass_of((*ctx).overseer, subName, baseName);
}

static bool VexEmit_isClassHandleType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "string") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "Range") ||
        VexStr_equalsC(ty, "any")) {
        return false;
    }
    readonly VexFile *cls = VexEmit_findClass(ctx, ty);
    return cls && !(*cls).isPrimitive && ((*cls).hasStruct || (*cls).isAbstract);
}

static bool VexEmit_isAggregateZeroType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || VexStr_equalsC(ty, "any")) {
        return true;
    }
    readonly VexFile *cls = VexEmit_findClass(ctx, ty);
    if (cls && (*cls).isPrimitive) {
        return true;
    }
    return VexEmit_isClassHandleType(ctx, ty, false);
}

static VexStr VexEmit_inferExprType(readonly VexEmitCtx *ctx, readonly VexExpr *e, bool *outIsSlice);

static readonly VexField *VexEmit_resolveMemberField(readonly VexEmitCtx *ctx, readonly VexExpr *e,
                                                    VexStr *outMangledType)
{
    if (!e || (*e).kind != VEX_EXPR_MEMBER || !(*e).as.member.object) {
        return nullptr;
    }
    readonly VexExpr *obj = (*e).as.member.object;
    VexStr fldName = (*e).as.member.field;
    readonly VexFile *ownerCls = nullptr;
    if ((*obj).kind == VEX_EXPR_SELF) {
        ownerCls = (*ctx).cur;
    } else if ((*obj).kind == VEX_EXPR_IDENT) {
        VexStr lt = VexEmit_findLocalType(ctx, (*obj).as.lit);
        if (lt.len > 0u) {
            ownerCls = VexEmit_findClass(ctx, lt);
        }
    } else {
        bool objSlice = false;
        VexStr ot = VexEmit_inferExprType(ctx, obj, &objSlice);
        if (!objSlice && ot.len > 0u) {
            ownerCls = VexEmit_findClass(ctx, ot);
        }
    }
    if (!ownerCls) {
        return nullptr;
    }
    readonly VexField *f = vex_overseer_find_field((*ctx).overseer, ownerCls, fldName, nullptr);
    if (f) {
        if (outMangledType) {
            VexStr baseTy = VexEmit_substType(ctx, (*f).typeName);
            readonly VexFile *fCls = VexEmit_findClass(ctx, baseTy);
            if (fCls) {
                baseTy = (*fCls).className;
            }
            if ((*f).genericArgCount > 0u) {
                VexStr subArgs[8];
                bytes n = (*f).genericArgCount < 8u ? (*f).genericArgCount : 8u;
                for (bytes g = 0u; g < n; g++) {
                    subArgs[g] = VexEmit_substType(ctx, (*f).genericArgs[g]);
                }
                *outMangledType = VexEmit_mangleGeneric((*ctx).arena, baseTy, subArgs, n);
            } else {
                *outMangledType = baseTy;
            }
        }
        return f;
    }
    return nullptr;
}

static bool VexEmit_isIntTypeName(VexStr ty)
{
    return VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "i16") ||
           VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "i64") ||
           VexStr_equalsC(ty, "i128") || VexStr_equalsC(ty, "u8") ||
           VexStr_equalsC(ty, "u16") || VexStr_equalsC(ty, "u32") ||
           VexStr_equalsC(ty, "u64") || VexStr_equalsC(ty, "u128") ||
           VexStr_equalsC(ty, "bytes");
}

static bool VexEmit_isFloatTypeName(VexStr ty)
{
    return VexStr_equalsC(ty, "b16") || VexStr_equalsC(ty, "f16") ||
           VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "f64");
}

static readonly VexMethod *VexEmit_findMethod(readonly VexFile *cls, VexStr name)
{
    return vex_overseer_find_method(cls, name);
}

static VexStr VexEmit_inferExprType(readonly VexEmitCtx *ctx, readonly VexExpr *e, bool *outIsSlice);

static readonly VexMethod *VexEmit_resolveMethodOverload(readonly VexEmitCtx *ctx, readonly VexFile *cls,
                                                         VexStr name, bool implicitSelf,
                                                         VexExpr *readonly *args, bytes argCount)
{
    if (!cls) {
        return nullptr;
    }
    readonly VexMethod *first = nullptr;
    bytes count = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            if (!first) {
                first = m;
            }
            count = count + 1u;
        }
    }
    if (count <= 1u) {
        return first;
    }
    readonly VexMethod *best = first;
    i32 bestScore = -100000;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, name)) {
            continue;
        }
        bytes paramOff = (implicitSelf && (*m).hasSelf && (*m).paramCount > 0u) ? 1u : 0u;
        bytes effParams = (*m).paramCount >= paramOff ? ((*m).paramCount - paramOff) : 0u;
        i32 score = 0;
        if (effParams == argCount) {
            score = score + 20;
        } else if ((*m).isVariadic && effParams > 0u && argCount + 1u >= effParams) {
            score = score + 10;
        } else {
            score = score - 50;
        }
        bytes cmpN = argCount < effParams ? argCount : effParams;
        for (bytes a = 0u; a < cmpN; a++) {
            readonly VexParam *pr = &(*m).params[paramOff + a];
            if ((*pr).isVariadic) {
                break;
            }
            bool argSlice = false;
            VexStr argTy = VexEmit_inferExprType(ctx, args[a], &argSlice);
            VexStr paramTy = (*pr).isSelf ? (*cls).className : VexEmit_substType(ctx, (*pr).typeName);
            if (argTy.len > 0u) {
                if (VexStr_equals(paramTy, argTy) && (*pr).isSlice == argSlice) {
                    score = score + 10;
                } else if (!(*pr).isSlice && !argSlice && VexStr_equalsC(argTy, "int_lit") &&
                           (VexEmit_isIntTypeName(paramTy) || VexEmit_isFloatTypeName(paramTy))) {
                    score = score + 4;
                } else if (!(*pr).isSlice && !argSlice && VexStr_equalsC(argTy, "float_lit") &&
                           VexEmit_isFloatTypeName(paramTy)) {
                    score = score + 4;
                } else if (VexStr_equalsC(paramTy, "any")) {
                    score = score + 1;
                } else {
                    score = score - 20;
                }
            }
        }
        if (score > bestScore) {
            bestScore = score;
            best = m;
        }
    }
    return best;
}

static fn VexEmit_emitMethodCName(readonly VexEmitCtx *ctx, FILE *out, VexStr clsName,
                                  readonly VexFile *declCls, readonly VexMethod *m)
{
    fprintf(out, "%.*s_%.*s",
            (i32) clsName.len, clsName.data,
            (i32) (*m).name.len, (*m).name.data);
    if (!declCls || VexEmit_methodOverloadCount(declCls, (*m).name) <= 1u) {
        return;
    }
    fputs("__", out);
    if ((*m).paramCount == 0u) {
        fputs("void", out);
        return;
    }
    for (bytes i = 0u; i < (*m).paramCount; i++) {
        if (i > 0u) {
            fputc('_', out);
        }
        if ((*m).params[i].isSelf) {
            fputs("self", out);
        } else if ((*m).params[i].isFnParam) {
            fputs("fn", out);
        } else if ((*m).params[i].isVariadic) {
            fputs("var", out);
        } else {
            if ((*m).params[i].isSlice) {
                fputs("s_", out);
            }
            VexStr pt = VexEmit_substType(ctx, (*m).params[i].typeName);
            fprintf(out, "%.*s", (i32) pt.len, pt.data);
        }
    }
}

static bool VexEmit_isBuiltinTypeName(VexStr name)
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
           VexStr_equalsC(name, "any") || VexStr_equalsC(name, "enum") || VexEmit_isVecType(name) ||
           VexStr_equalsC(name, "mat2f") || VexStr_equalsC(name, "mat3f") ||
           VexStr_equalsC(name, "mat4f") || VexStr_equalsC(name, "mat2d") ||
           VexStr_equalsC(name, "mat3d") || VexStr_equalsC(name, "mat4d");
}

static bool VexEmit_isBlockInstantiator(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outElemTy)
{
    if (!e || (*e).kind != VEX_EXPR_INDEX || !(*e).as.index.object ||
        (*(*e).as.index.object).kind != VEX_EXPR_IDENT) {
        return false;
    }
    VexStr lit = (*(*e).as.index.object).as.lit;
    if (VexEmit_findLocal(ctx, lit)) {
        return false;
    }
    bool isType = VexEmit_isBuiltinTypeName(lit) || (VexEmit_findClass(ctx, lit) != nullptr);
    if (!isType && (*ctx).cur) {
        for (bytes g = 0u; g < (*(*ctx).cur).genericParamCount; g++) {
            if (VexStr_equals((*(*ctx).cur).genericParams[g], lit)) {
                isType = true;
                break;
            }
        }
    }
    if (!isType) {
        return false;
    }
    if (outElemTy) {
        *outElemTy = VexEmit_substType(ctx, lit);
    }
    return true;
}

static VexStr VexEmit_inferExprType(readonly VexEmitCtx *ctx, readonly VexExpr *e, bool *outIsSlice)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    if (outIsSlice) {
        *outIsSlice = false;
    }
    if (!e) {
        return empty;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
            return VexStr_fromC("int_lit");
        case VEX_EXPR_FLOAT: {
            if ((*e).as.lit.len > 0u) {
                char suf = (*e).as.lit.data[(*e).as.lit.len - 1u];
                if (suf == 'f' || suf == 'F') {
                    return VexStr_fromC("f32");
                }
            }
            return VexStr_fromC("f64");
        }
        case VEX_EXPR_STRING:
            return VexStr_fromC("string");
        case VEX_EXPR_CHAR:
            return VexStr_fromC("utf8");
        case VEX_EXPR_BOOL:
            return VexStr_fromC("bool");
        case VEX_EXPR_SELF:
            return (*ctx).cur ? (*(*ctx).cur).className : empty;
        case VEX_EXPR_IDENT: {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
            if (loc) {
                if (outIsSlice) {
                    *outIsSlice = (*loc).isSlice;
                }
                return VexEmit_substType(ctx, (*loc).typeName);
            }
            if ((*ctx).cur) {
                for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                    if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                        if (outIsSlice) {
                            *outIsSlice = (*(*ctx).cur).modVars[mi].isSlice;
                        }
                        return (*(*ctx).cur).modVars[mi].typeName;
                    }
                }
            }
            return empty;
        }
        case VEX_EXPR_CAST:
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast && (*e).as.cast.typeName.len > 0u) {
                if (outIsSlice) {
                    *outIsSlice = (*e).as.cast.isSlice;
                }
                return VexEmit_substType(ctx, (*e).as.cast.typeName);
            }
            return VexEmit_inferExprType(ctx, (*e).as.cast.operand, outIsSlice);
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*obj).as.lit, "File") &&
                    (VexStr_equalsC(fld, "separator") || VexStr_equalsC(fld, "pathSeparator"))) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("utf8");
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    return VexStr_fromC("string");
                }
            }
            if (VexStr_equalsC(fld, "col")) {
                bool objSlice = false;
                VexStr ot = VexEmit_inferExprType(ctx, obj, &objSlice);
                if (VexStr_equalsC(ot, "mat4f")) { return VexStr_fromC("vec4f"); }
                if (VexStr_equalsC(ot, "mat3f")) { return VexStr_fromC("vec3f"); }
                if (VexStr_equalsC(ot, "mat2f")) { return VexStr_fromC("vec2f"); }
                if (VexStr_equalsC(ot, "mat4d")) { return VexStr_fromC("vec4d"); }
                if (VexStr_equalsC(ot, "mat3d")) { return VexStr_fromC("vec3d"); }
                if (VexStr_equalsC(ot, "mat2d")) { return VexStr_fromC("vec2d"); }
            }
            VexStr mt;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
            if (f) {
                if (outIsSlice) {
                    *outIsSlice = (*f).isSlice;
                }
                return VexEmit_substType(ctx, (*f).typeName);
            }
            return empty;
        }
        case VEX_EXPR_INDEX: {
            VexStr instElem;
            if (VexEmit_isBlockInstantiator(ctx, e, &instElem)) {
                if (outIsSlice) {
                    *outIsSlice = true;
                }
                return instElem;
            }
            bool objSlice = false;
            VexStr ot = VexEmit_inferExprType(ctx, (*e).as.index.object, &objSlice);
            if (ot.len > 0u) {
                if (outIsSlice) {
                    *outIsSlice = false;
                }
                return ot;
            }
            return empty;
        }
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                return VexStr_fromC("bool");
            }
            return VexEmit_inferExprType(ctx, (*e).as.unary.operand, outIsSlice);
        case VEX_EXPR_BINARY:
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                return VexStr_fromC("f64");
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ ||
                (*e).as.binary.op == VEX_TOK_LT || (*e).as.binary.op == VEX_TOK_LTE ||
                (*e).as.binary.op == VEX_TOK_GT || (*e).as.binary.op == VEX_TOK_GTE ||
                (*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                return VexStr_fromC("bool");
            }
            return VexEmit_inferExprType(ctx, (*e).as.binary.left, outIsSlice);
        case VEX_EXPR_TERNARY:
            return VexEmit_inferExprType(ctx, (*e).as.ternary.thenExpr, outIsSlice);
        case VEX_EXPR_VIEW_LIT: {
            if (outIsSlice) {
                *outIsSlice = true;
            }
            if ((*e).as.viewLit.itemCount == 0u) {
                return VexStr_fromC("any");
            }
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(elemTy));
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                bool itemSl = false;
                VexStr it = VexEmit_inferExprType(ctx, (*e).as.viewLit.items[i], &itemSl);
                if (it.len == 0u || itemSl || VexStr_equalsC(it, "any")) {
                    return VexStr_fromC("any");
                }
                if (elemTy.len == 0u) {
                    elemTy = it;
                } else if (!VexStr_equals(elemTy, it)) {
                    return VexStr_fromC("any");
                }
            }
            return elemTy.len > 0u ? elemTy : VexStr_fromC("any");
        }
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            if (!cal) {
                return empty;
            }
            if ((*cal).kind == VEX_EXPR_IDENT) {
                VexStr lit = (*cal).as.lit;
                if (VexStr_equalsC(lit, "String")) {
                    return VexStr_fromC("string");
                }
                if (VexEmit_isVecType(lit)) {
                    return lit;
                }
                readonly VexFile *ctorCls = VexEmit_findClass(ctx, lit);
                if (ctorCls && (*ctorCls).hasStruct) {
                    return (*ctorCls).className;
                }
                readonly VexMethod *sm = VexEmit_resolveMethodOverload(ctx, (*ctx).cur, lit, false,
                                                                       (*e).as.call.args, (*e).as.call.argCount);
                if (sm && (*sm).returnType.len > 0u) {
                    if (outIsSlice) {
                        *outIsSlice = (*sm).returnIsSlice;
                    }
                    return VexEmit_substType(ctx, (*sm).returnType);
                }
            } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                       (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr clsName = (*(*cal).as.member.object).as.lit;
                VexStr fnName = (*cal).as.member.field;
                if ((VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "name")) ||
                    (VexStr_equalsC(clsName, "Function") && (VexStr_equalsC(fnName, "getName") || VexStr_equalsC(fnName, "getFullName"))) ||
                    (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "toString")) ||
                    (VexStr_equalsC(clsName, "String") && VexStr_equalsC(fnName, "parse")) ||
                    (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "readLine")) ||
                    (VexStr_equalsC(clsName, "System") &&
                     (VexStr_equalsC(fnName, "osName") || VexStr_equalsC(fnName, "arch") || VexStr_equalsC(fnName, "env"))) ||
                    (VexStr_equalsC(clsName, "Object") && VexStr_equalsC(fnName, "typeName"))) {
                    return VexStr_fromC("string");
                }
                if (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "fromString")) {
                    if (outIsSlice) {
                        *outIsSlice = true;
                    }
                    return VexStr_fromC("utf8");
                }
                if (VexStr_equalsC(clsName, "Array") && (*e).as.call.argCount >= 1u &&
                    (VexStr_equalsC(fnName, "copy") || VexStr_equalsC(fnName, "filter"))) {
                    return VexEmit_inferExprType(ctx, (*e).as.call.args[0], outIsSlice);
                }
                if (VexStr_equalsC(clsName, "Array") &&
                    (VexStr_equalsC(fnName, "any") || VexStr_equalsC(fnName, "all"))) {
                    return VexStr_fromC("bool");
                }
                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "count")) {
                    return VexStr_fromC("bytes");
                }
                if (VexStr_equalsC(clsName, "ObjC")) {
                    if (VexStr_equalsC(fnName, "sendBool0") || VexStr_equalsC(fnName, "sendBool1")) {
                        return VexStr_fromC("bool");
                    }
                    if (VexStr_equalsC(fnName, "sendF64")) {
                        return VexStr_fromC("f64");
                    }
                    if (VexStr_equalsC(fnName, "sendRect")) {
                        return VexStr_fromC("vec4d");
                    }
                    if (VexStr_equalsC(fnName, "poolPop") || VexStr_equalsC(fnName, "release") ||
                        VexStr_equalsC(fnName, "sendSetF64") || VexStr_equalsC(fnName, "sendSetSize") ||
                        VexStr_equalsC(fnName, "sendClearColor")) {
                        return VexStr_fromC("fn");
                    }
                    return VexStr_fromC("u64");
                }
                readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
                if (targetCls) {
                    readonly VexMethod *m = VexEmit_resolveMethodOverload(ctx, targetCls, fnName, false,
                                                                          (*e).as.call.args, (*e).as.call.argCount);
                    if (m && (*m).returnType.len > 0u) {
                        if (outIsSlice) {
                            *outIsSlice = (*m).returnIsSlice;
                        }
                        return (*m).returnType;
                    }
                }
            }
            return empty;
        }
        default:
            return empty;
    }
}

static bool VexEmit_exprIsString(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_STRING) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && !(*loc).isSlice) {
            return VexStr_equalsC((*loc).typeName, "string") || VexStr_equalsC((*loc).typeName, "str");
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*e).as.member.object).as.lit, "System") &&
            VexStr_equalsC((*e).as.member.field, "lineSeparator")) {
            return true;
        }
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && !(*f).isSlice) {
            return VexStr_equalsC(mt, "string") || VexStr_equalsC(mt, "str");
        }
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object) {
        readonly VexExpr *arr = (*e).as.index.object;
        if ((*arr).kind == VEX_EXPR_IDENT) {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*arr).as.lit);
            if (loc && (*loc).isSlice) {
                return VexStr_equalsC((*loc).typeName, "string") || VexStr_equalsC((*loc).typeName, "str");
            }
        } else if ((*arr).kind == VEX_EXPR_MEMBER) {
            VexStr mt;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, arr, &mt);
            if (f && (*f).isSlice) {
                return VexStr_equalsC(mt, "string") || VexStr_equalsC(mt, "str");
            }
        }
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee) {
        readonly VexExpr *cal = (*e).as.call.callee;
        if ((*cal).kind == VEX_EXPR_IDENT) {
            if (VexStr_equalsC((*cal).as.lit, "String") && (*e).as.call.argCount == 1u) {
                return true;
            }
            readonly VexMethod *m = VexEmit_findMethod((*ctx).cur, (*cal).as.lit);
            if (m && !(*m).returnIsSlice) {
                VexStr rt = VexEmit_substType(ctx, (*m).returnType);
                return VexStr_equalsC(rt, "string") || VexStr_equalsC(rt, "str");
            }
        } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                   (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
            VexStr clsName = (*(*cal).as.member.object).as.lit;
            VexStr fnName = (*cal).as.member.field;
            if ((VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "name")) ||
                (VexStr_equalsC(clsName, "UTF8") && VexStr_equalsC(fnName, "toString")) ||
                (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "readLine")) ||
                (VexStr_equalsC(clsName, "System") &&
                 (VexStr_equalsC(fnName, "osName") || VexStr_equalsC(fnName, "arch") || VexStr_equalsC(fnName, "env"))) ||
                (VexStr_equalsC(clsName, "Object") && VexStr_equalsC(fnName, "typeName"))) {
                return true;
            }
            readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
            if (targetCls) {
                readonly VexMethod *m = VexEmit_findMethod(targetCls, fnName);
                if (m && !(*m).returnIsSlice) {
                    return VexStr_equalsC((*m).returnType, "string") || VexStr_equalsC((*m).returnType, "str");
                }
            }
        }
    }
    return false;
}

static bool VexEmit_exprIsSlice(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outElemTy)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && (*loc).isSlice) {
            if (outElemTy) {
                *outElemTy = VexEmit_substType(ctx, (*loc).typeName);
            }
            return true;
        }
        if (loc && !(*loc).isSlice) {
            readonly VexFile *lcls = VexEmit_findClass(ctx, (*loc).typeName);
            if (lcls && (*lcls).isPrimitive && VexStr_equalsC((*lcls).className, "Array") &&
                (*loc).mangledType.len > 6u && memcmp((*loc).mangledType.data, "Array_", 6u) == 0) {
                if (outElemTy) {
                    VexStr elem;
                    elem.data = (*loc).mangledType.data + 6u;
                    elem.len = (*loc).mangledType.len - 6u;
                    *outElemTy = elem;
                }
                return true;
            }
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT &&
            VexStr_equalsC((*(*e).as.member.object).as.lit, "File") &&
            (VexStr_equalsC((*e).as.member.field, "separator") ||
             VexStr_equalsC((*e).as.member.field, "pathSeparator"))) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("utf8");
            }
            return true;
        }
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && (*f).isSlice) {
            if (outElemTy) {
                *outElemTy = mt;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexEmit_exprIsSlice(ctx, (*e).as.slice.object, outElemTy);
    }
    if ((*e).kind == VEX_EXPR_VIEW_LIT) {
        bool dummySlice = false;
        VexStr et = VexEmit_inferExprType(ctx, e, &dummySlice);
        if (outElemTy) {
            *outElemTy = et;
        }
        return true;
    }
    if (VexEmit_isBlockInstantiator(ctx, e, outElemTy)) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*e).as.call.callee).as.member.object &&
        (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
        VexStr cName = (*(*(*e).as.call.callee).as.member.object).as.lit;
        VexStr fName = (*(*e).as.call.callee).as.member.field;
        if (VexStr_equalsC(cName, "Array") && VexStr_equalsC(fName, "copy") &&
            (*e).as.call.argCount == 1u) {
            return VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], outElemTy);
        }
        if (VexStr_equalsC(cName, "UTF8") && VexStr_equalsC(fName, "fromString") &&
            (*e).as.call.argCount == 1u) {
            if (outElemTy) {
                *outElemTy = VexStr_fromC("utf8");
            }
            return true;
        }
    }
    return false;
}

static bool VexEmit_exprIsClassHandle(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outMangled)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_SELF && (*ctx).cur && (*(*ctx).cur).hasStruct && !(*(*ctx).cur).isPrimitive) {
        if (outMangled) {
            *outMangled = (*ctx).activeMangledClass.len > 0u
                          ? (*ctx).activeMangledClass
                          : (*(*ctx).cur).className;
        }
        return true;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && VexEmit_isClassHandleType(ctx, (*loc).typeName, (*loc).isSlice)) {
            if (outMangled) {
                *outMangled = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && VexEmit_isClassHandleType(ctx, VexEmit_substType(ctx, (*f).typeName), (*f).isSlice)) {
            if (outMangled) {
                *outMangled = mt;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_INDEX && (*e).as.index.object) {
        readonly VexExpr *arr = (*e).as.index.object;
        if ((*arr).kind == VEX_EXPR_IDENT) {
            readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*arr).as.lit);
            if (loc && (*loc).isSlice && VexEmit_isClassHandleType(ctx, (*loc).typeName, false)) {
                if (outMangled) {
                    *outMangled = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
                }
                return true;
            }
        } else if ((*arr).kind == VEX_EXPR_MEMBER) {
            VexStr mt;
            readonly VexField *f = VexEmit_resolveMemberField(ctx, arr, &mt);
            if (f && (*f).isSlice && VexEmit_isClassHandleType(ctx, VexEmit_substType(ctx, (*f).typeName), false)) {
                if (outMangled) {
                    *outMangled = mt;
                }
                return true;
            }
        }
    }
    return false;
}

static fn VexEmit_typeSpec(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy, bool isSlice)
{
    VexStr ty = VexEmit_substType(ctx, rawTy);
    if (ty.len >= 2u && ty.data[ty.len - 2u] == '[' && ty.data[ty.len - 1u] == ']') {
        ty.len = ty.len - 2u;
        isSlice = true;
    }
    if (isSlice) {
        fprintf(out, "VexSlice_%.*s", (i32) ty.len, ty.data);
        return;
    }
    if (ty.len == 0u) {
        fputs("void", out);
        return;
    }
    if (VexStr_equalsC(ty, "int")) { fputs("i32", out); return; }
    if (VexStr_equalsC(ty, "float")) { fputs("f32", out); return; }
    if (VexStr_equalsC(ty, "double")) { fputs("f64", out); return; }
    if (VexStr_equalsC(ty, "string")) { fputs("str", out); return; }
    if (VexStr_equalsC(ty, "enum")) { fputs("u32", out); return; }
    if (VexStr_equalsC(ty, "Class")) { fputs("const VexClass*", out); return; }
    if (VexStr_equalsC(ty, "Range")) { fputs("VexRange", out); return; }
    fprintf(out, "%.*s", (i32) ty.len, ty.data);
}

static fn VexEmit_typeCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy)
{
    VexEmit_typeSpec(ctx, out, rawTy, false);
}

static fn VexEmit_fnFieldDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexField *fld)
{
    if ((*fld).fnVariadic) {
        fprintf(out, "void *%.*s", (i32) (*fld).name.len, (*fld).name.data);
        return;
    }
    VexEmit_typeCtx(ctx, out, (*fld).fnReturnType);
    fprintf(out, " (*%.*s)(", (i32) (*fld).name.len, (*fld).name.data);
    if ((*fld).fnParamCount == 0u) {
        fputs("void", out);
    } else {
        bytes emitted = 0u;
        for (bytes i = 0u; i < (*fld).fnParamCount; i++) {
            bytes packIdx = 0u;
            if ((*fld).fnParamIsPack && i + 1u == (*fld).fnParamCount &&
                VexEmit_isVariadicPackType(ctx, (*fld).fnParamTypes[i], &packIdx)) {
                for (bytes k = packIdx; k < (*ctx).substArgCount; k++) {
                    if (emitted > 0u) {
                        fputs(", ", out);
                    }
                    VexEmit_typeSpec(ctx, out, (*ctx).substArgs[k], false);
                    emitted = emitted + 1u;
                }
            } else {
                if (emitted > 0u) {
                    fputs(", ", out);
                }
                VexEmit_typeSpec(ctx, out, (*fld).fnParamTypes[i],
                                 (*fld).fnParamSlices ? (*fld).fnParamSlices[i] : false);
                emitted = emitted + 1u;
            }
        }
        if (emitted == 0u) {
            fputs("void", out);
        }
    }
    fputc(')', out);
}

static fn VexEmit_fnParamDecl(readonly VexEmitCtx *ctx, FILE *out, readonly VexParam *pr)
{
    VexEmit_typeCtx(ctx, out, (*pr).fnReturnType);
    fprintf(out, " (*%.*s)(", (i32) (*pr).name.len, (*pr).name.data);
    if ((*pr).fnParamCount == 0u) {
        fputs("void", out);
    } else {
        for (bytes i = 0u; i < (*pr).fnParamCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            VexEmit_typeCtx(ctx, out, (*pr).fnParamTypes[i]);
        }
    }
    fputc(')', out);
}

static fn VexEmit_expr(VexEmitCtx *ctx, readonly VexExpr *e);
static fn VexEmit_emitExprUnwrapped(VexEmitCtx *ctx, readonly VexExpr *e);
static fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth);

static bool VexEmit_exprIsBlock(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outType, bool *outIsSlice)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        if (loc && (*loc).isSlice) {
            if (outType) {
                *outType = (*loc).mangledType.len > 0u ? (*loc).mangledType : (*loc).typeName;
            }
            if (outIsSlice) {
                *outIsSlice = true;
            }
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && (*f).isSlice) {
            if (outType) {
                *outType = mt;
            }
            if (outIsSlice) {
                *outIsSlice = (*f).isSlice;
            }
            return true;
        }
    }
    return false;
}

static fn VexEmit_condExpr(VexEmitCtx *ctx, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    if (!e) {
        return;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_BANG) {
        fputs("(!", out);
        VexEmit_condExpr(ctx, (*e).as.unary.operand);
        fputc(')', out);
        return;
    }
    if ((*e).kind == VEX_EXPR_BINARY &&
        ((*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR)) {
        fputc('(', out);
        VexEmit_condExpr(ctx, (*e).as.binary.left);
        fputs((*e).as.binary.op == VEX_TOK_AND ? " && " : " || ", out);
        VexEmit_condExpr(ctx, (*e).as.binary.right);
        fputc(')', out);
        return;
    }
    VexStr hty;
    if (VexEmit_exprIsClassHandle(ctx, e, &hty)) {
        if ((*e).kind == VEX_EXPR_IDENT || (*e).kind == VEX_EXPR_SELF) {
            fputs("vex_handle_truthy(", out);
            VexEmit_expr(ctx, e);
            fputs(".id, ", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr, __FILE__, __LINE__)", out);
        } else {
            fputs("({ ", out);
            VexEmit_typeSpec(ctx, out, hty, false);
            fputs(" _vex_h = (", out);
            VexEmit_expr(ctx, e);
            fputs("); vex_handle_truthy(_vex_h.id, _vex_h.ptr, __FILE__, __LINE__); })", out);
        }
        return;
    }
    VexStr bty;
    bool bSlice = false;
    if (VexEmit_exprIsBlock(ctx, e, &bty, &bSlice)) {
        if ((*e).kind == VEX_EXPR_IDENT) {
            fputs("(", out);
            VexEmit_expr(ctx, e);
            fputs(".ptr != nullptr && ", out);
            VexEmit_expr(ctx, e);
            fputs(".len > 0u)", out);
        } else {
            fputs("({ ", out);
            VexEmit_typeSpec(ctx, out, bty, bSlice);
            fputs(" _vex_b = (", out);
            VexEmit_expr(ctx, e);
            fputs("); _vex_b.ptr != nullptr && _vex_b.len > 0u; })", out);
        }
        return;
    }
    VexEmit_emitExprUnwrapped(ctx, e);
}

static fn VexEmit_selfFieldAccess(VexEmitCtx *ctx, VexStr field)
{
    readonly VexFile *cur = (*ctx).cur;
    if (cur && (*cur).isPrimitive) {
        if ((*ctx).inConstruct) {
            fprintf((*ctx).out, "self.%.*s", (i32) field.len, field.data);
        } else {
            fprintf((*ctx).out, "(*self).%.*s", (i32) field.len, field.data);
        }
        return;
    }
    string ptrExpr = "(vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__), self.ptr)";
    if (VexEmit_classHasOwnField(cur, field)) {
        fprintf((*ctx).out, "(*%s).%.*s", ptrExpr, (i32) field.len, field.data);
    } else if ((*cur).inheritsStruct && (*cur).parentName.len > 0u) {
        fprintf((*ctx).out, "(*%s).base.%.*s", ptrExpr, (i32) field.len, field.data);
    } else {
        fprintf((*ctx).out, "(*%s).%.*s", ptrExpr, (i32) field.len, field.data);
    }
}

static bool VexEmit_isModVarAtomic(readonly VexEmitCtx *ctx, VexStr name)
{
    if (!(*ctx).cur) {
        return false;
    }
    for (bytes i = 0u; i < (*(*ctx).cur).modVarCount; i++) {
        if (VexStr_equals((*(*ctx).cur).modVars[i].name, name) &&
            (*(*ctx).cur).modVars[i].isAtomic) {
            return true;
        }
    }
    return false;
}

static bool VexEmit_isTargetAtomic(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        return VexEmit_isLocalAtomic(ctx, (*e).as.lit) || VexEmit_isModVarAtomic(ctx, (*e).as.lit);
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, nullptr);
        return f && (*f).isAtomic;
    }
    return false;
}

static fn VexEmit_emitAtomicLValue(VexEmitCtx *ctx, readonly VexExpr *e)
{
    FILE *out = (*ctx).out;
    if (!e) {
        return;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
        return;
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object) {
        readonly VexExpr *obj = (*e).as.member.object;
        VexStr fld = (*e).as.member.field;
        if ((*obj).kind == VEX_EXPR_SELF) {
            VexEmit_selfFieldAccess(ctx, fld);
            return;
        }
        if ((*obj).kind == VEX_EXPR_IDENT) {
            VexStr ltype = VexEmit_findLocalType(ctx, (*obj).as.lit);
            if (ltype.len > 0u) {
                readonly VexFile *lcls = VexEmit_findClass(ctx, ltype);
                if (lcls) {
                    if ((*lcls).isPrimitive) {
                        fprintf(out, "%.*s.%.*s",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) fld.len, fld.data);
                    } else {
                        fprintf(out, "(*(vex_checked_handle(%.*s.id, %.*s.ptr, __FILE__, __LINE__), %.*s.ptr)).%s%.*s",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                VexEmit_classHasOwnField(lcls, fld) ? "" : "base.",
                                (i32) fld.len, fld.data);
                    }
                    return;
                }
            }
        }
        VexEmit_expr(ctx, obj);
        fprintf(out, ".%.*s", (i32) fld.len, fld.data);
        return;
    }
    VexEmit_expr(ctx, e);
}

static fn VexEmit_op(FILE *out, VexTokenKind op)
{
    switch (op) {
        case VEX_TOK_PLUS:           fputs("+", out); break;
        case VEX_TOK_MINUS:          fputs("-", out); break;
        case VEX_TOK_STAR:           fputs("*", out); break;
        case VEX_TOK_SLASH:          fputs("/", out); break;
        case VEX_TOK_PERCENT:        fputs("%", out); break;
        case VEX_TOK_CARET:          fputs("^", out); break;
        case VEX_TOK_TILDE:          fputs("~", out); break;
        case VEX_TOK_BANG:           fputs("!", out); break;
        case VEX_TOK_AMP:            fputs("&", out); break;
        case VEX_TOK_PIPE:           fputs("|", out); break;
        case VEX_TOK_SHL:            fputs("<<", out); break;
        case VEX_TOK_SHR:            fputs(">>", out); break;
        case VEX_TOK_EQ:             fputs("==", out); break;
        case VEX_TOK_NEQ:            fputs("!=", out); break;
        case VEX_TOK_LT:             fputs("<", out); break;
        case VEX_TOK_LTE:            fputs("<=", out); break;
        case VEX_TOK_GT:             fputs(">", out); break;
        case VEX_TOK_GTE:            fputs(">=", out); break;
        case VEX_TOK_AND:            fputs("&&", out); break;
        case VEX_TOK_OR:             fputs("||", out); break;
        case VEX_TOK_ASSIGN:         fputs("=", out); break;
        case VEX_TOK_PLUS_ASSIGN:    fputs("+=", out); break;
        case VEX_TOK_MINUS_ASSIGN:   fputs("-=", out); break;
        case VEX_TOK_STAR_ASSIGN:    fputs("*=", out); break;
        case VEX_TOK_SLASH_ASSIGN:   fputs("/=", out); break;
        case VEX_TOK_PERCENT_ASSIGN: fputs("%=", out); break;
        case VEX_TOK_AMP_ASSIGN:     fputs("&=", out); break;
        case VEX_TOK_PIPE_ASSIGN:    fputs("|=", out); break;
        case VEX_TOK_CARET_ASSIGN:   fputs("^=", out); break;
        case VEX_TOK_SHL_ASSIGN:     fputs("<<=", out); break;
        case VEX_TOK_SHR_ASSIGN:     fputs(">>=", out); break;
        default:                     fputs("?", out); break;
    }
}

static readonly VexFile *VexEmit_getPrimWrapperClass(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_IDENT) {
        return nullptr;
    }
    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
    if (loc) {
        if ((*loc).isSlice) {
            return nullptr;
        }
        readonly VexFile *cls = VexEmit_findClass(ctx, (*loc).typeName);
        if (cls && (*cls).isPrimitive && (*cls).primitiveFieldCount > 0u) {
            return cls;
        }
        return nullptr;
    }
    if ((*ctx).cur) {
        for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
            if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit)) {
                if ((*(*ctx).cur).modVars[mi].isSlice) {
                    return nullptr;
                }
                readonly VexFile *cls = VexEmit_findClass(ctx, (*(*ctx).cur).modVars[mi].typeName);
                if (cls && (*cls).isPrimitive && (*cls).primitiveFieldCount > 0u) {
                    return cls;
                }
                return nullptr;
            }
        }
    }
    return nullptr;
}

static fn VexEmit_emitPrimUnwrap(VexEmitCtx *ctx, VexStr varName, readonly VexFile *cls)
{
    FILE *out = (*ctx).out;
    if (VexStr_equalsC((*cls).className, "Atomic") || VexStr_equalsC((*cls).className, "Reactive")) {
        fprintf(out, "atomic_load_explicit(&%.*s.value, memory_order_acquire)",
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Probable")) {
        fprintf(out,
                "(vex_probable_roll(&%.*s.seed, %.*s.weight, %.*s.total) ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Maybe")) {
        fprintf(out,
                "(%.*s.present ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Future")) {
        fprintf(out,
                "(atomic_load_explicit(&%.*s.ready, memory_order_acquire) ? %.*s.value : (typeof_unqual(%.*s.value)){0})",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Lazy")) {
        fprintf(out,
                "({ if (!%.*s.ready) { %.*s.value = (%.*s.get != nullptr) ? %.*s.get() : (typeof_unqual(%.*s.value)){0}; %.*s.ready = true; } %.*s.value; })",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
    } else if (VexStr_equalsC((*cls).className, "Virtual")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isVArr = ct.len >= 14u && memcmp(ct.data, "Virtual_Array_", 14u) == 0;
        bool isVStr = VexStr_equalsC(ct, "Virtual_string");
        if (isVArr) {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu && %.*s.value.data.ptr != nullptr) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, %.*s.value.data.ptr, %.*s.byteLen); %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        } else if (isVStr) {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu && %.*s.byteLen > 0u) { char *_vs = (char*) vex_arena_alloc(vex_ctx_arena(), 0x5653ULL, %.*s.byteLen, nullptr); if (_vs && vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, _vs, %.*s.byteLen)) { _vs[%.*s.byteLen - 1u] = '\\0'; %.*s.value = _vs; } %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        } else {
            fprintf(out,
                    "({ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); %.*s.dirtyOnGpu = false; } %.*s.value; })",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        }
    } else if (VexStr_equalsC((*cls).className, "Mail")) {
        fprintf(out,
                "({ typeof(%.*s.value) _mr = %.*s.value; if (%.*s.box != 0u) { vex_mail_read(%.*s.box, &_mr, sizeof(_mr)); } _mr; })",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
    } else if ((*cls).fields[0].isFnField && (*cls).fields[0].fnParamCount == 0u) {
        VexStr pf = (*cls).fields[0].name;
        fprintf(out,
                "((%.*s.%.*s != nullptr) ? %.*s.%.*s() : (typeof(%.*s.%.*s())){0})",
                (i32) varName.len, varName.data, (i32) pf.len, pf.data,
                (i32) varName.len, varName.data, (i32) pf.len, pf.data,
                (i32) varName.len, varName.data, (i32) pf.len, pf.data);
    } else {
        VexStr pf = (*cls).fields[0].name;
        fprintf(out, "%.*s.%.*s",
                (i32) varName.len, varName.data,
                (i32) pf.len, pf.data);
    }
}

static fn VexEmit_emitExprUnwrapped(VexEmitCtx *ctx, readonly VexExpr *e)
{
    readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, e);
    if (pcls) {
        VexEmit_emitPrimUnwrap(ctx, (*e).as.lit, pcls);
    } else {
        VexEmit_expr(ctx, e);
    }
}

static string VexEmit_compoundBinOp(VexTokenKind aop)
{
    switch (aop) {
        case VEX_TOK_PLUS_ASSIGN:    return "+";
        case VEX_TOK_MINUS_ASSIGN:   return "-";
        case VEX_TOK_STAR_ASSIGN:    return "*";
        case VEX_TOK_SLASH_ASSIGN:   return "/";
        case VEX_TOK_PERCENT_ASSIGN: return "%";
        case VEX_TOK_AMP_ASSIGN:     return "&";
        case VEX_TOK_PIPE_ASSIGN:    return "|";
        case VEX_TOK_CARET_ASSIGN:   return "^";
        case VEX_TOK_SHL_ASSIGN:     return "<<";
        case VEX_TOK_SHR_ASSIGN:     return ">>";
        default:                     return "+";
    }
}

static fn VexEmit_emitPrimWrite(VexEmitCtx *ctx, VexStr varName, readonly VexFile *cls,
                                VexTokenKind aop, readonly VexExpr *rhs)
{
    FILE *out = (*ctx).out;
    bool isNull = rhs && (*rhs).kind == VEX_EXPR_NULL;
    if (VexStr_equalsC((*cls).className, "Reactive")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out,
                    "{ typeof_unqual(%.*s.value) _vex_old = atomic_exchange_explicit(&%.*s.value, (typeof_unqual(%.*s.value)){0}, memory_order_acq_rel); if (%.*s.onRemove != nullptr) { %.*s.onRemove(_vex_old); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_new = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_exchange_explicit(&%.*s.value, _vex_new, memory_order_acq_rel); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (_vex_old != _vex_new && %.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            string bop = VexEmit_compoundBinOp(aop);
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_rhs = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_load_explicit(&%.*s.value, memory_order_relaxed); typeof_unqual(%.*s.value) _vex_new; do { _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(&%.*s.value, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (_vex_old != _vex_new && %.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    bop,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Atomic")) {
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "atomic_store_explicit(&%.*s.value, ",
                    (i32) varName.len, varName.data);
            if (isNull) {
                fprintf(out, "(typeof_unqual(%.*s.value)){0}", (i32) varName.len, varName.data);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fputs(", memory_order_release);\n", out);
        } else {
            string bop = VexEmit_compoundBinOp(aop);
            fprintf(out, "{ typeof_unqual(%.*s.value) _vex_rhs = (",
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out,
                    "); typeof_unqual(%.*s.value) _vex_old = atomic_load_explicit(&%.*s.value, memory_order_relaxed); typeof_unqual(%.*s.value) _vex_new; do { _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(&%.*s.value, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    bop,
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Maybe")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "{ %.*s.value = (typeof_unqual(%.*s.value)){0}; %.*s.present = false; }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            fprintf(out, "{ %.*s.value ", (i32) varName.len, varName.data);
            VexEmit_op(out, aop);
            fputs(" (", out);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); %.*s.present = true; }\n", (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Future")) {
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "{ %.*s.value = (typeof_unqual(%.*s.value)){0}; atomic_store_explicit(&%.*s.ready, false, memory_order_release); }\n",
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
        } else {
            fprintf(out, "{ %.*s.value ", (i32) varName.len, varName.data);
            VexEmit_op(out, aop);
            fputs(" (", out);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); atomic_store_explicit(&%.*s.ready, true, memory_order_release); }\n",
                    (i32) varName.len, varName.data);
        }
        return;
    }
    if (VexStr_equalsC((*cls).className, "Sync")) {
        fprintf(out, "{ while (atomic_exchange_explicit(&%.*s.locked.value, true, memory_order_acquire)) {} %.*s.value ",
                (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        if (aop == VEX_TOK_ASSIGN && isNull) {
            fprintf(out, "(typeof_unqual(%.*s.value)){0}", (i32) varName.len, varName.data);
        } else {
            VexEmit_emitExprUnwrapped(ctx, rhs);
        }
        fprintf(out, "); atomic_store_explicit(&%.*s.locked.value, false, memory_order_release); }\n",
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Lazy") && aop == VEX_TOK_ASSIGN) {
        fprintf(out, "{ %.*s.get = ", (i32) varName.len, varName.data);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "; %.*s.ready = false; }\n", (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Virtual")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isVArr = ct.len >= 14u && memcmp(ct.data, "Virtual_Array_", 14u) == 0;
        bool isVStr = VexStr_equalsC(ct, "Virtual_string");
        if (isVArr && aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.value = (",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); bytes _vbl = %.*s.value.data.len * sizeof(*%.*s.value.data.ptr); %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, %.*s.value.data.ptr, _vbl); %.*s.byteOffset = 0u; %.*s.byteLen = _vbl; %.*s.dirtyOnGpu = false; }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
            return;
        }
        if (isVStr && aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.value = (",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            VexEmit_emitExprUnwrapped(ctx, rhs);
            fprintf(out, "); bytes _vbl = %.*s.value ? (strlen(%.*s.value) + 1u) : 0u; %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, %.*s.value, _vbl); %.*s.byteOffset = 0u; %.*s.byteLen = _vbl; %.*s.dirtyOnGpu = false; }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ if (%.*s.gpuBuf != 0u && %.*s.dirtyOnGpu) { vex_virtual_readback(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); } %.*s.value ",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.gpuBuf == 0u) { %.*s.gpuBuf = vex_virtual_alloc(&%.*s.device, &%.*s.value, sizeof(%.*s.value)); %.*s.byteLen = sizeof(%.*s.value); } else { vex_virtual_upload(%.*s.device, %.*s.gpuBuf, %.*s.byteOffset, &%.*s.value, sizeof(%.*s.value)); } %.*s.dirtyOnGpu = false; }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    if (VexStr_equalsC((*cls).className, "Mail")) {
        VexStr ct = VexEmit_findLocalMangledType(ctx, varName);
        bool isMArr = ct.len >= 11u && memcmp(ct.data, "Mail_Array_", 11u) == 0;
        if (aop == VEX_TOK_ASSIGN) {
            fprintf(out, "{ typeof(%.*s.value) _mw = (", (i32) varName.len, varName.data);
            if (isMArr) {
                VexEmit_expr(ctx, rhs);
            } else {
                VexEmit_emitExprUnwrapped(ctx, rhs);
            }
            fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_mw); %.*s.box = vex_mail_alloc(%.*s.elemSize, &_mw); } else { vex_mail_publish(%.*s.box, &_mw, sizeof(_mw)); } }\n",
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                    (i32) varName.len, varName.data);
            return;
        }
        fprintf(out, "{ typeof(%.*s.value) _mw = %.*s.value; if (%.*s.box != 0u) { vex_mail_read(%.*s.box, &_mw, sizeof(_mw)); } _mw ",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data);
        VexEmit_op(out, aop);
        fputs(" (", out);
        VexEmit_emitExprUnwrapped(ctx, rhs);
        fprintf(out, "); if (%.*s.box == 0u) { %.*s.elemSize = sizeof(_mw); %.*s.box = vex_mail_alloc(%.*s.elemSize, &_mw); } else { vex_mail_publish(%.*s.box, &_mw, sizeof(_mw)); } }\n",
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data, (i32) varName.len, varName.data,
                (i32) varName.len, varName.data);
        return;
    }
    VexStr pf = (*cls).fields[0].name;
    fprintf(out, "%.*s.%.*s ",
            (i32) varName.len, varName.data,
            (i32) pf.len, pf.data);
    VexEmit_op(out, aop);
    fputc(' ', out);
    VexEmit_emitExprUnwrapped(ctx, rhs);
    fputs(";\n", out);
}

static bool VexEmit_isAnyExpr(readonly VexEmitCtx *ctx, readonly VexExpr *arg)
{
    bool isSl = false;
    VexStr ty = VexEmit_inferExprType(ctx, arg, &isSl);
    return !isSl && VexStr_equalsC(ty, "any");
}

static fn VexEmit_emitAsAny(VexEmitCtx *ctx, readonly VexExpr *arg)
{
    FILE *out = (*ctx).out;
    bool argSlice = false;
    VexStr argTy = VexEmit_inferExprType(ctx, arg, &argSlice);
    if (!argSlice && VexStr_equalsC(argTy, "any")) {
        VexEmit_expr(ctx, arg);
        return;
    }
    VexStr hty;
    if (VexEmit_exprIsClassHandle(ctx, arg, &hty)) {
        if ((*arg).kind == VEX_EXPR_IDENT) {
            fprintf(out, "vex_any_box(&%.*s_CLASS, %.*s.id, %.*s.ptr)",
                    (i32) hty.len, hty.data,
                    (i32) (*arg).as.lit.len, (*arg).as.lit.data,
                    (i32) (*arg).as.lit.len, (*arg).as.lit.data);
        } else if ((*arg).kind == VEX_EXPR_SELF) {
            fprintf(out, "vex_any_box(&%.*s_CLASS, self.id, self.ptr)",
                    (i32) hty.len, hty.data);
        } else {
            fprintf(out, "({ %.*s _vex_h = (", (i32) hty.len, hty.data);
            VexEmit_expr(ctx, arg);
            fprintf(out, "); vex_any_box(&%.*s_CLASS, _vex_h.id, _vex_h.ptr); })",
                    (i32) hty.len, hty.data);
        }
        return;
    }
    VexStr sly;
    if (VexEmit_exprIsSlice(ctx, arg, &sly)) {
        fputs("vex_any_naked((void*) (", out);
        VexEmit_emitExprUnwrapped(ctx, arg);
        fputs(").ptr)", out);
        return;
    }
    if (!argSlice && (VexStr_equalsC(argTy, "f32") || VexStr_equalsC(argTy, "f64"))) {
        fputs("({ union { f64 f; uintptr_t u; } _u = { 0 }; _u.f = (f64)(", out);
        VexEmit_emitExprUnwrapped(ctx, arg);
        fputs("); vex_any_naked((void*) _u.u); })", out);
        return;
    }
    fputs("vex_any_naked((void*)(uintptr_t)(", out);
    VexEmit_emitExprUnwrapped(ctx, arg);
    fputs("))", out);
}

static fn VexEmit_emitViewLit(VexEmitCtx *ctx, readonly VexExpr *e, VexStr elemTy)
{
    FILE *out = (*ctx).out;
    VexStr ty = elemTy.len > 0u ? elemTy : VexStr_fromC("any");
    if ((*e).as.viewLit.itemCount == 0u) {
        fputs("((", out);
        VexEmit_typeSpec(ctx, out, ty, true);
        fputs("){ nullptr, 0u })", out);
        return;
    }
    bool isAny = VexStr_equalsC(ty, "any");
    fputs("((", out);
    VexEmit_typeSpec(ctx, out, ty, true);
    fputs("){ (", out);
    VexEmit_typeCtx(ctx, out, ty);
    fputs("[]){ ", out);
    for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
        if (i > 0u) {
            fputs(", ", out);
        }
        if (isAny) {
            VexEmit_emitAsAny(ctx, (*e).as.viewLit.items[i]);
        } else {
            VexEmit_emitExprUnwrapped(ctx, (*e).as.viewLit.items[i]);
        }
    }
    fprintf(out, " }, %zuu })", (*e).as.viewLit.itemCount);
}

static fn VexEmit_expr(VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }

    FILE *out = (*ctx).out;

    switch ((*e).kind) {
        case VEX_EXPR_INT:
            for (bytes li = 0u; li < (*e).as.lit.len; li++) {
                if ((*e).as.lit.data[li] != '_') {
                    fputc((*e).as.lit.data[li], out);
                }
            }
            break;

        case VEX_EXPR_FLOAT:
            for (bytes li = 0u; li < (*e).as.lit.len; li++) {
                char ch = (*e).as.lit.data[li];
                if (ch == '_') {
                    continue;
                }
                if (li + 1u == (*e).as.lit.len && (ch == 'd' || ch == 'D')) {
                    continue;
                }
                fputc(ch, out);
            }
            break;

        case VEX_EXPR_STRING:
            fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
            break;

        case VEX_EXPR_CHAR:
            if ((*e).as.lit.len == 2u && (*e).as.lit.data[0] == '\'' && (*e).as.lit.data[1] == '\'') {
                fputs("'\\0'", out);
            } else {
                fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
            }
            break;

        case VEX_EXPR_BOOL:
            fputs((*e).as.boolVal ? "true" : "false", out);
            break;

        case VEX_EXPR_NULL:
            fputs("nullptr", out);
            break;

        case VEX_EXPR_EMPTY_BLOCK:
            fputs("{0}", out);
            break;

        case VEX_EXPR_SELF:
            fputs("self", out);
            break;

        case VEX_EXPR_IDENT:
            if (VexEmit_isLocalAtomic(ctx, (*e).as.lit)) {
                fprintf(out, "atomic_load_explicit(&%.*s, memory_order_acquire)",
                        (i32) (*e).as.lit.len, (*e).as.lit.data);
            } else {
                bool isModAtomic = false;
                if ((*ctx).cur) {
                    for (bytes mi = 0u; mi < (*(*ctx).cur).modVarCount; mi++) {
                        if (VexStr_equals((*(*ctx).cur).modVars[mi].name, (*e).as.lit) &&
                            (*(*ctx).cur).modVars[mi].isAtomic) {
                            isModAtomic = true;
                            break;
                        }
                    }
                }
                if (isModAtomic) {
                    fprintf(out, "atomic_load_explicit(&%.*s, memory_order_acquire)",
                            (i32) (*e).as.lit.len, (*e).as.lit.data);
                } else {
                    fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
                }
            }
            break;

        case VEX_EXPR_LAMBDA:
            fprintf(out, "&_vex_lambda_%u", (*e).as.lambda.lambdaId);
            break;

        case VEX_EXPR_TERNARY:
            fputc('(', out);
            VexEmit_condExpr(ctx, (*e).as.ternary.cond);
            fputs(" ? ", out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.ternary.thenExpr);
            fputs(" : ", out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.ternary.elseExpr);
            fputc(')', out);
            break;

        case VEX_EXPR_VIEW_LIT: {
            bool vlSlice = false;
            VexStr vlElem = VexEmit_inferExprType(ctx, e, &vlSlice);
            VexEmit_emitViewLit(ctx, e, vlElem);
            break;
        }

        case VEX_EXPR_INDEX: {
            VexStr instElemTy;
            if (VexEmit_isBlockInstantiator(ctx, e, &instElemTy)) {
                bool idxSlice = false;
                VexStr idxTy = VexEmit_inferExprType(ctx, (*e).as.index.index, &idxSlice);
                bool isUnsignedLen = !idxSlice && (VexStr_equalsC(idxTy, "u8") ||
                                                   VexStr_equalsC(idxTy, "u16") ||
                                                   VexStr_equalsC(idxTy, "u32") ||
                                                   VexStr_equalsC(idxTy, "u64") ||
                                                   VexStr_equalsC(idxTy, "u128") ||
                                                   VexStr_equalsC(idxTy, "bytes"));
                if (isUnsignedLen) {
                    fputs("({ bytes _vex_n = (bytes)(", out);
                    VexEmit_expr(ctx, (*e).as.index.index);
                    fputs("); ", out);
                } else {
                    fputs("({ bytes _vex_n = vex_checked_alloc_len((i64)(", out);
                    VexEmit_expr(ctx, (*e).as.index.index);
                    fputs("), __FILE__, __LINE__); ", out);
                }
                fprintf(out, "(VexSlice_%.*s){ (", (i32) instElemTy.len, instElemTy.data);
                VexEmit_typeCtx(ctx, out, instElemTy);
                fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                VexEmit_typeCtx(ctx, out, instElemTy);
                fputs("), _vex_n), _vex_n }; })", out);
                break;
            }
            readonly VexExpr *obj = (*e).as.index.object;
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(VexStr));
            bool isSliceObj = VexEmit_exprIsSlice(ctx, obj, &elemTy);
            bool isStrObj = VexEmit_exprIsString(ctx, obj);
            if (isSliceObj) {
                if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs(".ptr[vex_checked_idx((i64)(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    fputs("), ", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs(".len, __FILE__, __LINE__)]", out);
                } else {
                    fputs("(*({ __auto_type _vex_so = (", out);
                    VexEmit_emitExprUnwrapped(ctx, obj);
                    fputs("); &_vex_so.ptr[vex_checked_idx((i64)(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.index.index);
                    fputs("), _vex_so.len, __FILE__, __LINE__)]; }))", out);
                }
                break;
            }
            VexEmit_expr(ctx, obj);
            fputc('[', out);
            if (isStrObj) {
                fputs("vex_checked_idx((i64)(", out);
                VexEmit_expr(ctx, (*e).as.index.index);
                fputs("), vex_str_len(", out);
                VexEmit_expr(ctx, obj);
                fputs("), __FILE__, __LINE__)", out);
            } else if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*obj).as.lit);
                if (loc && (*loc).arrayLen.len > 0u) {
                    fputs("vex_checked_idx((i64)(", out);
                    VexEmit_expr(ctx, (*e).as.index.index);
                    fprintf(out, "), %.*su, __FILE__, __LINE__)",
                            (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                    fputc(']', out);
                    break;
                }
                VexEmit_expr(ctx, (*e).as.index.index);
            } else {
                VexEmit_expr(ctx, (*e).as.index.index);
            }
            fputc(']', out);
            break;
        }

        case VEX_EXPR_SLICE: {
            readonly VexExpr *obj = (*e).as.slice.object;
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(VexStr));
            if (VexEmit_exprIsString(ctx, obj)) {
                fputs("vex_str_slice(vex_ctx_arena(), ", out);
                VexEmit_expr(ctx, obj);
                fputs(", (i64)(", out);
                if ((*e).as.slice.start) {
                    VexEmit_expr(ctx, (*e).as.slice.start);
                } else {
                    fputc('0', out);
                }
                fputs("), (i64)(", out);
                if ((*e).as.slice.end) {
                    VexEmit_expr(ctx, (*e).as.slice.end);
                } else {
                    fputs("vex_str_len(", out);
                    VexEmit_expr(ctx, obj);
                    fputc(')', out);
                }
                fputs("), __FILE__, __LINE__)", out);
                break;
            }
            if (VexEmit_exprIsSlice(ctx, obj, &elemTy)) {
                fputs("({ __auto_type _vex_so = (", out);
                VexEmit_emitExprUnwrapped(ctx, obj);
                fputs("); i64 _vex_st = (i64)(", out);
                if ((*e).as.slice.start) {
                    VexEmit_expr(ctx, (*e).as.slice.start);
                } else {
                    fputc('0', out);
                }
                fputs("); i64 _vex_en = (i64)(", out);
                if ((*e).as.slice.end) {
                    VexEmit_expr(ctx, (*e).as.slice.end);
                } else {
                    fputs("_vex_so.len", out);
                }
                fputs("); bytes _vex_slen = vex_checked_slice_len(_vex_st, _vex_en, _vex_so.len, __FILE__, __LINE__); ", out);
                fprintf(out, "(VexSlice_%.*s){ _vex_slen > 0u ? (_vex_so.ptr + _vex_st) : nullptr, _vex_slen }; })", (i32) elemTy.len, elemTy.data);
                break;
            }
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*obj).as.lit);
                if (loc && (*loc).arrayLen.len > 0u) {
                    VexStr lt = VexEmit_substType(ctx, (*loc).typeName);
                    fprintf(out, "((VexSlice_%.*s){ %.*s + (",
                            (i32) lt.len, lt.data,
                            (i32) (*obj).as.lit.len, (*obj).as.lit.data);
                    if ((*e).as.slice.start) {
                        VexEmit_expr(ctx, (*e).as.slice.start);
                    } else {
                        fputc('0', out);
                    }
                    if (true) {
                        fputs("), vex_checked_slice_len((i64)(", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs("), (i64)(", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%.*su", (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                        }
                        fprintf(out, "), %.*su, __FILE__, __LINE__) })",
                                (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                    } else {
                        fputs("), (bytes)((", out);
                        if ((*e).as.slice.end) {
                            VexEmit_expr(ctx, (*e).as.slice.end);
                        } else {
                            fprintf(out, "%.*su", (i32) (*loc).arrayLen.len, (*loc).arrayLen.data);
                        }
                        fputs(") - (", out);
                        if ((*e).as.slice.start) {
                            VexEmit_expr(ctx, (*e).as.slice.start);
                        } else {
                            fputc('0', out);
                        }
                        fputs(")) })", out);
                    }
                    break;
                }
            }
            VexEmit_expr(ctx, obj);
            break;
        }

        case VEX_EXPR_CAST:
            if ((*e).as.cast.isDiscard) {
                fputs("(void)(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if ((*e).as.cast.isAtomicCast) {
                fputc('(', out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if (!(*e).as.cast.isSlice && VexStr_equalsC((*e).as.cast.typeName, "any")) {
                readonly VexExpr *op = (*e).as.cast.operand;
                if (op && (*op).kind == VEX_EXPR_SELF && (*ctx).cur && (*(*ctx).cur).hasStruct) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                    fprintf(out, "vex_any_box(&%.*s_CLASS, self.id, self.ptr)",
                            (i32) cname.len, cname.data);
                    break;
                }
                if (op && (*op).kind == VEX_EXPR_IDENT) {
                    VexStr lt = VexEmit_findLocalType(ctx, (*op).as.lit);
                    readonly VexFile *lcls = VexEmit_findClass(ctx, lt);
                    if (lcls && (*lcls).hasStruct) {
                        VexStr mt = VexEmit_findLocalMangledType(ctx, (*op).as.lit);
                        fprintf(out, "vex_any_box(&%.*s_CLASS, %.*s.id, %.*s.ptr)",
                                (i32) mt.len, mt.data,
                                (i32) (*op).as.lit.len, (*op).as.lit.data,
                                (i32) (*op).as.lit.len, (*op).as.lit.data);
                        break;
                    }
                }
                fputs("vex_any_naked((void*)(uintptr_t)(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs("))", out);
            } else if (!(*e).as.cast.isSlice &&
                       (*e).as.cast.operand &&
                       VexEmit_isAnyExpr(ctx, (*e).as.cast.operand)) {
                VexStr target = VexEmit_substType(ctx, (*e).as.cast.typeName);
                if (VexEmit_isClassHandleType(ctx, (*e).as.cast.typeName, false)) {
                    if ((*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                        VexStr argName = (*(*e).as.cast.operand).as.lit;
                        fprintf(out, "((%.*s){ vex_unbox_handle(%.*s, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) %.*s.ptr })",
                                (i32) target.len, target.data,
                                (i32) argName.len, argName.data,
                                (i32) target.len, target.data,
                                (i32) target.len, target.data,
                                (i32) argName.len, argName.data);
                    } else {
                        fputs("({ VexAny _vex_a = (", out);
                        VexEmit_expr(ctx, (*e).as.cast.operand);
                        fprintf(out, "); ((%.*s){ vex_unbox_handle(_vex_a, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) _vex_a.ptr }); })",
                                (i32) target.len, target.data,
                                (i32) target.len, target.data,
                                (i32) target.len, target.data);
                    }
                } else if (VexStr_equalsC(target, "f32") || VexStr_equalsC(target, "f64")) {
                    fputs("({ union { f64 f; uintptr_t u; } _u = { 0 }; _u.u = (uintptr_t) (", out);
                    VexEmit_expr(ctx, (*e).as.cast.operand);
                    fprintf(out, ").ptr; (%.*s) _u.f; })", (i32) target.len, target.data);
                } else {
                    fputs("((", out);
                    VexEmit_typeCtx(ctx, out, target);
                    fputs(")(uintptr_t)(", out);
                    VexEmit_expr(ctx, (*e).as.cast.operand);
                    fputs(").ptr)", out);
                }
            } else if ((*e).as.cast.operand &&
                       (*(*e).as.cast.operand).kind == VEX_EXPR_EMPTY_BLOCK) {
                fputs("((", out);
                VexEmit_typeSpec(ctx, out, (*e).as.cast.typeName, (*e).as.cast.isSlice);
                fputs("){0})", out);
            } else {
                bool emittedChecked = false;
                if (!(*ctx).inConstInit && !(*e).as.cast.isSlice) {
                    bool srcSlice = false;
                    VexStr srcTy = VexEmit_inferExprType(ctx, (*e).as.cast.operand, &srcSlice);
                    if (!srcSlice && (VexEmit_isFloatTypeName(srcTy) || VexStr_equalsC(srcTy, "float_lit"))) {
                        VexStr dstTy = VexEmit_substType(ctx, (*e).as.cast.typeName);
                        if (VexStr_equalsC(dstTy, "i32")) {
                            fputs("vex_checked_f64_to_i32((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "i64")) {
                            fputs("vex_checked_f64_to_i64((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "u32")) {
                            fputs("vex_checked_f64_to_u32((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__)", out);
                            emittedChecked = true;
                        } else if (VexStr_equalsC(dstTy, "u64") || VexStr_equalsC(dstTy, "bytes")) {
                            fputs("((bytes) vex_checked_f64_to_u64((f64)(", out);
                            VexEmit_expr(ctx, (*e).as.cast.operand);
                            fputs("), __FILE__, __LINE__))", out);
                            emittedChecked = true;
                        }
                    }
                }
                if (!emittedChecked) {
                    VexStr castTy = (*e).as.cast.typeName;
                    if ((*e).as.cast.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.cast.genericArgCount < 8u ? (*e).as.cast.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.cast.genericArgs[g]);
                        }
                        castTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, castTy), subArgs, n);
                    }
                    fputs("((", out);
                    VexEmit_typeSpec(ctx, out, castTy, (*e).as.cast.isSlice);
                    fputs(")(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.cast.operand);
                    fputs("))", out);
                }
            }
            break;

        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, op);
            if (pcls) {
                VexStr vn = (*op).as.lit;
                bool isInc = (*e).as.postfix.op == VEX_TOK_PLUS_PLUS;
                if (VexStr_equalsC((*pcls).className, "Reactive")) {
                    fprintf(out,
                            "({ typeof_unqual(%.*s.value) _vex_old = %s(&%.*s.value, 1, memory_order_acq_rel); typeof_unqual(%.*s.value) _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s 1); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (%.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } _vex_old; })",
                            (i32) vn.len, vn.data,
                            isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "+" : "-",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Atomic")) {
                    fprintf(out, "%s(&%.*s.value, 1, memory_order_acq_rel)",
                            isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Sync")) {
                    fprintf(out,
                            "({ while (atomic_exchange_explicit(&%.*s.locked.value, true, memory_order_acquire)) {} typeof_unqual(%.*s.value) _vex_old = %.*s.value%s; atomic_store_explicit(&%.*s.locked.value, false, memory_order_release); _vex_old; })",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "++" : "--",
                            (i32) vn.len, vn.data);
                } else if (VexStr_equalsC((*pcls).className, "Maybe")) {
                    fprintf(out, "({ %.*s.present = true; %.*s.value%s; })",
                            (i32) vn.len, vn.data,
                            (i32) vn.len, vn.data,
                            isInc ? "++" : "--");
                } else {
                    VexStr pf = (*pcls).fields[0].name;
                    fprintf(out, "(%.*s.%.*s%s)",
                            (i32) vn.len, vn.data,
                            (i32) pf.len, pf.data,
                            isInc ? "++" : "--");
                }
            } else if (VexEmit_isTargetAtomic(ctx, op)) {
                fputs((*e).as.postfix.op == VEX_TOK_PLUS_PLUS
                          ? "atomic_fetch_add_explicit(&("
                          : "atomic_fetch_sub_explicit(&(", out);
                VexEmit_emitAtomicLValue(ctx, op);
                fputs("), 1, memory_order_acq_rel)", out);
            } else {
                fputc('(', out);
                VexEmit_expr(ctx, op);
                fputs((*e).as.postfix.op == VEX_TOK_PLUS_PLUS ? "++" : "--", out);
                fputc(')', out);
            }
            break;
        }

        case VEX_EXPR_FN_REF: {
            VexStr owner = (*e).as.fnRef.owner;
            VexStr target = (*e).as.fnRef.target;
            if (VexStr_equalsC(owner, "Console") && VexStr_equalsC(target, "print")) {
                fputs("&vex_console_print_strings", out);
                break;
            }
            readonly VexFile *targetCls = VexEmit_findClass(ctx, owner);
            if (targetCls && VexEmit_classHasExternFn(targetCls, target)) {
                fprintf(out, "(void*) &%.*s", (i32) target.len, target.data);
            } else {
                fprintf(out, "&%.*s_%.*s",
                        (i32) owner.len, owner.data,
                        (i32) target.len, target.data);
            }
            break;
        }

        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if ((*obj).kind == VEX_EXPR_SELF) {
                readonly VexField *sf = VexEmit_resolveMemberField(ctx, e, nullptr);
                if (sf && (*sf).isAtomic) {
                    fputs("atomic_load_explicit(&(", out);
                    VexEmit_selfFieldAccess(ctx, fld);
                    fputs("), memory_order_acquire)", out);
                } else {
                    VexEmit_selfFieldAccess(ctx, fld);
                }
                break;
            }
            if ((*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "context")) {
                if (VexStr_equalsC(fld, "arena")) {
                    fputs("vex_ctx_arena()", out);
                    break;
                }
                if (VexStr_equalsC(fld, "temp")) {
                    fputs("vex_ctx_temp()", out);
                    break;
                }
            }
            if (VexStr_equalsC(fld, "len")) {
                VexStr sliceElem;
                if (VexEmit_exprIsSlice(ctx, obj, &sliceElem)) {
                    VexEmit_expr(ctx, obj);
                    fputs(".len", out);
                    break;
                }
                if (VexEmit_exprIsString(ctx, obj)) {
                    fputs("vex_str_len(", out);
                    VexEmit_expr(ctx, obj);
                    fputc(')', out);
                    break;
                }
            }
            if ((*obj).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*obj).as.lit, "File")) {
                    if (VexStr_equalsC(fld, "separator")) {
                        fputs("vex_os_file_separator()", out);
                        return;
                    }
                    if (VexStr_equalsC(fld, "pathSeparator")) {
                        fputs("vex_os_path_separator()", out);
                        return;
                    }
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    fputs("vex_os_line_separator()", out);
                    return;
                }
                for (bytes i = 0u; i < (*ctx).fileCount; i++) {
                    if (VexEmit_classHasEnum(&(*ctx).files[i], (*obj).as.lit)) {
                        fprintf(out, "%.*s_%.*s",
                                (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                (i32) fld.len, fld.data);
                        return;
                    }
                }
                readonly VexFile *mcls = VexEmit_findClass(ctx, (*obj).as.lit);
                if (mcls && VexEmit_classHasExportedConst(mcls, fld)) {
                    fprintf(out, "%.*s_%.*s",
                            (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                            (i32) fld.len, fld.data);
                    return;
                }
                VexStr ltype = VexEmit_findLocalType(ctx, (*obj).as.lit);
                if (ltype.len > 0u) {
                    readonly VexFile *lcls = VexEmit_findClass(ctx, ltype);
                    if (lcls) {
                        readonly VexField *mf = VexEmit_resolveMemberField(ctx, e, nullptr);
                        bool isAt = mf && (*mf).isAtomic;
                        if (isAt) {
                            fputs("atomic_load_explicit(&(", out);
                        }
                        if ((*lcls).isPrimitive) {
                            fprintf(out, "%.*s.%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) fld.len, fld.data);
                        } else {
                            fprintf(out, "(*(vex_checked_handle(%.*s.id, %.*s.ptr, __FILE__, __LINE__), %.*s.ptr)).%s%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    VexEmit_classHasOwnField(lcls, fld) ? "" : "base.",
                                    (i32) fld.len, fld.data);
                        }
                        if (isAt) {
                            fputs("), memory_order_acquire)", out);
                        }
                        return;
                    }
                }
            }
            if ((*obj).kind == VEX_EXPR_MEMBER && (*(*obj).as.member.object).kind == VEX_EXPR_IDENT) {
                readonly VexFile *owner = VexEmit_findClass(ctx, (*(*obj).as.member.object).as.lit);
                readonly VexFile *nestedCls = VexEmit_findClass(ctx, (*obj).as.member.field);
                if ((owner && VexEmit_classHasEnum(owner, (*obj).as.member.field)) ||
                    (nestedCls && VexEmit_classHasEnum(nestedCls, (*obj).as.member.field))) {
                    fprintf(out, "%.*s_%.*s",
                            (i32) (*obj).as.member.field.len, (*obj).as.member.field.data,
                            (i32) fld.len, fld.data);
                    return;
                }
            }
            readonly VexField *gmf = VexEmit_resolveMemberField(ctx, e, nullptr);
            if (gmf && (*gmf).isAtomic) {
                fputs("atomic_load_explicit(&(", out);
                VexEmit_expr(ctx, obj);
                fprintf(out, ".%.*s), memory_order_acquire)", (i32) fld.len, fld.data);
            } else {
                VexEmit_expr(ctx, obj);
                fprintf(out, ".%.*s", (i32) fld.len, fld.data);
            }
            break;
        }

        case VEX_EXPR_CALL: {
            readonly VexExpr *callee = (*e).as.call.callee;

            if ((*e).as.call.isConstructDelegate) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                if ((*ctx).cur && (*(*ctx).cur).isPrimitive) {
                    fprintf(out, "self = %.*s_%zu(", (i32) cname.len, cname.data, (*e).as.call.argCount);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                } else {
                    fprintf(out, "self = %.*s_%zu(vex_arena", (i32) cname.len, cname.data, (*e).as.call.argCount);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                }
                fputc(')', out);
                return;
            }

            if ((*callee).kind == VEX_EXPR_IDENT) {
                readonly VexEmitLocal *fnLoc = VexEmit_findLocal(ctx, (*callee).as.lit);
                if (fnLoc && (*fnLoc).isFnVar && (*fnLoc).fnVariadic) {
                    VexStr vty = (*fnLoc).fnVarParam0.len > 0u
                                 ? (*fnLoc).fnVarParam0
                                 : VexStr_fromC("string");
                    fprintf(out, "%.*s(", (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    VexStr dummyElem;
                    if ((*e).as.call.argCount == 1u &&
                        VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &dummyElem)) {
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                    } else if ((*e).as.call.argCount == 0u) {
                        fputs("((", out);
                        VexEmit_typeSpec(ctx, out, vty, true);
                        fputs("){ nullptr, 0u })", out);
                    } else {
                        fputs("((", out);
                        VexEmit_typeSpec(ctx, out, vty, true);
                        fputs("){ (", out);
                        VexEmit_typeCtx(ctx, out, vty);
                        fputs("[]){ ", out);
                        for (bytes k = 0u; k < (*e).as.call.argCount; k++) {
                            if (k > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[k]);
                        }
                        fprintf(out, " }, %zuu })", (*e).as.call.argCount);
                    }
                    fputc(')', out);
                    return;
                }
                if (VexStr_equalsC((*callee).as.lit, "String") && (*e).as.call.argCount == 1u) {
                    fputs("vex_utf8_to_string(vex_ctx_arena(), ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }
                if (VexEmit_isVecType((*callee).as.lit)) {
                    fprintf(out, "((%.*s){ ", (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                    fputs(" })", out);
                    return;
                }
                readonly VexFile *targetCls = VexEmit_findClass(ctx, (*callee).as.lit);
                if (targetCls && (*targetCls).hasStruct) {
                    VexStr cname = (*targetCls).className;
                    if ((*e).as.call.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                        cname = VexEmit_mangleGeneric((*ctx).arena, cname, subArgs, n);
                    }
                    if ((*targetCls).isPrimitive) {
                        fprintf(out, "%.*s_%zu(", (i32) cname.len, cname.data, (*e).as.call.argCount);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                        }
                    } else {
                        fprintf(out, "%.*s_%zu(vex_ctx_arena()", (i32) cname.len, cname.data, (*e).as.call.argCount);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs(", ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                        }
                    }
                    fputc(')', out);
                    return;
                }
                if (!VexEmit_classHasExternFn((*ctx).cur, (*callee).as.lit) &&
                    VexEmit_classHasMethod((*ctx).cur, (*callee).as.lit)) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                       ? (*ctx).activeMangledClass
                                       : (*(*ctx).cur).className;
                    readonly VexMethod *resolved = VexEmit_resolveMethodOverload(
                        ctx, (*ctx).cur, (*callee).as.lit, false,
                        (*e).as.call.args, (*e).as.call.argCount);
                    if (resolved) {
                        VexEmit_emitMethodCName(ctx, out, cname, (*ctx).cur, resolved);
                    } else {
                        fprintf(out, "%.*s_%.*s",
                                (i32) cname.len, cname.data,
                                (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    }
                    fputc('(', out);
                    bytes emittedArgs = 0u;
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        readonly VexExpr *ca = (*e).as.call.args[i];
                        if (ca && (*ca).kind == VEX_EXPR_IDENT &&
                            (*ctx).activePackParamName.len > 0u &&
                            VexStr_equals((*ca).as.lit, (*ctx).activePackParamName)) {
                            for (bytes k = (*ctx).activePackStartIdx; k < (*ctx).substArgCount; k++) {
                                if (emittedArgs > 0u) {
                                    fputs(", ", out);
                                }
                                fprintf(out, "_vex_pack_%zu", k - (*ctx).activePackStartIdx);
                                emittedArgs = emittedArgs + 1u;
                            }
                        } else {
                            if (emittedArgs > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, ca);
                            emittedArgs = emittedArgs + 1u;
                        }
                    }
                    fputc(')', out);
                    return;
                }
            }

            if ((*callee).kind == VEX_EXPR_MEMBER &&
                (*(*callee).as.member.object).kind == VEX_EXPR_SELF &&
                !VexEmit_classHasOwnFnField((*ctx).cur, (*callee).as.member.field) &&
                VexEmit_classHasMethod((*ctx).cur, (*callee).as.member.field)) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                readonly VexMethod *resolved = VexEmit_resolveMethodOverload(
                    ctx, (*ctx).cur, (*callee).as.member.field, true,
                    (*e).as.call.args, (*e).as.call.argCount);
                bool takesSelf = resolved ? (*resolved).hasSelf : true;
                if (resolved) {
                    VexEmit_emitMethodCName(ctx, out, cname, (*ctx).cur, resolved);
                } else {
                    fprintf(out, "%.*s_%.*s",
                            (i32) cname.len, cname.data,
                            (i32) (*callee).as.member.field.len, (*callee).as.member.field.data);
                }
                fputc('(', out);
                if (takesSelf) {
                    if ((*ctx).cur && (*(*ctx).cur).isPrimitive && (*ctx).inConstruct) {
                        fputs("&self", out);
                    } else {
                        fputs("self", out);
                    }
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                } else {
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                }
                fputc(')', out);
                return;
            }

            if ((*callee).kind == VEX_EXPR_MEMBER && (*(*callee).as.member.object).kind == VEX_EXPR_IDENT) {
                VexStr clsName = (*(*callee).as.member.object).as.lit;
                VexStr fnName = (*callee).as.member.field;

                if (VexStr_equalsC(clsName, "Console")) {
                    if (VexStr_equalsC(fnName, "print")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("do { (void) putchar('\\n'); } while (0)", out);
                            return;
                        }
                        if ((*e).as.call.argCount == 1u &&
                            (*e).as.call.args[0] &&
                            (*(*e).as.call.args[0]).kind == VEX_EXPR_STRING) {
                            fputs("do { (void) puts(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("); } while (0)", out);
                            return;
                        }
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_print_one(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl(); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "write")) {
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_print_one(", out);
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("} while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "printf")) {
                        if ((*e).as.call.argCount == 0u) {
                            fputs("((int) 0)", out);
                            return;
                        }
                        fputs("printf(", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                        }
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "arguments")) {
                        if ((*e).as.call.argCount == 1u) {
                            VexStr elemTy;
                            if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                                VexEmit_expr(ctx, (*e).as.call.args[0]);
                                return;
                            }
                        }
                        if ((*e).as.call.argCount == 0u) {
                            fputs("((VexSlice_string){ nullptr, 0u })", out);
                        } else {
                            fputs("((VexSlice_string){ (str[]){ ", out);
                            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                                if (i > 0u) {
                                    fputs(", ", out);
                                }
                                VexEmit_expr(ctx, (*e).as.call.args[i]);
                            }
                            fprintf(out, " }, %zuu })", (*e).as.call.argCount);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "throw")) {
                        fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "error")) {
                        fputs("do { ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "warn")) {
                        fputs("do { vex_console_warn_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "flush") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_flush()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "readLine") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_read_line(vex_ctx_arena())", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "readChar") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_read_char()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isTty") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_is_tty()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "clear") && (*e).as.call.argCount == 0u) {
                        fputs("vex_console_clear()", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "System")) {
                    if (VexStr_equalsC(fnName, "crash")) {
                        fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            fputs("vex_throw_one(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                            fputs("); ", out);
                        }
                        fputs("vex_print_nl_stream(stderr); vex_crash_now(__FILE__, __LINE__); } while (0)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "exit") && (*e).as.call.argCount == 1u) {
                        fputs("exit((int)(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "osName") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_os_name()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "arch") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_arch()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "cpuCount") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_cpu_count()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "pageSize") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_page_size()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "pid") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_pid()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "env") && (*e).as.call.argCount == 1u) {
                        fputs("vex_sys_env(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "currentTimeMillis") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_time_millis()", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "nanoTime") && (*e).as.call.argCount == 0u) {
                        fputs("vex_sys_time_nanos()", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Object")) {
                    if (VexStr_equalsC(fnName, "size") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        fputs("((bytes) sizeof(", out);
                        if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && !VexEmit_findLocal(ctx, (*arg0).as.lit)) {
                            readonly VexFile *szCls = VexEmit_findClass(ctx, (*arg0).as.lit);
                            if (szCls && (*szCls).hasStruct && !(*szCls).isPrimitive) {
                                fprintf(out, "%.*sData", (i32) (*arg0).as.lit.len, (*arg0).as.lit.data);
                            } else {
                                VexEmit_typeCtx(ctx, out, (*arg0).as.lit);
                            }
                        } else {
                            VexEmit_expr(ctx, arg0);
                        }
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "align") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        fputs("((bytes) _Alignof(", out);
                        if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && !VexEmit_findLocal(ctx, (*arg0).as.lit)) {
                            readonly VexFile *szCls = VexEmit_findClass(ctx, (*arg0).as.lit);
                            if (szCls && (*szCls).hasStruct && !(*szCls).isPrimitive) {
                                fprintf(out, "%.*sData", (i32) (*arg0).as.lit.len, (*arg0).as.lit.data);
                            } else {
                                VexEmit_typeCtx(ctx, out, (*arg0).as.lit);
                            }
                        } else {
                            fputs("typeof(", out);
                            VexEmit_expr(ctx, arg0);
                            fputc(')', out);
                        }
                        fputs("))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "hash") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty)) {
                            fputs("vex_hash_mix64((", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(").id ^ (u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(").ptr)", out);
                        } else if (VexEmit_exprIsString(ctx, arg0)) {
                            fputs("vex_hash_str(", out);
                            VexEmit_expr(ctx, arg0);
                            fputc(')', out);
                        } else {
                            fputs("vex_hash_mix64((u64)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "address") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        bool argSlice = false;
                        VexStr inferred = VexEmit_inferExprType(ctx, arg0, &argSlice);
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty) ||
                            VexEmit_exprIsSlice(ctx, arg0, &hty) ||
                            VexStr_equalsC(inferred, "any")) {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_emitExprUnwrapped(ctx, arg0);
                            fputs(").ptr)", out);
                        } else if (VexEmit_exprIsString(ctx, arg0)) {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        } else {
                            fputs("((u64)(uintptr_t)&(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                    if ((VexStr_equalsC(fnName, "equals") || VexStr_equalsC(fnName, "isSame")) &&
                        (*e).as.call.argCount == 2u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(".ptr == ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs(".ptr && ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(".id == ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs(".id)", out);
                        } else if (VexStr_equalsC(fnName, "equals") &&
                                   (VexEmit_exprIsString(ctx, (*e).as.call.args[0]) ||
                                    VexEmit_exprIsString(ctx, (*e).as.call.args[1]))) {
                            fputs("vex_str_eq(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(", ", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputc(')', out);
                        } else {
                            fputs("((", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs(") == (", out);
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "typeOf") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "(&%.*s_CLASS)", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputc(')', out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "typeName") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "\"%.*s\"", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_name(VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputs("))", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isNull") && (*e).as.call.argCount == 1u) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        VexStr sly;
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".ptr == nullptr || ", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".id == 0u)", out);
                        } else if (VexEmit_exprIsSlice(ctx, arg0, &sly)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".ptr == nullptr)", out);
                        } else {
                            bool isSl = false;
                            VexStr at = VexEmit_inferExprType(ctx, arg0, &isSl);
                            if (VexStr_equalsC(at, "any")) {
                                fputc('(', out);
                                VexEmit_expr(ctx, arg0);
                                fputs(".ptr == nullptr)", out);
                            } else {
                                fputs("((", out);
                                VexEmit_expr(ctx, arg0);
                                fputs(") == nullptr)", out);
                            }
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "requireNotNull") &&
                        ((*e).as.call.argCount == 1u || (*e).as.call.argCount == 2u)) {
                        readonly VexExpr *arg0 = (*e).as.call.args[0];
                        VexStr hty;
                        VexStr sly;
                        fputs("vex_require_not_null(", out);
                        if (VexEmit_exprIsClassHandle(ctx, arg0, &hty)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".ptr == nullptr || ", out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".id == 0u)", out);
                        } else if (VexEmit_exprIsSlice(ctx, arg0, &sly)) {
                            fputc('(', out);
                            VexEmit_expr(ctx, arg0);
                            fputs(".ptr == nullptr)", out);
                        } else {
                            bool isSl = false;
                            VexStr at = VexEmit_inferExprType(ctx, arg0, &isSl);
                            if (VexStr_equalsC(at, "any")) {
                                fputc('(', out);
                                VexEmit_expr(ctx, arg0);
                                fputs(".ptr == nullptr)", out);
                            } else {
                                fputs("((", out);
                                VexEmit_expr(ctx, arg0);
                                fputs(") == nullptr)", out);
                            }
                        }
                        fputs(", ", out);
                        if ((*e).as.call.argCount == 2u) {
                            VexEmit_expr(ctx, (*e).as.call.args[1]);
                        } else {
                            fputs("nullptr", out);
                        }
                        fputs(", __FILE__, __LINE__)", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Class")) {
                    if (VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 1u) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, (*e).as.call.args[0], &hty)) {
                            fprintf(out, "(&%.*s_CLASS)", (i32) hty.len, hty.data);
                        } else {
                            fputs("VexClass_of(", out);
                            VexEmit_expr(ctx, (*e).as.call.args[0]);
                            fputc(')', out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "name") && (*e).as.call.argCount == 1u) {
                        fputs("VexClass_name(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "size") && (*e).as.call.argCount == 1u) {
                        fputs("((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(") ? (*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(")).size : (bytes) 0u)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isInstance") && (*e).as.call.argCount == 2u) {
                        fputs("((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls != nullptr && (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") != nullptr && ((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls == (", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(") || vex_str_eq((*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").cls).name, (*(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(")).name)))", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "equals") && (*e).as.call.argCount == 2u) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(".ptr == ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(".ptr && ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(".id == ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputs(".id)", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Function") && (*e).as.call.argCount == 1u) {
                    readonly VexExpr *arg0 = (*e).as.call.args[0];
                    readonly VexFile *refCls = nullptr;
                    readonly VexMethod *refMeth = nullptr;
                    bool isLambdaRef = (arg0 && (*arg0).kind == VEX_EXPR_LAMBDA);
                    bool isBuiltinIntrRef = false;
                    VexStr builtinClsName;
                    VexStr builtinMethName;
                    memset(&builtinClsName, 0, sizeof(VexStr));
                    memset(&builtinMethName, 0, sizeof(VexStr));
                    if (arg0 && (*arg0).kind == VEX_EXPR_FN_REF) {
                        VexStr objLit = (*arg0).as.fnRef.owner;
                        VexStr tgtLit = (*arg0).as.fnRef.target;
                        refCls = VexEmit_findClass(ctx, objLit);
                        if (refCls) {
                            for (bytes mi = 0u; mi < (*refCls).methodCount; mi++) {
                                if (VexStr_equals((*refCls).methods[mi].name, tgtLit)) {
                                    refMeth = &(*refCls).methods[mi];
                                    break;
                                }
                            }
                        }
                        if (!refMeth && (VexEmit_isBuiltinIntrinsicClass(objLit) ||
                                         VexStr_equalsC(objLit, "String") ||
                                         VexStr_equalsC(objLit, "Array") ||
                                         VexStr_equalsC(objLit, "UTF8") ||
                                         VexStr_equalsC(objLit, "Math") ||
                                         VexStr_equalsC(objLit, "Memory"))) {
                            isBuiltinIntrRef = true;
                            builtinClsName = objLit;
                            builtinMethName = tgtLit;
                        }
                    } else if (arg0 && (*arg0).kind == VEX_EXPR_IDENT && (*ctx).cur) {
                        for (bytes mi = 0u; mi < (*(*ctx).cur).methodCount; mi++) {
                            if (VexStr_equals((*(*ctx).cur).methods[mi].name, (*arg0).as.lit)) {
                                refCls = (*ctx).cur;
                                refMeth = &(*(*ctx).cur).methods[mi];
                                break;
                            }
                        }
                    }
                    if (VexStr_equalsC(fnName, "getName")) {
                        if (refMeth) {
                            fprintf(out, "\"%.*s\"", (i32) (*refMeth).name.len, (*refMeth).name.data);
                        } else if (isBuiltinIntrRef) {
                            fprintf(out, "\"%.*s\"", (i32) builtinMethName.len, builtinMethName.data);
                        } else {
                            fputs("\"anonymous\"", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "getFullName")) {
                        if (refCls && refMeth) {
                            if ((*refCls).packageName.len > 0u) {
                                fprintf(out, "\"%.*s.%.*s.%.*s\"",
                                        (i32) (*refCls).packageName.len, (*refCls).packageName.data,
                                        (i32) (*refCls).className.len, (*refCls).className.data,
                                        (i32) (*refMeth).name.len, (*refMeth).name.data);
                            } else {
                                fprintf(out, "\"%.*s.%.*s\"",
                                        (i32) (*refCls).className.len, (*refCls).className.data,
                                        (i32) (*refMeth).name.len, (*refMeth).name.data);
                            }
                        } else if (isBuiltinIntrRef) {
                            fprintf(out, "\"core.lang.%.*s.%.*s\"",
                                    (i32) builtinClsName.len, builtinClsName.data,
                                    (i32) builtinMethName.len, builtinMethName.data);
                        } else {
                            fputs("\"anonymous\"", out);
                        }
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isDiscrete")) {
                        bool val = refCls && refMeth && ((*refCls).isDiscrete || (*refMeth).isDiscrete);
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isHotcode")) {
                        bool val = refCls && refMeth && ((*refCls).isHotcode || (*refMeth).isHotcode || (*refCls).isDiscrete || (*refMeth).isDiscrete);
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "isIntrinsic")) {
                        bool val = (refMeth && (*refMeth).isIntrinsic) || isBuiltinIntrRef;
                        fputs(val ? "true" : "false", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "address")) {
                        if (isLambdaRef) {
                            fprintf(out, "((u64)(uintptr_t)&_vex_lambda_%u)", (*arg0).as.lambda.lambdaId);
                        } else if (refCls && refMeth && !(*refMeth).isIntrinsic && !(*refMeth).isAbstract) {
                            fprintf(out, "((u64)(uintptr_t)&%.*s_%.*s)",
                                    (i32) (*refCls).className.len, (*refCls).className.data,
                                    (i32) (*refMeth).name.len, (*refMeth).name.data);
                        } else if ((refMeth && ((*refMeth).isIntrinsic || (*refMeth).isAbstract)) || isBuiltinIntrRef) {
                            fputs("0ull", out);
                        } else {
                            fputs("((u64)(uintptr_t)(", out);
                            VexEmit_expr(ctx, arg0);
                            fputs("))", out);
                        }
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Range") && VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 2u) {
                    fputs("VexRange_of(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[1]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "length") &&
                    (*e).as.call.argCount == 1u) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").len", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") && VexStr_equalsC(fnName, "copy") &&
                    (*e).as.call.argCount == 1u) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        fprintf(out, "VexSlice_%.*s_copy(vex_ctx_arena(), ", (i32) elemTy.len, elemTy.data);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Array") && (*e).as.call.argCount == 2u &&
                    (VexStr_equalsC(fnName, "filter") || VexStr_equalsC(fnName, "forEach") ||
                     VexStr_equalsC(fnName, "any") || VexStr_equalsC(fnName, "all") ||
                     VexStr_equalsC(fnName, "count"))) {
                    VexStr elemTy;
                    if (VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], &elemTy)) {
                        if (VexStr_equalsC(fnName, "filter")) {
                            fprintf(out, "VexSlice_%.*s_filter(vex_ctx_arena(), ", (i32) elemTy.len, elemTy.data);
                        } else {
                            fprintf(out, "VexSlice_%.*s_%.*s(", (i32) elemTy.len, elemTy.data,
                                    (i32) fnName.len, fnName.data);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[1]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "UTF8")) {
                    if (VexStr_equalsC(fnName, "toString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_utf8_to_string(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_utf8_from_string(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "String") && VexStr_equalsC(fnName, "parse") && (*e).as.call.argCount == 1u) {
                    fputs("vex_string_parse(vex_ctx_arena(), ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Mail") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "hasUpdate")) {
                        fputs("vex_mail_has_update((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "version")) {
                        fputs("vex_mail_version((", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(").box)", out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F16") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f16_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f16_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F32") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f32_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f32_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "F64") && (*e).as.call.argCount == 1u) {
                    if (VexStr_equalsC(fnName, "toBits")) {
                        fputs("vex_f64_to_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromBits")) {
                        fputs("vex_f64_from_bits(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "ObjC")) {
                    string cFn = nullptr;
                    if (VexStr_equalsC(fnName, "getClass")) { cFn = "vex_objc_get_class"; }
                    else if (VexStr_equalsC(fnName, "sel")) { cFn = "vex_objc_sel"; }
                    else if (VexStr_equalsC(fnName, "nsString")) { cFn = "vex_objc_ns_string"; }
                    else if (VexStr_equalsC(fnName, "poolPush")) { cFn = "vex_objc_pool_push"; }
                    else if (VexStr_equalsC(fnName, "poolPop")) { cFn = "vex_objc_pool_pop"; }
                    else if (VexStr_equalsC(fnName, "retain")) { cFn = "vex_objc_retain"; }
                    else if (VexStr_equalsC(fnName, "release")) { cFn = "vex_objc_release"; }
                    else if (VexStr_equalsC(fnName, "defaultMetalDevice")) { cFn = "vex_objc_default_metal_device"; }
                    else if (VexStr_equalsC(fnName, "send0")) { cFn = "vex_objc_send0"; }
                    else if (VexStr_equalsC(fnName, "send1")) { cFn = "vex_objc_send1"; }
                    else if (VexStr_equalsC(fnName, "send2")) { cFn = "vex_objc_send2"; }
                    else if (VexStr_equalsC(fnName, "send3")) { cFn = "vex_objc_send3"; }
                    else if (VexStr_equalsC(fnName, "send4")) { cFn = "vex_objc_send4"; }
                    else if (VexStr_equalsC(fnName, "sendBool0")) { cFn = "vex_objc_send_bool0"; }
                    else if (VexStr_equalsC(fnName, "sendBool1")) { cFn = "vex_objc_send_bool1"; }
                    else if (VexStr_equalsC(fnName, "sendF64")) { cFn = "vex_objc_send_f64"; }
                    else if (VexStr_equalsC(fnName, "sendSetF64")) { cFn = "vex_objc_send_set_f64"; }
                    else if (VexStr_equalsC(fnName, "sendRect")) { cFn = "vex_objc_send_rect"; }
                    else if (VexStr_equalsC(fnName, "sendSetSize")) { cFn = "vex_objc_send_set_size"; }
                    else if (VexStr_equalsC(fnName, "sendInitRect")) { cFn = "vex_objc_send_init_rect"; }
                    else if (VexStr_equalsC(fnName, "sendClearColor")) { cFn = "vex_objc_send_clear_color"; }
                    if (cFn) {
                        fprintf(out, "%s(", cFn);
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            if (a > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[a]);
                        }
                        fputc(')', out);
                        return;
                    }
                }

                for (bytes i = 0u; i < (*ctx).fileCount; i++) {
                    if (VexEmit_classHasEnum(&(*ctx).files[i], clsName) && VexStr_equalsC(fnName, "name")) {
                        fprintf(out, "%.*s_name(", (i32) clsName.len, clsName.data);
                        for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                            if (a > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[a]);
                        }
                        fputc(')', out);
                        return;
                    }
                }

                readonly VexFile *targetCls = VexEmit_findClass(ctx, clsName);
                if (targetCls) {
                    if (VexEmit_classHasExternFn(targetCls, fnName)) {
                        fprintf(out, "%.*s(", (i32) fnName.len, fnName.data);
                        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                            if (i > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                        }
                        fputc(')', out);
                        return;
                    }
                    VexStr dispatchCls = clsName;
                    if ((*targetCls).genericParamCount > 0u && (*e).as.call.argCount > 0u) {
                        if ((*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                            VexStr mt = VexEmit_findLocalMangledType(ctx, (*(*e).as.call.args[0]).as.lit);
                            if (mt.len > 0u) {
                                dispatchCls = mt;
                            }
                        } else if ((*(*e).as.call.args[0]).kind == VEX_EXPR_MEMBER) {
                            VexStr mt;
                            if (VexEmit_resolveMemberField(ctx, (*e).as.call.args[0], &mt) && mt.len > 0u) {
                                dispatchCls = mt;
                            }
                        }
                    }
                    if (VexStr_equals(dispatchCls, clsName) && (*targetCls).genericParamCount > 0u &&
                        (*e).as.call.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes n = (*e).as.call.genericArgCount < 8u ? (*e).as.call.genericArgCount : 8u;
                        for (bytes g = 0u; g < n; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*e).as.call.genericArgs[g]);
                        }
                        dispatchCls = VexEmit_mangleGeneric((*ctx).arena, clsName, subArgs, n);
                    }
                    readonly VexMethod *calledMeth = VexEmit_resolveMethodOverload(
                        ctx, targetCls, fnName, false,
                        (*e).as.call.args, (*e).as.call.argCount);
                    if (calledMeth) {
                        VexEmit_emitMethodCName(ctx, out, dispatchCls, targetCls, calledMeth);
                    } else {
                        fprintf(out, "%.*s_%.*s",
                                (i32) dispatchCls.len, dispatchCls.data,
                                (i32) fnName.len, fnName.data);
                    }
                    fputc('(', out);
                    bool isPackVarTail = calledMeth && (*calledMeth).isVariadic && (*calledMeth).paramCount > 0u &&
                                         (*calledMeth).params[(*calledMeth).paramCount - 1u].isVariadic &&
                                         targetCls && (*targetCls).hasVariadicGeneric &&
                                         (*targetCls).genericParamCount > 0u &&
                                         VexStr_equals((*targetCls).genericParams[(*targetCls).genericParamCount - 1u],
                                                       (*calledMeth).params[(*calledMeth).paramCount - 1u].typeName);
                    bool hasVarTail = !isPackVarTail && calledMeth && (*calledMeth).isVariadic && (*calledMeth).paramCount > 0u &&
                                      (*calledMeth).params[(*calledMeth).paramCount - 1u].isVariadic;
                    bytes fixedCount = hasVarTail ? ((*calledMeth).paramCount - 1u) : (*e).as.call.argCount;
                    for (bytes i = 0u; i < fixedCount && i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        if (calledMeth && i < (*calledMeth).paramCount &&
                            (*calledMeth).params[i].isSlice &&
                            (*(*e).as.call.args[i]).kind == VEX_EXPR_VIEW_LIT) {
                            VexEmit_emitViewLit(ctx, (*e).as.call.args[i], (*calledMeth).params[i].typeName);
                        } else if (calledMeth && i < (*calledMeth).paramCount &&
                                   ((*(*e).as.call.args[i]).kind == VEX_EXPR_NULL ||
                                    (*(*e).as.call.args[i]).kind == VEX_EXPR_EMPTY_BLOCK) &&
                                   VexEmit_isAggregateZeroType(ctx, (*calledMeth).params[i].typeName,
                                                               (*calledMeth).params[i].isSlice)) {
                            fputc('(', out);
                            VexEmit_typeSpec(ctx, out, (*calledMeth).params[i].typeName,
                                             (*calledMeth).params[i].isSlice);
                            fputs("){0}", out);
                        } else {
                            bool keepWrapper = false;
                            bool passPrimSelfPtr = false;
                            if (calledMeth && i < (*calledMeth).paramCount) {
                                if ((*calledMeth).params[i].isSelf) {
                                    keepWrapper = true;
                                    if (targetCls && (*targetCls).isPrimitive) {
                                        passPrimSelfPtr = true;
                                    }
                                } else {
                                    readonly VexFile *aCls = VexEmit_getPrimWrapperClass(ctx, (*e).as.call.args[i]);
                                    readonly VexFile *pCls = VexEmit_findClass(ctx, (*calledMeth).params[i].typeName);
                                    if (aCls && pCls == aCls) {
                                        keepWrapper = true;
                                    }
                                }
                            }
                            if (passPrimSelfPtr) {
                                if ((*(*e).as.call.args[i]).kind == VEX_EXPR_SELF &&
                                    !(*ctx).inConstruct && (*ctx).cur && (*(*ctx).cur).isPrimitive) {
                                    fputs("self", out);
                                } else {
                                    fputs("&(", out);
                                    VexEmit_expr(ctx, (*e).as.call.args[i]);
                                    fputc(')', out);
                                }
                            } else if (keepWrapper) {
                                VexEmit_expr(ctx, (*e).as.call.args[i]);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[i]);
                            }
                        }
                    }
                    if (hasVarTail) {
                        if (fixedCount > 0u) {
                            fputs(", ", out);
                        }
                        VexStr vty = (*calledMeth).params[fixedCount].typeName.len > 0u
                                     ? (*calledMeth).params[fixedCount].typeName
                                     : VexStr_fromC("string");
                        bytes vcount = (*e).as.call.argCount > fixedCount
                                       ? ((*e).as.call.argCount - fixedCount) : 0u;
                        VexStr dummyElem;
                        if (vcount == 1u && (*(*e).as.call.args[fixedCount]).kind == VEX_EXPR_VIEW_LIT) {
                            VexEmit_emitViewLit(ctx, (*e).as.call.args[fixedCount], vty);
                        } else if (vcount == 1u &&
                                   VexEmit_exprIsSlice(ctx, (*e).as.call.args[fixedCount], &dummyElem) &&
                                   VexStr_equals(dummyElem, vty)) {
                            VexEmit_expr(ctx, (*e).as.call.args[fixedCount]);
                        } else if (vcount == 0u) {
                            fputs("((", out);
                            VexEmit_typeSpec(ctx, out, vty, true);
                            fputs("){ nullptr, 0u })", out);
                        } else {
                            bool isAnyVar = VexStr_equalsC(vty, "any");
                            fputs("((", out);
                            VexEmit_typeSpec(ctx, out, vty, true);
                            fputs("){ (", out);
                            VexEmit_typeCtx(ctx, out, vty);
                            fputs("[]){ ", out);
                            for (bytes k = 0u; k < vcount; k++) {
                                if (k > 0u) {
                                    fputs(", ", out);
                                }
                                if (isAnyVar) {
                                    VexEmit_emitAsAny(ctx, (*e).as.call.args[fixedCount + k]);
                                } else {
                                    VexEmit_emitExprUnwrapped(ctx, (*e).as.call.args[fixedCount + k]);
                                }
                            }
                            fprintf(out, " }, %zuu })", vcount);
                        }
                    }
                    fputc(')', out);
                    return;
                }
            }

            VexEmit_expr(ctx, callee);
            fputc('(', out);
            bytes emittedFallbackArgs = 0u;
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                readonly VexExpr *ca = (*e).as.call.args[i];
                if (ca && (*ca).kind == VEX_EXPR_IDENT &&
                    (*ctx).activePackParamName.len > 0u &&
                    VexStr_equals((*ca).as.lit, (*ctx).activePackParamName)) {
                    for (bytes k = (*ctx).activePackStartIdx; k < (*ctx).substArgCount; k++) {
                        if (emittedFallbackArgs > 0u) {
                            fputs(", ", out);
                        }
                        fprintf(out, "_vex_pack_%zu", k - (*ctx).activePackStartIdx);
                        emittedFallbackArgs = emittedFallbackArgs + 1u;
                    }
                } else {
                    if (emittedFallbackArgs > 0u) {
                        fputs(", ", out);
                    }
                    VexEmit_emitExprUnwrapped(ctx, ca);
                    emittedFallbackArgs = emittedFallbackArgs + 1u;
                }
            }
            fputc(')', out);
            break;
        }

        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                fputs("(!", out);
                VexEmit_condExpr(ctx, (*e).as.unary.operand);
                fputc(')', out);
            } else if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                readonly VexExpr *op = (*e).as.unary.operand;
                readonly VexFile *pcls = VexEmit_getPrimWrapperClass(ctx, op);
                if (pcls) {
                    VexStr vn = (*op).as.lit;
                    bool isInc = (*e).as.unary.op == VEX_TOK_PLUS_PLUS;
                    if (VexStr_equalsC((*pcls).className, "Reactive")) {
                        fprintf(out,
                                "({ typeof_unqual(%.*s.value) _vex_old = %s(&%.*s.value, 1, memory_order_acq_rel); typeof_unqual(%.*s.value) _vex_new = (typeof_unqual(%.*s.value))(_vex_old %s 1); if (%.*s.onSet != nullptr) { %.*s.onSet(_vex_new); } if (%.*s.onChange != nullptr) { %.*s.onChange(_vex_new); } _vex_new; })",
                                (i32) vn.len, vn.data,
                                isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                isInc ? "+" : "-",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data);
                    } else if (VexStr_equalsC((*pcls).className, "Atomic")) {
                        fprintf(out, "(%s(&%.*s.value, 1, memory_order_acq_rel) %s 1)",
                                isInc ? "atomic_fetch_add_explicit" : "atomic_fetch_sub_explicit",
                                (i32) vn.len, vn.data,
                                isInc ? "+" : "-");
                    } else if (VexStr_equalsC((*pcls).className, "Sync")) {
                        fprintf(out,
                                "({ while (atomic_exchange_explicit(&%.*s.locked.value, true, memory_order_acquire)) {} typeof_unqual(%.*s.value) _vex_new = %s%.*s.value; atomic_store_explicit(&%.*s.locked.value, false, memory_order_release); _vex_new; })",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data,
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data,
                                (i32) vn.len, vn.data);
                    } else if (VexStr_equalsC((*pcls).className, "Maybe")) {
                        fprintf(out, "({ %.*s.present = true; %s%.*s.value; })",
                                (i32) vn.len, vn.data,
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data);
                    } else {
                        VexStr pf = (*pcls).fields[0].name;
                        fprintf(out, "(%s%.*s.%.*s)",
                                isInc ? "++" : "--",
                                (i32) vn.len, vn.data,
                                (i32) pf.len, pf.data);
                    }
                } else if (VexEmit_isTargetAtomic(ctx, op)) {
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS
                              ? "(atomic_fetch_add_explicit(&("
                              : "(atomic_fetch_sub_explicit(&(", out);
                    VexEmit_emitAtomicLValue(ctx, op);
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS
                              ? "), 1, memory_order_acq_rel) + 1)"
                              : "), 1, memory_order_acq_rel) - 1)", out);
                } else {
                    fputc('(', out);
                    fputs((*e).as.unary.op == VEX_TOK_PLUS_PLUS ? "++" : "--", out);
                    VexEmit_expr(ctx, op);
                    fputc(')', out);
                }
            } else {
                fputc('(', out);
                VexEmit_op(out, (*e).as.unary.op);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.unary.operand);
                fputc(')', out);
            }
            break;

        case VEX_EXPR_BINARY: {
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                fputs("vex_checked_pow_f64((f64)(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                fputs("), (f64)(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                fputs("), __FILE__, __LINE__)", out);
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_SLASH || (*e).as.binary.op == VEX_TOK_PERCENT) {
                fputs((*e).as.binary.op == VEX_TOK_SLASH ? "VEX_DBG_DIV(" : "VEX_DBG_MOD(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                fputs(", ", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                fputs(", __FILE__, __LINE__)", out);
                break;
            }
            if (!(*ctx).inConstInit && ((*e).as.binary.op == VEX_TOK_SHL || (*e).as.binary.op == VEX_TOK_SHR)) {
                fputs((*e).as.binary.op == VEX_TOK_SHL ? "VEX_DBG_SHL(" : "VEX_DBG_SHR(", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                fputs(", ", out);
                VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                fputs(", __FILE__, __LINE__)", out);
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_AND || (*e).as.binary.op == VEX_TOK_OR) {
                fputc('(', out);
                VexEmit_condExpr(ctx, (*e).as.binary.left);
                fputs((*e).as.binary.op == VEX_TOK_AND ? " && " : " || ", out);
                VexEmit_condExpr(ctx, (*e).as.binary.right);
                fputc(')', out);
                break;
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ) {
                VexStr hType;
                bool lHandle = VexEmit_exprIsClassHandle(ctx, (*e).as.binary.left, &hType);
                bool rHandle = VexEmit_exprIsClassHandle(ctx, (*e).as.binary.right, &hType);
                if (lHandle && (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_NULL) {
                    if ((*e).as.binary.op == VEX_TOK_EQ) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".ptr == nullptr || ", out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".id == 0u)", out);
                    } else {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".ptr != nullptr && ", out);
                        VexEmit_expr(ctx, (*e).as.binary.left);
                        fputs(".id != 0u)", out);
                    }
                    break;
                }
                if (rHandle && (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_NULL) {
                    if ((*e).as.binary.op == VEX_TOK_EQ) {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".ptr == nullptr || ", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".id == 0u)", out);
                    } else {
                        fputc('(', out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".ptr != nullptr && ", out);
                        VexEmit_expr(ctx, (*e).as.binary.right);
                        fputs(".id != 0u)", out);
                    }
                    break;
                }
                if ((VexEmit_exprIsString(ctx, (*e).as.binary.left) ||
                     VexEmit_exprIsString(ctx, (*e).as.binary.right)) &&
                    (!(*e).as.binary.left || (*(*e).as.binary.left).kind != VEX_EXPR_NULL) &&
                    (!(*e).as.binary.right || (*(*e).as.binary.right).kind != VEX_EXPR_NULL)) {
                    if ((*e).as.binary.op == VEX_TOK_NEQ) {
                        fputc('!', out);
                    }
                    fputs("vex_str_eq(", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
                    fputc(')', out);
                    break;
                }
            }
            fputc('(', out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.left);
            fputc(' ', out);
            VexEmit_op(out, (*e).as.binary.op);
            fputc(' ', out);
            VexEmit_emitExprUnwrapped(ctx, (*e).as.binary.right);
            fputc(')', out);
            break;
        }
    }
}

static fn VexEmit_indent(FILE *out, i32 depth)
{
    for (i32 i = 0; i < depth; i++) {
        fputs("    ", out);
    }
}

static fn VexEmit_popContextsDownTo(VexEmitCtx *ctx, u32 targetDepth, i32 indentDepth)
{
    for (u32 d = (*ctx).ctxDepth; d > targetDepth; d--) {
        VexEmit_indent((*ctx).out, indentDepth);
        fprintf((*ctx).out, "vex_ctx_pop(_vex_ctx_%u);\n", (*ctx).ctxIds[d - 1u]);
    }
}

static bool VexEmit_fnv1aStringLit(VexStr lit, u32 *outHash)
{
    if (lit.len < 2u || lit.data[0] != '"' || lit.data[lit.len - 1u] != '"') {
        return false;
    }
    u32 h = 2166136261u;
    for (bytes i = 1u; i + 1u < lit.len; i++) {
        u8 b = (u8) lit.data[i];
        if (b == '\\' && i + 2u < lit.len) {
            i = i + 1u;
            u8 esc = (u8) lit.data[i];
            switch (esc) {
                case 'n': b = '\n'; break;
                case 'r': b = '\r'; break;
                case 't': b = '\t'; break;
                case '\\': b = '\\'; break;
                case '"': b = '"'; break;
                case '\'': b = '\''; break;
                case '0': b = '\0'; break;
                case 'x':
                    if (i + 2u < lit.len - 1u) {
                        u8 d1 = (u8) lit.data[i + 1u];
                        u8 d2 = (u8) lit.data[i + 2u];
                        u32 v1 = (d1 >= '0' && d1 <= '9') ? (u32) (d1 - '0') :
                                 (d1 >= 'a' && d1 <= 'f') ? (u32) (d1 - 'a' + 10) :
                                 (d1 >= 'A' && d1 <= 'F') ? (u32) (d1 - 'A' + 10) : 0u;
                        u32 v2 = (d2 >= '0' && d2 <= '9') ? (u32) (d2 - '0') :
                                 (d2 >= 'a' && d2 <= 'f') ? (u32) (d2 - 'a' + 10) :
                                 (d2 >= 'A' && d2 <= 'F') ? (u32) (d2 - 'A' + 10) : 0u;
                        b = (u8) ((v1 << 4u) | v2);
                        i = i + 2u;
                    } else {
                        b = esc;
                    }
                    break;
                default: b = esc; break;
            }
        }
        if (b == 0u) {
            break;
        }
        h = (h ^ (u32) b) * 16777619u;
    }
    *outHash = h;
    return true;
}

static bool VexEmit_enumCaseHash(readonly VexEmitCtx *ctx, readonly VexExpr *val, u32 *outHash)
{
    if (!ctx || !(*ctx).overseer || !val || (*val).kind != VEX_EXPR_MEMBER || !(*val).as.member.object) {
        return false;
    }
    readonly VexExpr *obj = (*val).as.member.object;
    VexStr enumName;
    enumName.data = nullptr;
    enumName.len = 0u;
    if ((*obj).kind == VEX_EXPR_IDENT) {
        enumName = (*obj).as.lit;
    } else if ((*obj).kind == VEX_EXPR_MEMBER) {
        enumName = (*obj).as.member.field;
    } else {
        return false;
    }
    if (!vex_overseer_find_enum((*ctx).overseer, enumName)) {
        return false;
    }
    u32 eh = 2166136261u;
    for (bytes c = 0u; c < enumName.len; c++) {
        eh = (eh ^ (u32) (u8) enumName.data[c]) * 16777619u;
    }
    eh = (eh ^ (u32) '.') * 16777619u;
    for (bytes c = 0u; c < (*val).as.member.field.len; c++) {
        eh = (eh ^ (u32) (u8) (*val).as.member.field.data[c]) * 16777619u;
    }
    if (eh == 0u) {
        eh = 1u;
    }
    *outHash = eh;
    return true;
}

static bool VexEmit_findSwitchMph(readonly u32 *hashes, bytes count,
                                  u32 *outMagic, u32 *outShift, u32 *outSize)
{
    if (count < 6u || count > 2048u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        for (bytes j = i + 1u; j < count; j++) {
            if (hashes[i] == hashes[j]) {
                return false;
            }
        }
    }
    u32 bMin = 3u;
    while ((1u << bMin) < (u32) count && bMin < 12u) {
        bMin = bMin + 1u;
    }
    u32 bMax = bMin + 2u;
    if (bMax > 12u) {
        bMax = 12u;
    }
    bool used[4096];
    u32 rng = 0x9E3779B9u;
    for (u32 b = bMin; b <= bMax; b++) {
        u32 m = 1u << b;
        u32 shift = 32u - b;
        for (u32 trial = 0u; trial < 16384u; trial++) {
            rng = rng ^ (rng << 13u);
            rng = rng ^ (rng >> 17u);
            rng = rng ^ (rng << 5u);
            u32 magic = rng | 1u;
            for (u32 s = 0u; s < m; s++) {
                used[s] = false;
            }
            bool ok = true;
            for (bytes i = 0u; i < count; i++) {
                u32 idx = (hashes[i] * magic) >> shift;
                if (used[idx]) {
                    ok = false;
                    break;
                }
                used[idx] = true;
            }
            if (ok) {
                *outMagic = magic;
                *outShift = shift;
                *outSize = m;
                return true;
            }
        }
    }
    return false;
}

static fn VexEmit_emitSwitchArms(VexEmitCtx *ctx, readonly VexStmt *s, i32 depth, bool isExhaustive)
{
    FILE *out = (*ctx).out;
    bool hasDefault = false;
    bool allArmsReturn = (*s).as.switchStmt.caseCount > 0u;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        VexEmit_indent(out, depth + 2);
        if ((*s).as.switchStmt.cases[c].isDefault) {
            fputs("default: {\n", out);
            hasDefault = true;
        } else {
            fprintf(out, "case %zu: {\n", c);
        }
        bytes bc = (*s).as.switchStmt.cases[c].bodyCount;
        if (bc == 0u || (*(*s).as.switchStmt.cases[c].body[bc - 1u]).kind != VEX_STMT_RETURN) {
            allArmsReturn = false;
        }
        VexEmit_stmts(ctx, (*s).as.switchStmt.cases[c].body, bc, depth + 3);
        VexEmit_indent(out, depth + 3);
        fputs("break;\n", out);
        VexEmit_indent(out, depth + 2);
        fputs("}\n", out);
    }
    if (!hasDefault) {
        VexEmit_indent(out, depth + 2);
        fputs("default: {\n", out);
        VexEmit_indent(out, depth + 3);
        fputs((isExhaustive && allArmsReturn) ? "abort();\n" : "break;\n", out);
        VexEmit_indent(out, depth + 2);
        fputs("}\n", out);
    }
}

static fn VexEmit_switchStmt(VexEmitCtx *ctx, readonly VexStmt *s, i32 depth)
{
    FILE *out = (*ctx).out;
    bytes totalLabels = 0u;
    readonly VexExpr *firstVal = nullptr;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            continue;
        }
        totalLabels = totalLabels + (*s).as.switchStmt.cases[c].valueCount;
        if (!firstVal && (*s).as.switchStmt.cases[c].valueCount > 0u) {
            firstVal = (*s).as.switchStmt.cases[c].values[0];
        }
    }
    bool dummySlice = false;
    VexStr swTy = VexEmit_inferExprType(ctx, (*s).as.switchStmt.expr, &dummySlice);
    bool isStringSw = VexEmit_exprIsString(ctx, (*s).as.switchStmt.expr) ||
                      (!dummySlice && VexStr_equalsC(swTy, "string"));

    if (isStringSw) {
        if (totalLabels >= 6u) {
            u32 *hashes = (u32*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(u32));
            bytes *armIdx = (bytes*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(bytes));
            readonly VexExpr **exprs = (readonly VexExpr**) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(VexExpr*));
            bytes li = 0u;
            bool allStrLit = true;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount && allStrLit; c++) {
                if ((*s).as.switchStmt.cases[c].isDefault) {
                    continue;
                }
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    readonly VexExpr *v = (*s).as.switchStmt.cases[c].values[vi];
                    if (!v || (*v).kind != VEX_EXPR_STRING || !VexEmit_fnv1aStringLit((*v).as.lit, &hashes[li])) {
                        allStrLit = false;
                        break;
                    }
                    armIdx[li] = c;
                    exprs[li] = v;
                    li = li + 1u;
                }
            }
            u32 magic = 0u;
            u32 shift = 0u;
            u32 m = 0u;
            if (allStrLit && VexEmit_findSwitchMph(hashes, totalLabels, &magic, &shift, &m)) {
                readonly VexExpr **slotExpr = (readonly VexExpr**) VexCompilerArena_alloc((*ctx).arena, m * sizeof(VexExpr*));
                i32 *slotArm = (i32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(i32));
                for (u32 si = 0u; si < m; si++) {
                    slotExpr[si] = nullptr;
                    slotArm[si] = -1;
                }
                for (bytes i = 0u; i < totalLabels; i++) {
                    u32 idx = (hashes[i] * magic) >> shift;
                    slotExpr[idx] = exprs[i];
                    slotArm[idx] = (i32) armIdx[i];
                }
                fputs("{\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("str _sw_s = (", out);
                VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
                fputs(");\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("i32 _sw_arm = -1;\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("if (_sw_s) {\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("u32 _sw_h = 2166136261u;\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("for (bytes _sw_i = 0u; _sw_s[_sw_i] != '\\0'; _sw_i++) {\n", out);
                VexEmit_indent(out, depth + 3);
                fputs("_sw_h = (_sw_h ^ (u32) (u8) _sw_s[_sw_i]) * 16777619u;\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "static const str _sw_keys[%u] = {", m);
                for (u32 si = 0u; si < m; si++) {
                    if (si > 0u) {
                        fputs(", ", out);
                    }
                    if (slotExpr[si]) {
                        VexEmit_expr(ctx, slotExpr[si]);
                    } else {
                        fputs("nullptr", out);
                    }
                }
                fputs("};\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "static const i32 _sw_arms[%u] = {", m);
                for (u32 si = 0u; si < m; si++) {
                    if (si > 0u) {
                        fputs(", ", out);
                    }
                    fprintf(out, "%d", slotArm[si]);
                }
                fputs("};\n", out);
                VexEmit_indent(out, depth + 2);
                fprintf(out, "u32 _sw_idx = (_sw_h * 0x%08Xu) >> %uu;\n", magic, shift);
                VexEmit_indent(out, depth + 2);
                fputs("if (_sw_keys[_sw_idx] && strcmp(_sw_s, _sw_keys[_sw_idx]) == 0) {\n", out);
                VexEmit_indent(out, depth + 3);
                fputs("_sw_arm = _sw_arms[_sw_idx];\n", out);
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth + 1);
                fputs("switch (_sw_arm) {\n", out);
                VexEmit_emitSwitchArms(ctx, s, depth, false);
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                return;
            }
        }
        fputs("{\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("str _sw_s = (", out);
        VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
        fputs(");\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("i32 _sw_arm = -1;\n", out);
        if (totalLabels > 0u) {
            VexEmit_indent(out, depth + 1);
            fputs("if (_sw_s) {\n", out);
            bool firstIf = true;
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                if ((*s).as.switchStmt.cases[c].isDefault || (*s).as.switchStmt.cases[c].valueCount == 0u) {
                    continue;
                }
                VexEmit_indent(out, depth + 2);
                fputs(firstIf ? "if (" : "} else if (", out);
                firstIf = false;
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    if (vi > 0u) {
                        fputs(" || ", out);
                    }
                    fputs("strcmp(_sw_s, ", out);
                    VexEmit_expr(ctx, (*s).as.switchStmt.cases[c].values[vi]);
                    fputs(") == 0", out);
                }
                fputs(") {\n", out);
                VexEmit_indent(out, depth + 3);
                fprintf(out, "_sw_arm = %zu;\n", c);
            }
            if (!firstIf) {
                VexEmit_indent(out, depth + 2);
                fputs("}\n", out);
            }
            VexEmit_indent(out, depth + 1);
            fputs("}\n", out);
        }
        VexEmit_indent(out, depth + 1);
        fputs("switch (_sw_arm) {\n", out);
        VexEmit_emitSwitchArms(ctx, s, depth, false);
        VexEmit_indent(out, depth + 1);
        fputs("}\n", out);
        VexEmit_indent(out, depth);
        fputs("}\n", out);
        return;
    }

    u32 probeHash = 0u;
    if (totalLabels >= 6u && firstVal && VexEmit_enumCaseHash(ctx, firstVal, &probeHash)) {
        u32 *hashes = (u32*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(u32));
        bytes *armIdx = (bytes*) VexCompilerArena_alloc((*ctx).arena, totalLabels * sizeof(bytes));
        bytes li = 0u;
        bool allEnum = true;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount && allEnum; c++) {
            if ((*s).as.switchStmt.cases[c].isDefault) {
                continue;
            }
            for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                if (!VexEmit_enumCaseHash(ctx, (*s).as.switchStmt.cases[c].values[vi], &hashes[li])) {
                    allEnum = false;
                    break;
                }
                armIdx[li] = c;
                li = li + 1u;
            }
        }
        u32 magic = 0u;
        u32 shift = 0u;
        u32 m = 0u;
        if (allEnum && VexEmit_findSwitchMph(hashes, totalLabels, &magic, &shift, &m)) {
            u32 *slotKey = (u32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(u32));
            i32 *slotArm = (i32*) VexCompilerArena_alloc((*ctx).arena, m * sizeof(i32));
            for (u32 si = 0u; si < m; si++) {
                slotKey[si] = 0u;
                slotArm[si] = -1;
            }
            for (bytes i = 0u; i < totalLabels; i++) {
                u32 idx = (hashes[i] * magic) >> shift;
                slotKey[idx] = hashes[i];
                slotArm[idx] = (i32) armIdx[i];
            }
            fputs("{\n", out);
            VexEmit_indent(out, depth + 1);
            fputs("u32 _sw_h = (u32) (", out);
            VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
            fputs(");\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "static const u32 _sw_keys[%u] = {", m);
            for (u32 si = 0u; si < m; si++) {
                if (si > 0u) {
                    fputs(", ", out);
                }
                fprintf(out, "0x%08Xu", slotKey[si]);
            }
            fputs("};\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "static const i32 _sw_arms[%u] = {", m);
            for (u32 si = 0u; si < m; si++) {
                if (si > 0u) {
                    fputs(", ", out);
                }
                fprintf(out, "%d", slotArm[si]);
            }
            fputs("};\n", out);
            VexEmit_indent(out, depth + 1);
            fprintf(out, "u32 _sw_idx = (_sw_h * 0x%08Xu) >> %uu;\n", magic, shift);
            VexEmit_indent(out, depth + 1);
            fputs("i32 _sw_arm = (_sw_keys[_sw_idx] == _sw_h) ? _sw_arms[_sw_idx] : -1;\n", out);
            VexEmit_indent(out, depth + 1);
            fputs("switch (_sw_arm) {\n", out);
            VexEmit_emitSwitchArms(ctx, s, depth, true);
            VexEmit_indent(out, depth + 1);
            fputs("}\n", out);
            VexEmit_indent(out, depth);
            fputs("}\n", out);
            return;
        }
    }

    fputs("switch (", out);
    VexEmit_emitExprUnwrapped(ctx, (*s).as.switchStmt.expr);
    fputs(") {\n", out);
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            VexEmit_indent(out, depth + 1);
            fputs("default: {\n", out);
        } else {
            for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                VexEmit_indent(out, depth + 1);
                fputs("case ", out);
                VexEmit_expr(ctx, (*s).as.switchStmt.cases[c].values[vi]);
                if (vi + 1u < (*s).as.switchStmt.cases[c].valueCount) {
                    fputs(":\n", out);
                } else {
                    fputs(": {\n", out);
                }
            }
        }
        VexEmit_stmts(ctx, (*s).as.switchStmt.cases[c].body,
                      (*s).as.switchStmt.cases[c].bodyCount, depth + 2);
        VexEmit_indent(out, depth + 2);
        fputs("break;\n", out);
        VexEmit_indent(out, depth + 1);
        fputs("}\n", out);
    }
    VexEmit_indent(out, depth);
    fputs("}\n", out);
}

static fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth)
{
    FILE *out = (*ctx).out;
    bytes saved = (*ctx).localCount;

    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        VexEmit_indent(out, depth);
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if ((*s).as.varDecl.isFnVar) {
                    if ((*s).as.varDecl.isFinal) {
                        fputs("const ", out);
                    }
                    VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                    fprintf(out, " (*%.*s)(", (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    if ((*s).as.varDecl.fnParamCount == 0u) {
                        fputs("void", out);
                    } else {
                        for (bytes pi = 0u; pi < (*s).as.varDecl.fnParamCount; pi++) {
                            if (pi > 0u) {
                                fputs(", ", out);
                            }
                            VexEmit_typeSpec(ctx, out, (*s).as.varDecl.fnParamTypes[pi],
                                             (*s).as.varDecl.fnParamSlices[pi]);
                        }
                    }
                    fputc(')', out);
                    if ((*s).as.varDecl.init) {
                        fputs(" = ", out);
                        if ((*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK) {
                            fprintf(out, "&_vex_noop_%u_%u", (*s).line, (*s).col);
                        } else {
                            VexEmit_expr(ctx, (*s).as.varDecl.init);
                        }
                    } else {
                        fputs(" = nullptr", out);
                    }
                    fputs(";\n", out);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx,
                                      (*s).as.varDecl.varName,
                                      VexStr_fromC("fn"),
                                      VexStr_fromC("fn"),
                                      empty, false, false);
                    VexEmitLocal *pushed = &(*ctx).locals[(*ctx).localCount - 1u];
                    (*pushed).isFnVar = true;
                    (*pushed).fnVariadic = (*s).as.varDecl.fnVariadic;
                    if ((*s).as.varDecl.fnParamCount > 0u) {
                        (*pushed).fnVarParam0 = (*s).as.varDecl.fnParamTypes[0];
                    }
                    break;
                }
                VexStr resolvedTy = VexEmit_substType(ctx, (*s).as.varDecl.typeName);
                readonly VexFile *rCls = VexEmit_findClass(ctx, resolvedTy);
                if (rCls) {
                    resolvedTy = (*rCls).className;
                }
                VexStr mangled = resolvedTy;
                if ((*s).as.varDecl.genericArgCount > 0u) {
                    VexStr subArgs[8];
                    bytes n = (*s).as.varDecl.genericArgCount < 8u ? (*s).as.varDecl.genericArgCount : 8u;
                    for (bytes g = 0u; g < n; g++) {
                        subArgs[g] = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[g]);
                    }
                    mangled = VexEmit_mangleGeneric((*ctx).arena, resolvedTy, subArgs, n);
                }
                if ((*s).as.varDecl.isFinal) {
                    fputs("const ", out);
                }
                if ((*s).as.varDecl.isAtomic) {
                    fputs("_Atomic ", out);
                }
                VexEmit_typeSpec(ctx, out, mangled, (*s).as.varDecl.isSlice);
                fprintf(out, " %.*s", (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                if ((*s).as.varDecl.arrayLen.len > 0u) {
                    fprintf(out, "[%.*s]", (i32) (*s).as.varDecl.arrayLen.len, (*s).as.varDecl.arrayLen.data);
                }
                if ((*s).as.varDecl.init) {
                    fputs(" = ", out);
                    readonly VexExpr *initE = (*s).as.varDecl.init;
                    readonly VexFile *lhsCls = VexEmit_findClass(ctx, resolvedTy);
                    bool emittedPolyInit = false;
                    if (VexEmit_isStatelessAbstract(lhsCls) &&
                        (*initE).kind == VEX_EXPR_CALL &&
                        (*initE).as.call.callee &&
                        (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT) {
                        VexStr subName = (*(*initE).as.call.callee).as.lit;
                        readonly VexFile *subCls = VexEmit_findClass(ctx, subName);
                        if (subCls && (*subCls).hasStruct && VexEmit_isSubclassOf(ctx, subName, resolvedTy)) {
                            VexStr subMangled = (*subCls).className;
                            if ((*initE).as.call.genericArgCount > 0u) {
                                VexStr subArgs[8];
                                bytes n = (*initE).as.call.genericArgCount < 8u ? (*initE).as.call.genericArgCount : 8u;
                                for (bytes g = 0u; g < n; g++) {
                                    subArgs[g] = VexEmit_substType(ctx, (*initE).as.call.genericArgs[g]);
                                }
                                subMangled = VexEmit_mangleGeneric((*ctx).arena, subName, subArgs, n);
                            } else if ((*subCls).genericParamCount > 0u && (*s).as.varDecl.genericArgCount > 0u) {
                                VexStr subArgs[8];
                                bytes n = (*s).as.varDecl.genericArgCount < 8u ? (*s).as.varDecl.genericArgCount : 8u;
                                for (bytes g = 0u; g < n; g++) {
                                    subArgs[g] = VexEmit_substType(ctx, (*s).as.varDecl.genericArgs[g]);
                                }
                                subMangled = VexEmit_mangleGeneric((*ctx).arena, subName, subArgs, n);
                            }
                            fprintf(out, "%.*s_to_%.*s(%.*s_%zu(vex_ctx_arena()",
                                    (i32) subMangled.len, subMangled.data,
                                    (i32) mangled.len, mangled.data,
                                    (i32) subMangled.len, subMangled.data,
                                    (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                fputs(", ", out);
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                            fputs("))", out);
                            emittedPolyInit = true;
                        }
                    }
                    if (emittedPolyInit) {
                    } else if ((*s).as.varDecl.isSlice && (*initE).kind == VEX_EXPR_VIEW_LIT) {
                        VexEmit_emitViewLit(ctx, initE, mangled);
                    } else if (((*initE).kind == VEX_EXPR_NULL || (*initE).kind == VEX_EXPR_EMPTY_BLOCK) &&
                               VexEmit_isAggregateZeroType(ctx, mangled, (*s).as.varDecl.isSlice)) {
                        fputs("{0}", out);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 8u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Virtual_", 8u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 8u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 8u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if ((*initE).kind == VEX_EXPR_IDENT &&
                               VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len > 5u &&
                               memcmp(VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data, "Mail_", 5u) == 0 &&
                               VexStr_equals(
                                   (VexStr){ VexEmit_findLocalMangledType(ctx, (*initE).as.lit).data + 5u,
                                             VexEmit_findLocalMangledType(ctx, (*initE).as.lit).len - 5u },
                                   mangled)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else if (lhsCls && (*lhsCls).isPrimitive && (*lhsCls).primitiveFieldCount > 0u &&
                               !(*s).as.varDecl.isSlice &&
                               !((*initE).kind == VEX_EXPR_IDENT &&
                                 VexEmit_findClass(ctx, VexEmit_findLocalType(ctx, (*initE).as.lit)) == lhsCls) &&
                               !((*initE).kind == VEX_EXPR_CALL && (*initE).as.call.callee &&
                                 (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                                 VexEmit_findClass(ctx, (*(*initE).as.call.callee).as.lit) == lhsCls)) {
                        VexStr primFld = (*lhsCls).fields[0].name;
                        if (VexStr_equalsC((*lhsCls).className, "Virtual")) {
                            bool isVArr = mangled.len >= 14u && memcmp(mangled.data, "Virtual_Array_", 14u) == 0;
                            bool isVStr = VexStr_equalsC(mangled, "Virtual_string");
                            fprintf(out, "({ %.*s _vv = { .value = ", (i32) mangled.len, mangled.data);
                            if (isVArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            if (isVArr) {
                                fputs(" }; bytes _vbl = _vv.value.data.len * sizeof(*_vv.value.data.ptr); _vv.gpuBuf = vex_virtual_alloc(&_vv.device, _vv.value.data.ptr, _vbl); _vv.byteLen = _vbl; _vv; })", out);
                            } else if (isVStr) {
                                fputs(" }; bytes _vbl = _vv.value ? (strlen(_vv.value) + 1u) : 0u; _vv.gpuBuf = vex_virtual_alloc(&_vv.device, _vv.value, _vbl); _vv.byteLen = _vbl; _vv; })", out);
                            } else {
                                fputs(" }; _vv.gpuBuf = vex_virtual_alloc(&_vv.device, &_vv.value, sizeof(_vv.value)); _vv.byteLen = sizeof(_vv.value); _vv; })", out);
                            }
                        } else if (VexStr_equalsC((*lhsCls).className, "Mail")) {
                            bool isMArr = mangled.len >= 11u && memcmp(mangled.data, "Mail_Array_", 11u) == 0;
                            fprintf(out, "({ %.*s _mm = { .value = ", (i32) mangled.len, mangled.data);
                            if (isMArr) {
                                VexEmit_expr(ctx, initE);
                            } else {
                                VexEmit_emitExprUnwrapped(ctx, initE);
                            }
                            fputs(" }; _mm.elemSize = sizeof(_mm.value); _mm.box = vex_mail_alloc(_mm.elemSize, &_mm.value); _mm; })", out);
                        } else {
                            fprintf(out, "((%.*s){ .%.*s = ",
                                    (i32) mangled.len, mangled.data,
                                    (i32) primFld.len, primFld.data);
                            VexEmit_emitExprUnwrapped(ctx, initE);
                            if (VexStr_equalsC((*lhsCls).className, "Maybe")) {
                                fputs(", .present = true", out);
                            } else if (VexStr_equalsC((*lhsCls).className, "Probable")) {
                                fputs(", .weight = 1u, .total = 2u", out);
                            }
                            fputs(" })", out);
                        }
                    } else if ((*s).as.varDecl.genericArgCount > 0u &&
                               (*initE).kind == VEX_EXPR_CALL &&
                               (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                               (VexStr_equals((*(*initE).as.call.callee).as.lit, (*s).as.varDecl.typeName) ||
                                (lhsCls && VexEmit_findClass(ctx, (*(*initE).as.call.callee).as.lit) == lhsCls)) &&
                               (*initE).as.call.genericArgCount == 0u) {
                        readonly VexFile *vcls = VexEmit_findClass(ctx, (*s).as.varDecl.typeName);
                        if (vcls && (*vcls).isPrimitive) {
                            fprintf(out, "%.*s_%zu(",
                                    (i32) mangled.len, mangled.data, (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                if (a > 0u) {
                                    fputs(", ", out);
                                }
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                        } else {
                            fprintf(out, "%.*s_%zu(vex_ctx_arena()",
                                    (i32) mangled.len, mangled.data, (*initE).as.call.argCount);
                            for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                                fputs(", ", out);
                                VexEmit_expr(ctx, (*initE).as.call.args[a]);
                            }
                        }
                        fputc(')', out);
                    } else if (!(*s).as.varDecl.isSlice &&
                               (!lhsCls || !(*lhsCls).isPrimitive)) {
                        VexEmit_emitExprUnwrapped(ctx, initE);
                    } else {
                        VexEmit_expr(ctx, initE);
                    }
                } else {
                    fputs(" = {0}", out);
                }
                fputs(";\n", out);
                VexEmit_pushLocal(ctx,
                                  (*s).as.varDecl.varName,
                                  resolvedTy,
                                  mangled,
                                  (*s).as.varDecl.arrayLen,
                                  (*s).as.varDecl.isSlice,
                                  (*s).as.varDecl.isAtomic);
                break;
            }

            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                readonly VexFile *primTgtCls = VexEmit_getPrimWrapperClass(ctx, tgt);
                if (primTgtCls &&
                    !((*s).as.assign.op == VEX_TOK_ASSIGN &&
                      VexEmit_getPrimWrapperClass(ctx, (*s).as.assign.value) == primTgtCls)) {
                    VexEmit_emitPrimWrite(ctx, (*tgt).as.lit, primTgtCls,
                                          (*s).as.assign.op, (*s).as.assign.value);
                    break;
                }
                if (VexEmit_isTargetAtomic(ctx, tgt)) {
                    VexTokenKind aop = (*s).as.assign.op;
                    if (aop == VEX_TOK_ASSIGN) {
                        fputs("atomic_store_explicit(&(", out);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("), ", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(", memory_order_release);\n", out);
                        break;
                    }
                    if (aop == VEX_TOK_PLUS_ASSIGN || aop == VEX_TOK_MINUS_ASSIGN ||
                        aop == VEX_TOK_AMP_ASSIGN || aop == VEX_TOK_PIPE_ASSIGN ||
                        aop == VEX_TOK_CARET_ASSIGN) {
                        string fnName = "atomic_fetch_add_explicit";
                        if (aop == VEX_TOK_MINUS_ASSIGN) {
                            fnName = "atomic_fetch_sub_explicit";
                        } else if (aop == VEX_TOK_AMP_ASSIGN) {
                            fnName = "atomic_fetch_and_explicit";
                        } else if (aop == VEX_TOK_PIPE_ASSIGN) {
                            fnName = "atomic_fetch_or_explicit";
                        } else if (aop == VEX_TOK_CARET_ASSIGN) {
                            fnName = "atomic_fetch_xor_explicit";
                        }
                        fprintf(out, "%s(&(", fnName);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("), ", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(", memory_order_acq_rel);\n", out);
                        break;
                    }
                    if (aop == VEX_TOK_STAR_ASSIGN || aop == VEX_TOK_SLASH_ASSIGN ||
                        aop == VEX_TOK_PERCENT_ASSIGN || aop == VEX_TOK_SHL_ASSIGN ||
                        aop == VEX_TOK_SHR_ASSIGN) {
                        string binOp = "*";
                        if (aop == VEX_TOK_SLASH_ASSIGN) {
                            binOp = "/";
                        } else if (aop == VEX_TOK_PERCENT_ASSIGN) {
                            binOp = "%";
                        } else if (aop == VEX_TOK_SHL_ASSIGN) {
                            binOp = "<<";
                        } else if (aop == VEX_TOK_SHR_ASSIGN) {
                            binOp = ">>";
                        }
                        fputs("{ auto _vex_ap = &(", out);
                        VexEmit_emitAtomicLValue(ctx, tgt);
                        fputs("); auto _vex_old = atomic_load_explicit(_vex_ap, memory_order_relaxed); auto _vex_rhs = (", out);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fprintf(out, "); auto _vex_new = _vex_old; do { _vex_new = (_vex_old %s _vex_rhs); } while (!atomic_compare_exchange_weak_explicit(_vex_ap, &_vex_old, _vex_new, memory_order_acq_rel, memory_order_relaxed)); }\n", binOp);
                        break;
                    }
                }
                if (tgt && (*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                    ((*(*s).as.assign.value).kind == VEX_EXPR_NULL ||
                     (*(*s).as.assign.value).kind == VEX_EXPR_EMPTY_BLOCK)) {
                    if ((*tgt).kind == VEX_EXPR_IDENT) {
                        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*tgt).as.lit);
                        if (loc && VexEmit_isAggregateZeroType(ctx, (*loc).mangledType, (*loc).isSlice)) {
                            fprintf(out, "%.*s = (", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                            VexEmit_typeSpec(ctx, out, (*loc).mangledType, (*loc).isSlice);
                            fputs("){0};\n", out);
                            break;
                        }
                    } else if ((*tgt).kind == VEX_EXPR_MEMBER) {
                        VexStr fty;
                        readonly VexField *fld = VexEmit_resolveMemberField(ctx, tgt, &fty);
                        if (fld && VexEmit_isAggregateZeroType(ctx, fty, (*fld).isSlice)) {
                            VexEmit_expr(ctx, tgt);
                            fputs(" = (", out);
                            VexEmit_typeSpec(ctx, out, fty, (*fld).isSlice);
                            fputs("){0};\n", out);
                            break;
                        }
                    } else if ((*tgt).kind == VEX_EXPR_INDEX) {
                        VexStr hty;
                        if (VexEmit_exprIsClassHandle(ctx, tgt, &hty)) {
                            VexEmit_expr(ctx, tgt);
                            fputs(" = (", out);
                            VexEmit_typeSpec(ctx, out, hty, false);
                            fputs("){0};\n", out);
                            break;
                        }
                    }
                }
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT && VexEmit_isLocalAtomic(ctx, (*tgt).as.lit)) {
                    fprintf(out, "%.*s", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER && (*tgt).as.member.object &&
                           (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                    VexEmit_selfFieldAccess(ctx, (*tgt).as.member.field);
                } else {
                    VexEmit_expr(ctx, tgt);
                }
                fputc(' ', out);
                VexEmit_op(out, (*s).as.assign.op);
                fputc(' ', out);
                if (primTgtCls) {
                    VexEmit_expr(ctx, (*s).as.assign.value);
                } else {
                    VexEmit_emitExprUnwrapped(ctx, (*s).as.assign.value);
                }
                fputs(";\n", out);
                break;
            }

            case VEX_STMT_RETURN:
                if ((*ctx).ctxDepth > 0u) {
                    if ((*s).as.ret.value) {
                        fputs("{\n", out);
                        VexEmit_indent(out, depth + 1);
                        VexEmit_typeSpec(ctx, out, (*ctx).activeReturnType, (*ctx).activeReturnIsSlice);
                        fputs(" _vex_ret = ", out);
                        if (((*(*s).as.ret.value).kind == VEX_EXPR_NULL ||
                             (*(*s).as.ret.value).kind == VEX_EXPR_EMPTY_BLOCK) &&
                            VexEmit_isAggregateZeroType(ctx, (*ctx).activeReturnType, (*ctx).activeReturnIsSlice)) {
                            fputs("{0}", out);
                        } else {
                            readonly VexFile *retCls = VexEmit_findClass(ctx, (*ctx).activeReturnType);
                            readonly VexFile *valCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.ret.value);
                            if (valCls && valCls != retCls) {
                                VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                            } else {
                                VexEmit_expr(ctx, (*s).as.ret.value);
                            }
                        }
                        fputs(";\n", out);
                        VexEmit_popContextsDownTo(ctx, 0u, depth + 1);
                        VexEmit_indent(out, depth + 1);
                        fputs("return _vex_ret;\n", out);
                        VexEmit_indent(out, depth);
                        fputs("}\n", out);
                    } else {
                        fputs("{\n", out);
                        VexEmit_popContextsDownTo(ctx, 0u, depth + 1);
                        VexEmit_indent(out, depth + 1);
                        fputs((*ctx).inConstruct ? "return self;\n" : "return;\n", out);
                        VexEmit_indent(out, depth);
                        fputs("}\n", out);
                    }
                    break;
                }
                if ((*s).as.ret.value) {
                    fputs("return ", out);
                    if (((*(*s).as.ret.value).kind == VEX_EXPR_NULL ||
                         (*(*s).as.ret.value).kind == VEX_EXPR_EMPTY_BLOCK) &&
                        VexEmit_isAggregateZeroType(ctx, (*ctx).activeReturnType, (*ctx).activeReturnIsSlice)) {
                        fputc('(', out);
                        VexEmit_typeSpec(ctx, out, (*ctx).activeReturnType, (*ctx).activeReturnIsSlice);
                        fputs("){0}", out);
                    } else {
                        readonly VexFile *retCls = VexEmit_findClass(ctx, (*ctx).activeReturnType);
                        readonly VexFile *valCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.ret.value);
                        if (valCls && valCls != retCls) {
                            VexEmit_emitExprUnwrapped(ctx, (*s).as.ret.value);
                        } else {
                            VexEmit_expr(ctx, (*s).as.ret.value);
                        }
                    }
                    fputs(";\n", out);
                } else {
                    fputs((*ctx).inConstruct ? "return self;\n" : "return;\n", out);
                }
                break;

            case VEX_STMT_IF:
                fputs("if (", out);
                VexEmit_condExpr(ctx, (*s).as.ifStmt.cond);
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth + 1);
                VexEmit_indent(out, depth);
                if ((*s).as.ifStmt.elseCount > 0u) {
                    fputs("} else {\n", out);
                    VexEmit_stmts(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth + 1);
                    VexEmit_indent(out, depth);
                }
                fputs("}\n", out);
                break;

            case VEX_STMT_WHILE:
                if ((*ctx).loopDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                fputs("while (", out);
                VexEmit_condExpr(ctx, (*s).as.whileStmt.cond);
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                break;

            case VEX_STMT_FOR_C: {
                if ((*ctx).loopDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                bool mixedTypes = false;
                for (bytes k = 1u; k < (*s).as.forC.initCount; k++) {
                    if (!VexStr_equals((*s).as.forC.inits[k].typeName, (*s).as.forC.inits[0].typeName) ||
                        (*s).as.forC.inits[k].isSlice != (*s).as.forC.inits[0].isSlice) {
                        mixedTypes = true;
                        break;
                    }
                }
                if (mixedTypes) {
                    fputs("{\n", out);
                    for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                        VexEmit_indent(out, depth + 1);
                        VexStr initCTy = (*s).as.forC.inits[k].typeName;
                        if ((*s).as.forC.inits[k].genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forC.inits[k].genericArgCount < 8u ? (*s).as.forC.inits[k].genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forC.inits[k].genericArgs[g]);
                            }
                            initCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, initCTy), subArgs, gn);
                        }
                        if (initCTy.len > 0u) {
                            VexEmit_typeSpec(ctx, out, initCTy, (*s).as.forC.inits[k].isSlice);
                        } else {
                            fputs("i64", out);
                        }
                        fprintf(out, " %.*s",
                                (i32) (*s).as.forC.inits[k].varName.len,
                                (*s).as.forC.inits[k].varName.data);
                        if ((*s).as.forC.inits[k].init) {
                            fputs(" = ", out);
                            readonly VexFile *lCls = VexEmit_findClass(ctx, (*s).as.forC.inits[k].typeName);
                            readonly VexFile *rCls = VexEmit_getPrimWrapperClass(ctx, (*s).as.forC.inits[k].init);
                            if (rCls && rCls != lCls) {
                                VexEmit_emitExprUnwrapped(ctx, (*s).as.forC.inits[k].init);
                            } else {
                                VexEmit_expr(ctx, (*s).as.forC.inits[k].init);
                            }
                        }
                        fputs(";\n", out);
                        VexStr empty;
                        empty.data = nullptr;
                        empty.len = 0u;
                        VexEmit_pushLocal(ctx,
                                          (*s).as.forC.inits[k].varName,
                                          (*s).as.forC.inits[k].typeName,
                                          initCTy,
                                          empty, (*s).as.forC.inits[k].isSlice, false);
                    }
                    VexEmit_indent(out, depth + 1);
                    fputs("for (; ", out);
                } else {
                    fputs("for (", out);
                    if ((*s).as.forC.initCount > 0u) {
                        VexStr headCTy = (*s).as.forC.inits[0].typeName;
                        if ((*s).as.forC.inits[0].genericArgCount > 0u) {
                            VexStr subArgs[8];
                            bytes gn = (*s).as.forC.inits[0].genericArgCount < 8u ? (*s).as.forC.inits[0].genericArgCount : 8u;
                            for (bytes g = 0u; g < gn; g++) {
                                subArgs[g] = VexEmit_substType(ctx, (*s).as.forC.inits[0].genericArgs[g]);
                            }
                            headCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, headCTy), subArgs, gn);
                        }
                        if (headCTy.len > 0u) {
                            VexEmit_typeSpec(ctx, out, headCTy, (*s).as.forC.inits[0].isSlice);
                        } else {
                            fputs("i64", out);
                        }
                        fputc(' ', out);
                        for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                            if (k > 0u) {
                                fputs(", ", out);
                            }
                            fprintf(out, "%.*s",
                                    (i32) (*s).as.forC.inits[k].varName.len,
                                    (*s).as.forC.inits[k].varName.data);
                            if ((*s).as.forC.inits[k].init) {
                                fputs(" = ", out);
                                readonly VexExpr *fi = (*s).as.forC.inits[k].init;
                                readonly VexFile *lCls = VexEmit_findClass(ctx, (*s).as.forC.inits[k].typeName);
                                readonly VexFile *rCls = VexEmit_getPrimWrapperClass(ctx, fi);
                                if (!(*s).as.forC.inits[k].isSlice && rCls && rCls != lCls) {
                                    VexEmit_emitExprUnwrapped(ctx, fi);
                                } else {
                                    VexEmit_expr(ctx, fi);
                                }
                            }
                            VexStr empty;
                            empty.data = nullptr;
                            empty.len = 0u;
                            VexEmit_pushLocal(ctx,
                                              (*s).as.forC.inits[k].varName,
                                              (*s).as.forC.inits[k].typeName,
                                              headCTy,
                                              empty, (*s).as.forC.inits[k].isSlice, false);
                        }
                    }
                    fputs("; ", out);
                }
                if ((*s).as.forC.cond) {
                    VexEmit_condExpr(ctx, (*s).as.forC.cond);
                }
                fputs("; ", out);
                if ((*s).as.forC.stepStmt) {
                    readonly VexStmt *st = (*s).as.forC.stepStmt;
                    VexEmit_expr(ctx, (*st).as.assign.target);
                    fputc(' ', out);
                    VexEmit_op(out, (*st).as.assign.op);
                    fputc(' ', out);
                    VexEmit_expr(ctx, (*st).as.assign.value);
                } else if ((*s).as.forC.step) {
                    VexEmit_expr(ctx, (*s).as.forC.step);
                }
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount, mixedTypes ? depth + 2 : depth + 1);
                VexEmit_indent(out, mixedTypes ? depth + 1 : depth);
                fputs("}\n", out);
                if (mixedTypes) {
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                }
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).localCount = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                if ((*ctx).loopDepth >= 32u) {
                    vex_err_emit_depth_loop_nesting_depth_exceeds_limit();
                    (*ctx).hadError = true;
                    break;
                }
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                VexStr sliceElem;
                bool isSliceIt = VexEmit_exprIsSlice(ctx, (*s).as.forIn.iterable, &sliceElem);
                fputs("{\n", out);
                if (isSliceIt) {
                    VexStr elemTy = sliceElem;
                    VexEmit_indent(out, depth + 1);
                    VexEmit_typeSpec(ctx, out, elemTy, true);
                    fputs(" _vex_it = ", out);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (bytes _vex_idx = 0u; _vex_idx < _vex_it.len; _vex_idx = _vex_idx + 1u) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexStr varBaseTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : elemTy;
                    VexStr varCTy = varBaseTy;
                    if ((*s).as.forIn.genericArgCount > 0u) {
                        VexStr subArgs[8];
                        bytes gn = (*s).as.forIn.genericArgCount < 8u ? (*s).as.forIn.genericArgCount : 8u;
                        for (bytes g = 0u; g < gn; g++) {
                            subArgs[g] = VexEmit_substType(ctx, (*s).as.forIn.genericArgs[g]);
                        }
                        varCTy = VexEmit_mangleGeneric((*ctx).arena, VexEmit_substType(ctx, varCTy), subArgs, gn);
                    }
                    VexEmit_typeSpec(ctx, out, varCTy, (*s).as.forIn.isSlice);
                    fprintf(out, " %.*s = _vex_it.ptr[_vex_idx];\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varBaseTy, varCTy, empty, (*s).as.forIn.isSlice, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                } else {
                    VexEmit_indent(out, depth + 1);
                    fputs("VexRange _vex_r = ", out);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (", out);
                    if ((*s).as.forIn.typeName.len > 0u) {
                        VexEmit_typeCtx(ctx, out, (*s).as.forIn.typeName);
                    } else {
                        fputs("i64", out);
                    }
                    fprintf(out, " %.*s = _vex_r.min; %.*s < _vex_r.max; %.*s = %.*s + 1) {\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, (*s).as.forIn.typeName,
                                      (*s).as.forIn.typeName, empty, false, false);
                    VexEmit_stmts(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth + 2);
                }
                VexEmit_indent(out, depth + 1);
                fputs("}\n", out);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).localCount = loopSaved;
                break;
            }

            case VEX_STMT_SWITCH:
                VexEmit_switchStmt(ctx, s, depth);
                break;

            case VEX_STMT_BREAK:
                if ((*ctx).loopDepth > 0u && (*ctx).loopDepth <= 32u &&
                    (*ctx).ctxDepth > (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u]) {
                    fputs("{\n", out);
                    VexEmit_popContextsDownTo(ctx, (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u], depth + 1);
                    VexEmit_indent(out, depth + 1);
                    fputs("break;\n", out);
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                } else {
                    fputs("break;\n", out);
                }
                break;

            case VEX_STMT_CONTINUE:
                if ((*ctx).loopDepth > 0u && (*ctx).loopDepth <= 32u &&
                    (*ctx).ctxDepth > (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u]) {
                    fputs("{\n", out);
                    VexEmit_popContextsDownTo(ctx, (*ctx).loopCtxDepths[(*ctx).loopDepth - 1u], depth + 1);
                    VexEmit_indent(out, depth + 1);
                    fputs("continue;\n", out);
                    VexEmit_indent(out, depth);
                    fputs("}\n", out);
                } else {
                    fputs("continue;\n", out);
                }
                break;

            case VEX_STMT_DECONSTRUCT: {
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*tgt).as.lit);
                    if (loc && (*loc).isSlice) {
                        fprintf(out, "vex_arena_free_raw(nullptr, %.*s.ptr, __FILE__, __LINE__); ",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        fprintf(out, "%.*s.ptr = nullptr; %.*s.len = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    VexStr rawType = VexEmit_findLocalType(ctx, (*tgt).as.lit);
                    VexStr ltype = VexEmit_findLocalMangledType(ctx, (*tgt).as.lit);
                    readonly VexFile *targetCls = VexEmit_findClass(ctx, rawType);
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Array")) {
                        fprintf(out, "vex_arena_free_raw(nullptr, %.*s.data.ptr, __FILE__, __LINE__); %.*s.data.ptr = nullptr; %.*s.data.len = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Virtual")) {
                        fprintf(out, "vex_virtual_free(%.*s.device, %.*s.gpuBuf); %.*s.gpuBuf = 0u; %.*s.device = 0u; %.*s.byteOffset = 0u; %.*s.byteLen = 0u; %.*s.dirtyOnGpu = false;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && (*targetCls).isPrimitive && VexStr_equalsC((*targetCls).className, "Mail")) {
                        fprintf(out, "vex_mail_free(%.*s.box); %.*s.box = 0u; %.*s.elemSize = 0u;\n",
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        break;
                    }
                    if (targetCls && VexEmit_classHasClose(targetCls)) {
                        fprintf(out, "%.*s_close(%.*s); ",
                                (i32) ltype.len, ltype.data,
                                (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                    }
                    fprintf(out, "vex_arena_free_handle(&%.*s.id, (void**) &%.*s.ptr, __FILE__, __LINE__);\n",
                            (i32) (*tgt).as.lit.len, (*tgt).as.lit.data,
                            (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                    break;
                }
                if (tgt && (*tgt).kind == VEX_EXPR_MEMBER) {
                    VexStr fty;
                    readonly VexField *fld = VexEmit_resolveMemberField(ctx, tgt, &fty);
                    if (fld && (*fld).isSlice) {
                        fputs("vex_arena_free_raw(nullptr, (", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(").ptr, __FILE__, __LINE__); ", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(".ptr = nullptr; ", out);
                        VexEmit_expr(ctx, tgt);
                        fputs(".len = 0u;\n", out);
                        break;
                    }
                    if (fld) {
                        readonly VexFile *targetCls = VexEmit_findClass(ctx, (*fld).typeName);
                        if (targetCls && (*targetCls).hasStruct) {
                            if (VexEmit_classHasClose(targetCls)) {
                                fprintf(out, "%.*s_close(", (i32) fty.len, fty.data);
                                VexEmit_expr(ctx, tgt);
                                fputs("); ", out);
                            }
                            fputs("vex_arena_free_handle(&(", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").id, (void**) &(", out);
                            VexEmit_expr(ctx, tgt);
                            fputs(").ptr, __FILE__, __LINE__);\n", out);
                            break;
                        }
                    }
                }
                fputs("(void) 0;\n", out);
                break;
            }

            case VEX_STMT_EXPR:
                VexEmit_expr(ctx, (*s).as.exprStmt.expr);
                fputs(";\n", out);
                break;

            case VEX_STMT_BLOCK:
                fputs("{\n", out);
                VexEmit_stmts(ctx, (*s).as.block.stmts, (*s).as.block.count, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                break;
        }
    }

    (*ctx).localCount = saved;
}

static fn VexEmit_hoistExprLambdas(VexEmitCtx *ctx, readonly VexExpr *e);
static fn VexEmit_hoistStmtLambdas(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count);

static fn VexEmit_hoistExprLambdas(VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_LAMBDA: {
            VexEmit_hoistStmtLambdas(ctx, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            FILE *out = (*ctx).out;
            fputs("[[maybe_unused]] static ", out);
            VexEmit_typeSpec(ctx, out, (*e).as.lambda.returnType, (*e).as.lambda.returnIsSlice);
            fprintf(out, " _vex_lambda_%u(", (*e).as.lambda.lambdaId);
            if ((*e).as.lambda.paramCount == 0u) {
                fputs("void", out);
            } else {
                for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", out);
                    }
                    fputs("[[maybe_unused]] ", out);
                    if ((*e).as.lambda.params[p].isFinal) {
                        fputs("const ", out);
                    }
                    VexEmit_typeSpec(ctx, out, (*e).as.lambda.params[p].typeName,
                                     (*e).as.lambda.params[p].isSlice);
                    fprintf(out, " %.*s",
                            (i32) (*e).as.lambda.params[p].name.len,
                            (*e).as.lambda.params[p].name.data);
                }
            }
            fputs(")\n{\n", out);
            bytes saved = (*ctx).localCount;
            VexStr savedRet = (*ctx).activeReturnType;
            bool savedRetSl = (*ctx).activeReturnIsSlice;
            (*ctx).localCount = 0u;
            (*ctx).activeReturnType = (*e).as.lambda.returnType;
            (*ctx).activeReturnIsSlice = (*e).as.lambda.returnIsSlice;
            VexStr empty;
            empty.data = nullptr;
            empty.len = 0u;
            for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                VexEmit_pushLocal(ctx, (*e).as.lambda.params[p].name,
                                  (*e).as.lambda.params[p].typeName,
                                  (*e).as.lambda.params[p].typeName,
                                  empty, (*e).as.lambda.params[p].isSlice,
                                  (*e).as.lambda.params[p].isAtomic);
            }
            VexEmit_stmts(ctx, (*e).as.lambda.body, (*e).as.lambda.bodyCount, 1);
            (*ctx).localCount = saved;
            (*ctx).activeReturnType = savedRet;
            (*ctx).activeReturnIsSlice = savedRetSl;
            fputs("}\n\n", out);
            break;
        }
        case VEX_EXPR_MEMBER:
            VexEmit_hoistExprLambdas(ctx, (*e).as.member.object);
            break;
        case VEX_EXPR_INDEX:
            VexEmit_hoistExprLambdas(ctx, (*e).as.index.object);
            VexEmit_hoistExprLambdas(ctx, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.object);
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.start);
            VexEmit_hoistExprLambdas(ctx, (*e).as.slice.end);
            break;
        case VEX_EXPR_CALL:
            VexEmit_hoistExprLambdas(ctx, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexEmit_hoistExprLambdas(ctx, (*e).as.call.args[i]);
            }
            break;
        case VEX_EXPR_CAST:
            VexEmit_hoistExprLambdas(ctx, (*e).as.cast.operand);
            break;
        case VEX_EXPR_UNARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexEmit_hoistExprLambdas(ctx, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_BINARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.binary.left);
            VexEmit_hoistExprLambdas(ctx, (*e).as.binary.right);
            break;
        case VEX_EXPR_TERNARY:
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.cond);
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.thenExpr);
            VexEmit_hoistExprLambdas(ctx, (*e).as.ternary.elseExpr);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexEmit_hoistExprLambdas(ctx, (*e).as.viewLit.items[i]);
            }
            break;
        default:
            break;
    }
}

static fn VexEmit_hoistStmtLambdas(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if ((*s).as.varDecl.isFnVar && (*s).as.varDecl.init &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK) {
                    FILE *out = (*ctx).out;
                    fputs("static ", out);
                    VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                    fprintf(out, " _vex_noop_%u_%u(", (*s).line, (*s).col);
                    if ((*s).as.varDecl.fnParamCount == 0u) {
                        fputs("void", out);
                    } else {
                        for (bytes pi = 0u; pi < (*s).as.varDecl.fnParamCount; pi++) {
                            if (pi > 0u) {
                                fputs(", ", out);
                            }
                            fputs("[[maybe_unused]] ", out);
                            VexEmit_typeSpec(ctx, out, (*s).as.varDecl.fnParamTypes[pi],
                                             (*s).as.varDecl.fnParamSlices[pi]);
                            fprintf(out, " _vex_p%zu", pi);
                        }
                    }
                    fputs(")\n{\n", out);
                    if ((*s).as.varDecl.fnReturnType.len > 0u &&
                        !VexStr_equalsC((*s).as.varDecl.fnReturnType, "fn")) {
                        fputs("    return (", out);
                        VexEmit_typeCtx(ctx, out, (*s).as.varDecl.fnReturnType);
                        fputs("){0};\n", out);
                    }
                    fputs("}\n\n", out);
                }
                VexEmit_hoistExprLambdas(ctx, (*s).as.varDecl.init);
                break;
            case VEX_STMT_ASSIGN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.assign.target);
                VexEmit_hoistExprLambdas(ctx, (*s).as.assign.value);
                break;
            case VEX_STMT_RETURN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.ret.value);
                break;
            case VEX_STMT_IF:
                VexEmit_hoistExprLambdas(ctx, (*s).as.ifStmt.cond);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexEmit_hoistExprLambdas(ctx, (*s).as.whileStmt.cond);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexEmit_hoistExprLambdas(ctx, (*s).as.forC.inits[k].init);
                }
                VexEmit_hoistExprLambdas(ctx, (*s).as.forC.cond);
                VexEmit_hoistExprLambdas(ctx, (*s).as.forC.step);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexEmit_hoistExprLambdas(ctx, (*s).as.forIn.iterable);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            case VEX_STMT_SWITCH:
                VexEmit_hoistExprLambdas(ctx, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    VexEmit_hoistStmtLambdas(ctx, (*s).as.switchStmt.cases[c].body,
                                             (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_EXPR:
                VexEmit_hoistExprLambdas(ctx, (*s).as.exprStmt.expr);
                break;
            case VEX_STMT_BLOCK:
                VexEmit_hoistStmtLambdas(ctx, (*s).as.block.stmts, (*s).as.block.count);
                break;
            default:
                break;
        }
    }
}

static fn VexEmit_methodSigCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr clsName, readonly VexMethod *m)
{
    if ((*m).isPrivate) {
        fputs("static ", out);
    }

    if ((*m).isConstruct) {
        bool isPrimCtor = (*ctx).cur && (*(*ctx).cur).isPrimitive;
        if (isPrimCtor) {
            fprintf(out, "%.*s %.*s_%zu(",
                    (i32) clsName.len, clsName.data,
                    (i32) clsName.len, clsName.data,
                    (*m).paramCount);
            if ((*m).paramCount == 0u) {
                fputs("void", out);
            }
        } else {
            fprintf(out, "%.*s %.*s_%zu(VexArena *vex_arena",
                    (i32) clsName.len, clsName.data,
                    (i32) clsName.len, clsName.data,
                    (*m).paramCount);
        }
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            if (!isPrimCtor || i > 0u) {
                fputs(", ", out);
            }
            fputs("[[maybe_unused]] ", out);
            if ((*m).params[i].isFnParam) {
                VexEmit_fnParamDecl(ctx, out, &(*m).params[i]);
            } else {
                if ((*m).params[i].isFinal) {
                    fputs("const ", out);
                }
                if ((*m).params[i].genericArgCount > 0u) {
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, (*m).params[i].typeName,
                                                        (*m).params[i].genericArgs,
                                                        (*m).params[i].genericArgCount);
                    VexEmit_typeSpec(ctx, out, mang, (*m).params[i].isSlice);
                } else {
                    VexEmit_typeSpec(ctx, out, (*m).params[i].typeName, (*m).params[i].isSlice);
                }
                fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
            }
        }
        fputc(')', out);
        return;
    }

    if ((*m).returnGenericArgCount > 0u) {
        VexStr rmang = VexEmit_mangleGeneric((*ctx).arena, (*m).returnType,
                                             (*m).returnGenericArgs, (*m).returnGenericArgCount);
        VexEmit_typeSpec(ctx, out, rmang, (*m).returnIsSlice);
    } else {
        VexEmit_typeSpec(ctx, out, (*m).returnType, (*m).returnIsSlice);
    }
    fputc(' ', out);
    VexEmit_emitMethodCName(ctx, out, clsName, (*ctx).cur, m);
    fputc('(', out);
    if ((*m).paramCount == 0u) {
        fputs("void", out);
    } else {
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            fputs("[[maybe_unused]] ", out);
            if ((*m).params[i].isSelf) {
                if ((*ctx).cur && (*(*ctx).cur).isPrimitive) {
                    fprintf(out, "%.*s *self", (i32) clsName.len, clsName.data);
                } else {
                    fprintf(out, "%.*s self", (i32) clsName.len, clsName.data);
                }
            } else if ((*m).params[i].isFnParam) {
                VexEmit_fnParamDecl(ctx, out, &(*m).params[i]);
            } else if ((*m).params[i].isVariadic) {
                bytes packIdx = 0u;
                if (VexEmit_isVariadicPackType(ctx, (*m).params[i].typeName, &packIdx)) {
                    for (bytes k = packIdx; k < (*ctx).substArgCount; k++) {
                        if (k > packIdx) {
                            fputs(", [[maybe_unused]] ", out);
                        }
                        VexEmit_typeSpec(ctx, out, (*ctx).substArgs[k], false);
                        fprintf(out, " _vex_pack_%zu", k - packIdx);
                    }
                } else {
                    VexStr vty = (*m).params[i].typeName.len > 0u
                                 ? (*m).params[i].typeName
                                 : VexStr_fromC("string");
                    VexEmit_typeSpec(ctx, out, vty, true);
                    if ((*m).params[i].name.len > 0u) {
                        fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
                    } else {
                        fputs(" args", out);
                    }
                }
            } else {
                if ((*m).params[i].isFinal) {
                    fputs("const ", out);
                }
                if ((*m).params[i].genericArgCount > 0u) {
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, (*m).params[i].typeName,
                                                        (*m).params[i].genericArgs,
                                                        (*m).params[i].genericArgCount);
                    VexEmit_typeSpec(ctx, out, mang, (*m).params[i].isSlice);
                } else {
                    VexEmit_typeSpec(ctx, out, (*m).params[i].typeName, (*m).params[i].isSlice);
                }
                fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
            }
        }
    }
    fputc(')', out);
}

static bool VexEmit_collectInst(VexCompilerArena *arena, VexGenericInst **insts,
                                bytes *instCount, VexStr clsName,
                                const VexStr *args, bytes argCount)
{
    if (argCount == 0u) {
        return false;
    }
    VexStr mangled = VexEmit_mangleGeneric(arena, clsName, args, argCount);
    for (bytes i = 0u; i < *instCount; i++) {
        if (VexStr_equals((*insts)[i].mangledName, mangled)) {
            return false;
        }
    }
    VexGenericInst entry;
    entry.className = clsName;
    entry.typeArgs = (VexStr*) args;
    entry.typeArgCount = argCount;
    entry.mangledName = mangled;
    *insts = (VexGenericInst*) VexCompilerArena_grow(
        arena, *insts,
        (*instCount) * sizeof(VexGenericInst),
        ((*instCount) + 1u) * sizeof(VexGenericInst));
    (*insts)[*instCount] = entry;
    *instCount = (*instCount) + 1u;
    return true;
}

static bool VexEmit_scanExprForGenerics(VexCompilerArena *arena, readonly VexEmitCtx *subCtx,
                                        readonly VexExpr *e, VexGenericInst **insts, bytes *instCount)
{
    if (!e) {
        return false;
    }
    bool added = false;
    switch ((*e).kind) {
        case VEX_EXPR_CALL:
            if ((*e).as.call.genericArgCount > 0u && (*e).as.call.callee) {
                VexStr clsName;
                clsName.data = nullptr;
                clsName.len = 0u;
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    clsName = (*(*e).as.call.callee).as.lit;
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    clsName = (*(*(*e).as.call.callee).as.member.object).as.lit;
                }
                if (clsName.len > 0u) {
                    readonly VexFile *cCls = VexEmit_findClass(subCtx, clsName);
                    if (cCls) {
                        clsName = (*cCls).className;
                    }
                    VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                        arena, (*e).as.call.genericArgCount * sizeof(VexStr));
                    for (bytes g = 0u; g < (*e).as.call.genericArgCount; g++) {
                        subArgs[g] = VexEmit_substType(subCtx, (*e).as.call.genericArgs[g]);
                    }
                    if (VexEmit_collectInst(arena, insts, instCount, clsName,
                                            subArgs, (*e).as.call.genericArgCount)) {
                        added = true;
                    }
                }
            }
            if (VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.call.callee, insts, instCount)) {
                added = true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.call.args[i], insts, instCount)) {
                    added = true;
                }
            }
            break;
        case VEX_EXPR_MEMBER:
            return VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.member.object, insts, instCount);
        case VEX_EXPR_INDEX:
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.index.object, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.index.index, insts, instCount);
            break;
        case VEX_EXPR_SLICE:
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.slice.object, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.slice.start, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.slice.end, insts, instCount);
            break;
        case VEX_EXPR_CAST:
            return VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.cast.operand, insts, instCount);
        case VEX_EXPR_UNARY:
            return VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.unary.operand, insts, instCount);
        case VEX_EXPR_POSTFIX:
            return VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.postfix.operand, insts, instCount);
        case VEX_EXPR_BINARY:
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.binary.left, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.binary.right, insts, instCount);
            break;
        case VEX_EXPR_TERNARY:
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.ternary.cond, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.ternary.thenExpr, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.ternary.elseExpr, insts, instCount);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                added |= VexEmit_scanExprForGenerics(arena, subCtx, (*e).as.viewLit.items[i], insts, instCount);
            }
            break;
        default:
            break;
    }
    return added;
}

static bool VexEmit_scanStmtsForGenerics(VexCompilerArena *arena, readonly VexEmitCtx *subCtx,
                                         VexStmt *readonly *stmts, bytes count,
                                         VexGenericInst **insts, bytes *instCount)
{
    bool added = false;
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if ((*s).kind == VEX_STMT_VAR_DECL) {
            if ((*s).as.varDecl.genericArgCount > 0u) {
                VexStr vClsName = (*s).as.varDecl.typeName;
                readonly VexFile *vCls = VexEmit_findClass(subCtx, vClsName);
                if (vCls) {
                    vClsName = (*vCls).className;
                }
                VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                    arena, (*s).as.varDecl.genericArgCount * sizeof(VexStr));
                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                    subArgs[g] = VexEmit_substType(subCtx, (*s).as.varDecl.genericArgs[g]);
                }
                if (VexEmit_collectInst(arena, insts, instCount,
                                        vClsName,
                                        subArgs, (*s).as.varDecl.genericArgCount)) {
                    added = true;
                }
                readonly VexExpr *initE = (*s).as.varDecl.init;
                if (initE && (*initE).kind == VEX_EXPR_CALL &&
                    (*initE).as.call.genericArgCount == 0u &&
                    (*initE).as.call.callee &&
                    (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr subName = (*(*initE).as.call.callee).as.lit;
                    readonly VexFile *subCls = VexEmit_findClass(subCtx, subName);
                    if (subCls && (*subCls).genericParamCount > 0u &&
                        VexEmit_isSubclassOf(subCtx, subName, (*s).as.varDecl.typeName)) {
                        if (VexEmit_collectInst(arena, insts, instCount,
                                                subName, subArgs, (*s).as.varDecl.genericArgCount)) {
                            added = true;
                        }
                    }
                }
            }
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*s).as.varDecl.init, insts, instCount);
        } else if ((*s).kind == VEX_STMT_ASSIGN) {
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*s).as.assign.target, insts, instCount);
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*s).as.assign.value, insts, instCount);
        } else if ((*s).kind == VEX_STMT_RETURN) {
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*s).as.ret.value, insts, instCount);
        } else if ((*s).kind == VEX_STMT_EXPR) {
            added |= VexEmit_scanExprForGenerics(arena, subCtx, (*s).as.exprStmt.expr, insts, instCount);
        } else if ((*s).kind == VEX_STMT_IF) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, insts, instCount);
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, insts, instCount);
        } else if ((*s).kind == VEX_STMT_WHILE) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, insts, instCount);
        } else if ((*s).kind == VEX_STMT_FOR_C) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.forC.body, (*s).as.forC.bodyCount, insts, instCount);
        } else if ((*s).kind == VEX_STMT_FOR_IN) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.forIn.body, (*s).as.forIn.bodyCount, insts, instCount);
        } else if ((*s).kind == VEX_STMT_SWITCH) {
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.switchStmt.cases[c].body,
                                                      (*s).as.switchStmt.cases[c].bodyCount, insts, instCount);
            }
        } else if ((*s).kind == VEX_STMT_BLOCK) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.block.stmts, (*s).as.block.count, insts, instCount);
        }
    }
    return added;
}

static fn VexEmit_emitStructAndAccessors(readonly VexEmitCtx *ctx, FILE *hf,
                                         readonly VexFile *f, VexStr clsName)
{
    if ((*f).isPrimitive) {
        fprintf(hf, "typedef struct %.*s {\n", (i32) clsName.len, clsName.data);
        if ((*f).fieldCount == 0u) {
            fputs("    u8 _vex_empty;\n", hf);
        }
        for (bytes i = 0u; i < (*f).fieldCount; i++) {
            fputs("    ", hf);
            if ((*f).fields[i].isFnField) {
                VexEmit_fnFieldDecl(ctx, hf, &(*f).fields[i]);
                fputs(";\n", hf);
            } else {
                if ((*f).fields[i].isAtomic ||
                    (i == 0u && !(*f).fields[i].isSlice && !(*f).fields[i].isFnField &&
                     (VexStr_equalsC((*f).className, "Atomic") ||
                      VexStr_equalsC((*f).className, "Reactive")))) {
                    fputs("_Atomic ", hf);
                }
                if ((*f).fields[i].genericArgCount > 0u) {
                    VexStr subArgs[8];
                    bytes n = (*f).fields[i].genericArgCount < 8u ? (*f).fields[i].genericArgCount : 8u;
                    for (bytes g = 0u; g < n; g++) {
                        subArgs[g] = VexEmit_substType(ctx, (*f).fields[i].genericArgs[g]);
                    }
                    VexStr fldBase = (*f).fields[i].typeName;
                    readonly VexFile *fCls = VexEmit_findClass(ctx, fldBase);
                    if (fCls) {
                        fldBase = (*fCls).className;
                    }
                    VexStr mang = VexEmit_mangleGeneric((*ctx).arena, fldBase, subArgs, n);
                    VexEmit_typeSpec(ctx, hf, mang, (*f).fields[i].isSlice);
                } else {
                    VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
                }
                fprintf(hf, " %.*s", (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
                if ((*f).fields[i].arrayLen.len > 0u) {
                    fprintf(hf, "[%.*s]", (i32) (*f).fields[i].arrayLen.len, (*f).fields[i].arrayLen.data);
                }
                fputs(";\n", hf);
            }
        }
        fprintf(hf, "} %.*s;\n", (i32) clsName.len, clsName.data);
        fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        fprintf(hf, "[[maybe_unused]] static const VexClass %.*s_CLASS = { \"%.*s\", sizeof(%.*s) };\n\n",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data);
        return;
    }
    fprintf(hf, "typedef struct %.*sData %.*sData;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    %.*sData *ptr;\n} %.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "_Static_assert(sizeof(%.*s) == 16u, \"16-byte handle required\");\n",
            (i32) clsName.len, clsName.data);
    fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    readonly VexFile *parentCls = ((*f).inheritsStruct && (*f).parentName.len > 0u)
                                  ? VexEmit_findClass(ctx, (*f).parentName) : nullptr;
    bool embedBase = parentCls && (*parentCls).hasStruct;
    fprintf(hf, "struct %.*sData {\n", (i32) clsName.len, clsName.data);
    if (embedBase) {
        fprintf(hf, "    %.*sData base;\n", (i32) (*f).parentName.len, (*f).parentName.data);
    }

    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        fputs("    ", hf);
        if ((*f).fields[i].isFnField) {
            VexEmit_fnFieldDecl(ctx, hf, &(*f).fields[i]);
            fputs(";\n", hf);
        } else {
            if ((*f).fields[i].isAtomic) {
                fputs("_Atomic ", hf);
            }
            if ((*f).fields[i].genericArgCount > 0u) {
                VexStr subArgs[8];
                bytes n = (*f).fields[i].genericArgCount < 8u ? (*f).fields[i].genericArgCount : 8u;
                for (bytes g = 0u; g < n; g++) {
                    subArgs[g] = VexEmit_substType(ctx, (*f).fields[i].genericArgs[g]);
                }
                VexStr fldBase = (*f).fields[i].typeName;
                readonly VexFile *fCls = VexEmit_findClass(ctx, fldBase);
                if (fCls) {
                    fldBase = (*fCls).className;
                }
                VexStr mang = VexEmit_mangleGeneric((*ctx).arena, fldBase, subArgs, n);
                VexEmit_typeSpec(ctx, hf, mang, (*f).fields[i].isSlice);
            } else {
                VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
            }
            fprintf(hf, " %.*s", (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
            if ((*f).fields[i].arrayLen.len > 0u) {
                fprintf(hf, "[%.*s]", (i32) (*f).fields[i].arrayLen.len, (*f).fields[i].arrayLen.data);
            }
            fputs(";\n", hf);
        }
    }
    fputs("};\n\n", hf);

    if (embedBase) {
        fprintf(hf, "_Static_assert(offsetof(%.*sData, base) == 0, \"inherited struct must be at offset 0\");\n\n",
                (i32) clsName.len, clsName.data);
    }

    fprintf(hf, "static const VexClass %.*s_CLASS = { \"%.*s\", sizeof(%.*sData) };\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
}

static fn VexEmit_emitAbstractVTableAndHandle(readonly VexEmitCtx *ctx, FILE *hf,
                                              readonly VexFile *f, VexStr clsName)
{
    fprintf(hf, "typedef struct %.*sVTable {\n", (i32) clsName.len, clsName.data);
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
            continue;
        }
        fputs("    ", hf);
        VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
        fprintf(hf, " (*%.*s)(u64 id, void *ptr", (i32) (*m).name.len, (*m).name.data);
        for (bytes p = 0u; p < (*m).paramCount; p++) {
            if ((*m).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
        }
        fputs(");\n", hf);
    }
    fprintf(hf, "} %.*sVTable;\n\n", (i32) clsName.len, clsName.data);

    fprintf(hf, "typedef struct %.*s {\n    u64 id;\n    void *ptr;\n    const %.*sVTable *vt;\n} %.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "typedef struct VexSlice_%.*s {\n    %.*s *ptr;\n    bytes len;\n} VexSlice_%.*s;\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "VEX_SLICE_COPY_HELPER(%.*s, VexSlice_%.*s)\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "[[maybe_unused]] static const VexClass %.*s_CLASS = { \"%.*s\", sizeof(%.*s) };\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (!(*m).isAbstract || (*m).isPrivate || !(*m).hasSelf) {
            continue;
        }
        fputs("static inline ", hf);
        VexEmit_typeSpec(ctx, hf, (*m).returnType, (*m).returnIsSlice);
        fprintf(hf, " %.*s_%.*s(%.*s self",
                (i32) clsName.len, clsName.data,
                (i32) (*m).name.len, (*m).name.data,
                (i32) clsName.len, clsName.data);
        for (bytes p = 0u; p < (*m).paramCount; p++) {
            if ((*m).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(ctx, hf, (*m).params[p].typeName, (*m).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
        }
        fputs(")\n{\n", hf);
        if (VexStr_equalsC((*m).name, "close") && (*m).returnType.len == 0u) {
            fputs("    if (self.vt && (*self.vt).close) { (*self.vt).close(self.id, self.ptr); }\n}\n\n", hf);
        } else {
            fputs("    ", hf);
            if ((*m).returnType.len > 0u && !VexStr_equalsC((*m).returnType, "fn")) {
                fputs("return ", hf);
            }
            fprintf(hf, "(*self.vt).%.*s(self.id, self.ptr", (i32) (*m).name.len, (*m).name.data);
            for (bytes p = 0u; p < (*m).paramCount; p++) {
                if ((*m).params[p].isSelf) {
                    continue;
                }
                fprintf(hf, ", %.*s", (i32) (*m).params[p].name.len, (*m).params[p].name.data);
            }
            fputs(");\n}\n\n", hf);
        }
    }
}

static fn VexEmit_emitOneAbstractBridge(readonly VexEmitCtx *subCtx, FILE *hf,
                                        readonly VexFile *subCls, VexStr subMangled,
                                        readonly VexFile *baseCls, VexStr baseMangled,
                                        readonly VexEmitCtx *baseCtx)
{
    for (bytes i = 0u; i < (*baseCls).methodCount; i++) {
        readonly VexMethod *bm = &(*baseCls).methods[i];
        if (!(*bm).isAbstract || (*bm).isPrivate || !(*bm).hasSelf) {
            continue;
        }
        VexStr baseRet = VexEmit_substType(baseCtx, (*bm).returnType);
        VexStr subRet = VexEmit_substType(subCtx, (*bm).returnType);
        bool boxRet = VexStr_equalsC(baseRet, "any") && subRet.len > 0u && !VexStr_equalsC(subRet, "any");

        fputs("[[maybe_unused]] static ", hf);
        VexEmit_typeSpec(baseCtx, hf, (*bm).returnType, (*bm).returnIsSlice);
        fprintf(hf, " _vex_vt_%.*s_as_%.*s_%.*s(u64 id, void *ptr",
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data,
                (i32) (*bm).name.len, (*bm).name.data);
        for (bytes p = 0u; p < (*bm).paramCount; p++) {
            if ((*bm).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexEmit_typeSpec(baseCtx, hf, (*bm).params[p].typeName, (*bm).params[p].isSlice);
            fprintf(hf, " %.*s", (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
        }
        fputs(")\n{\n", hf);
        fprintf(hf, "    %.*s h = { id, (%.*sData*) ptr };\n",
                (i32) subMangled.len, subMangled.data,
                (i32) subMangled.len, subMangled.data);
        if (boxRet) {
            fputs("    ", hf);
            VexEmit_typeSpec(subCtx, hf, (*bm).returnType, (*bm).returnIsSlice);
            fprintf(hf, " _vex_r = %.*s_%.*s(h",
                    (i32) subMangled.len, subMangled.data,
                    (i32) (*bm).name.len, (*bm).name.data);
        } else {
            fputs("    ", hf);
            if ((*bm).returnType.len > 0u && !VexStr_equalsC((*bm).returnType, "fn")) {
                fputs("return ", hf);
            }
            fprintf(hf, "%.*s_%.*s(h",
                    (i32) subMangled.len, subMangled.data,
                    (i32) (*bm).name.len, (*bm).name.data);
        }
        for (bytes p = 0u; p < (*bm).paramCount; p++) {
            if ((*bm).params[p].isSelf) {
                continue;
            }
            fputs(", ", hf);
            VexStr basePT = VexEmit_substType(baseCtx, (*bm).params[p].typeName);
            VexStr subPT = VexEmit_substType(subCtx, (*bm).params[p].typeName);
            bool unboxArg = VexStr_equalsC(basePT, "any") && subPT.len > 0u && !VexStr_equalsC(subPT, "any");
            if (unboxArg) {
                if (VexEmit_isClassHandleType(subCtx, subPT, (*bm).params[p].isSlice)) {
                    fprintf(hf, "((%.*s){ vex_unbox_handle(%.*s, &%.*s_CLASS, __FILE__, __LINE__), (%.*sData*) %.*s.ptr })",
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data,
                            (i32) subPT.len, subPT.data,
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                } else if (VexStr_equalsC(subPT, "f32") || VexStr_equalsC(subPT, "f64")) {
                    fprintf(hf, "({ union { uintptr_t u; %.*s f; } _u = { (uintptr_t) %.*s.ptr }; _u.f; })",
                            (i32) subPT.len, subPT.data,
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                } else {
                    fputs("((", hf);
                    VexEmit_typeSpec(subCtx, hf, (*bm).params[p].typeName, (*bm).params[p].isSlice);
                    fprintf(hf, ")(uintptr_t) %.*s.ptr)",
                            (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
                }
            } else {
                fprintf(hf, "%.*s", (i32) (*bm).params[p].name.len, (*bm).params[p].name.data);
            }
        }
        fputs(");\n", hf);
        if (boxRet) {
            if (VexEmit_isClassHandleType(subCtx, subRet, (*bm).returnIsSlice)) {
                fprintf(hf, "    return vex_any_box(&%.*s_CLASS, _vex_r.id, _vex_r.ptr);\n", (i32) subRet.len, subRet.data);
            } else if (VexStr_equalsC(subRet, "f32") || VexStr_equalsC(subRet, "f64")) {
                fprintf(hf, "    union { %.*s f; uintptr_t u; } _u = { 0 }; _u.f = _vex_r; return vex_any_naked((void*) _u.u);\n",
                        (i32) subRet.len, subRet.data);
            } else {
                fputs("    return vex_any_naked((void*)(uintptr_t) _vex_r);\n", hf);
            }
        }
        fputs("}\n", hf);
    }
    fprintf(hf, "[[maybe_unused]] static const %.*sVTable %.*s_as_%.*s_VT = {\n",
            (i32) baseMangled.len, baseMangled.data,
            (i32) subMangled.len, subMangled.data,
            (i32) baseMangled.len, baseMangled.data);
    for (bytes i = 0u; i < (*baseCls).methodCount; i++) {
        readonly VexMethod *bm = &(*baseCls).methods[i];
        if (!(*bm).isAbstract || (*bm).isPrivate || !(*bm).hasSelf) {
            continue;
        }
        fprintf(hf, "    .%.*s = _vex_vt_%.*s_as_%.*s_%.*s,\n",
                (i32) (*bm).name.len, (*bm).name.data,
                (i32) subMangled.len, subMangled.data,
                (i32) baseMangled.len, baseMangled.data,
                (i32) (*bm).name.len, (*bm).name.data);
    }
    fputs("};\n", hf);
    fprintf(hf, "[[maybe_unused]] static inline %.*s %.*s_to_%.*s(%.*s h)\n{\n",
            (i32) baseMangled.len, baseMangled.data,
            (i32) subMangled.len, subMangled.data,
            (i32) baseMangled.len, baseMangled.data,
            (i32) subMangled.len, subMangled.data);
    fprintf(hf, "    return (%.*s){ h.id, h.ptr, &%.*s_as_%.*s_VT };\n}\n\n",
            (i32) baseMangled.len, baseMangled.data,
            (i32) subMangled.len, subMangled.data,
            (i32) baseMangled.len, baseMangled.data);
    (void) subCls;
}

static fn VexEmit_emitAbstractBridges(readonly VexEmitCtx *subCtx, FILE *hf,
                                      readonly VexFile *subCls, VexStr subMangled)
{
    if ((*subCls).parentName.len == 0u) {
        return;
    }
    readonly VexFile *baseCls = VexEmit_findClass(subCtx, (*subCls).parentName);
    if (!VexEmit_isStatelessAbstract(baseCls)) {
        return;
    }
    if ((*baseCls).genericParamCount == 0u) {
        VexEmitCtx baseCtx = *subCtx;
        baseCtx.cur = baseCls;
        baseCtx.substParams = nullptr;
        baseCtx.substArgs = nullptr;
        baseCtx.substCount = 0u;
        VexEmit_emitOneAbstractBridge(subCtx, hf, subCls, subMangled, baseCls, (*baseCls).className, &baseCtx);
        return;
    }
    for (bytes bi = 0u; bi < (*subCtx).instCount; bi++) {
        if (!VexStr_equals((*subCtx).insts[bi].className, (*baseCls).className)) {
            continue;
        }
        bool compat = ((*subCtx).insts[bi].typeArgCount == (*subCtx).substCount);
        for (bytes g = 0u; compat && g < (*subCtx).substCount; g++) {
            if (!VexStr_equals((*subCtx).insts[bi].typeArgs[g], (*subCtx).substArgs[g]) &&
                !VexStr_equalsC((*subCtx).insts[bi].typeArgs[g], "any")) {
                compat = false;
            }
        }
        if (!compat) {
            continue;
        }
        VexEmitCtx baseCtx = *subCtx;
        baseCtx.cur = baseCls;
        baseCtx.substParams = (*baseCls).genericParams;
        baseCtx.substArgs = (*subCtx).insts[bi].typeArgs;
        baseCtx.substCount = (*baseCls).genericParamCount < (*subCtx).insts[bi].typeArgCount
                             ? (*baseCls).genericParamCount : (*subCtx).insts[bi].typeArgCount;
        baseCtx.substArgCount = (*subCtx).insts[bi].typeArgCount;
        VexEmit_emitOneAbstractBridge(subCtx, hf, subCls, subMangled, baseCls, (*subCtx).insts[bi].mangledName, &baseCtx);
    }
}

static fn VexEmit_writeEscapedCString(FILE *out, string s)
{
    if (!s) {
        return;
    }
    for (bytes i = 0u; s[i] != '\0'; i++) {
        unsigned char c = (unsigned char) s[i];
        if (c == '\\') {
            fputs("\\\\", out);
        } else if (c == '"') {
            fputs("\\\"", out);
        } else if (c < 0x20u || c == 0x7Fu) {
            fputc(' ', out);
        } else {
            fputc((int) c, out);
        }
    }
}

static bool VexEmit_isSafeExternHeader(VexStr h)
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

static fn VexEmit_emitMethodBody(VexEmitCtx *ctx, FILE *cf, readonly VexFile *f,
                                 VexStr clsName, readonly VexMethod *m, bool isStaticInline)
{
    if ((*m).isIntrinsic || (*m).isAbstract) {
        return;
    }
    fprintf(cf, "#line %u \"", (*m).line);
    VexEmit_writeEscapedCString(cf, (*f).filename);
    fputs("\"\n", cf);
    if (isStaticInline) {
        fputs("static inline ", cf);
    }
    VexEmit_methodSigCtx(ctx, cf, clsName, m);
    fputs("\n{\n", cf);

    (*ctx).localCount = 0u;
    (*ctx).inConstruct = (*m).isConstruct;
    (*ctx).ctxDepth = 0u;
    (*ctx).loopDepth = 0u;
    (*ctx).activeReturnType = VexEmit_substType(ctx, (*m).returnType);
    (*ctx).activeReturnIsSlice = (*m).returnIsSlice;
    (*ctx).activePackParamName.data = nullptr;
    (*ctx).activePackParamName.len = 0u;
    (*ctx).activePackStartIdx = 0u;

    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    for (bytes p = 0u; p < (*m).paramCount; p++) {
        if ((*m).params[p].isSelf) {
            VexEmit_pushLocal(ctx, (*m).params[p].name, (*f).className, clsName, empty, false, false);
        } else if ((*m).params[p].isVariadic) {
            VexStr vname = (*m).params[p].name.len > 0u ? (*m).params[p].name : VexStr_fromC("args");
            VexStr vty = (*m).params[p].typeName.len > 0u ? (*m).params[p].typeName : VexStr_fromC("string");
            bytes packIdx = 0u;
            if (VexEmit_isVariadicPackType(ctx, vty, &packIdx)) {
                (*ctx).activePackParamName = vname;
                (*ctx).activePackStartIdx = packIdx;
            }
            VexEmit_pushLocal(ctx, vname, vty, vty, empty, true, false);
        } else {
            VexStr pt = VexEmit_substType(ctx, (*m).params[p].typeName);
            VexStr mang = pt;
            if ((*m).params[p].genericArgCount > 0u) {
                mang = VexEmit_mangleGeneric((*ctx).arena, pt,
                                             (*m).params[p].genericArgs,
                                             (*m).params[p].genericArgCount);
            }
            VexEmit_pushLocal(ctx, (*m).params[p].name, pt, mang,
                              (*m).params[p].arrayLen, (*m).params[p].isSlice,
                              (*m).params[p].isAtomic);
        }
    }

    if ((*m).isConstruct) {
        if ((*f).isPrimitive) {
            fprintf(cf, "    %.*s self = {0};\n", (i32) clsName.len, clsName.data);
            VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
            fputs("    return self;\n", cf);
        } else {
            u64 tag = VexEmit_classTag(clsName);
            fprintf(cf, "    %.*s self;\n", (i32) clsName.len, clsName.data);
            fprintf(cf, "    self.ptr = (%.*sData*) vex_arena_alloc(vex_arena, 0x%04llXULL, sizeof(%.*sData), &self.id);\n",
                    (i32) clsName.len, clsName.data,
                    (unsigned long long) tag,
                    (i32) clsName.len, clsName.data);
            VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
            fputs("    return self;\n", cf);
        }
    } else {
        VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
    }
    fputs("}\n\n", cf);
}

static bool VexEmit_oneFile(readonly VexOverseer *ov, VexCompilerArena *arena, readonly VexFile *files,
                            bytes fileCount, bytes fileIdx, string outDir,
                            const VexGenericInst *insts, bytes instCount, bool isDebug)
{
    readonly VexFile *f = &files[fileIdx];
    char hPath[512];
    char cPath[512];
    int hLen = snprintf(hPath, sizeof(hPath), "%s/vex_gen_%.*s.h",
                        outDir, (i32) (*f).className.len, (*f).className.data);
    int cLen = snprintf(cPath, sizeof(cPath), "%s/vex_gen_%.*s.c",
                        outDir, (i32) (*f).className.len, (*f).className.data);
    if (hLen < 0 || (bytes) hLen >= sizeof(hPath) || cLen < 0 || (bytes) cLen >= sizeof(cPath)) {
        vex_err_emit_output_path_exceeds_buffer_limit(VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
        return false;
    }

    FILE *hf = fopen(hPath, "w");
    if (!hf) {
        vex_err_emit_cannot_open_writing(hPath);
        return false;
    }

    fprintf(hf, "#ifndef VEX_GEN_%.*s_H\n#define VEX_GEN_%.*s_H\n\n",
            (i32) (*f).className.len, (*f).className.data,
            (i32) (*f).className.len, (*f).className.data);
    fputs("#include \"vex_runtime.h\"\n", hf);
    for (bytes i = 0u; i < (*f).importCount; i++) {
        if (VexStr_equalsC((*f).imports[i].className, "ObjC")) {
            fputs("#include \"vex_objc.h\"\n", hf);
            break;
        }
    }
    fputs("_Static_assert(VEX_RUNTIME_ABI == 2, \"vex runtime ABI mismatch\");\n", hf);

    for (bytes i = 0u; i < (*f).externCount; i++) {
        if ((*f).externs[i].header.len > 0u) {
            if (!VexEmit_isSafeExternHeader((*f).externs[i].header)) {
                vex_err_ffi_001_unsafe_extern_header(VexStr_fromParts((*f).externs[i].header.data, (bytes)((i32) (*f).externs[i].header.len)));
                fclose(hf);
                return false;
            }
            fprintf(hf, "#include \"%.*s\"\n",
                    (i32) (*f).externs[i].header.len, (*f).externs[i].header.data);
        }
    }

    for (bytes i = 0u; i < (*f).importCount; i++) {
        if (VexEmit_isBuiltinIntrinsicClass((*f).imports[i].className)) {
            continue;
        }
        VexStr incName = (*f).imports[i].className;
        readonly VexFile *ic = vex_overseer_find_class(ov, incName);
        if (ic) {
            incName = (*ic).className;
        }
        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                (i32) incName.len, incName.data);
    }
    if (!(*f).isPrimitive) {
        for (bytes k = 0u; k < fileCount; k++) {
            if (files[k].isPrimitive && files[k].primitiveFieldCount > 0u &&
                !VexStr_equals(files[k].className, (*f).className)) {
                fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                        (i32) files[k].className.len, files[k].className.data);
            }
        }
    }
    for (bytes i = 0u; i < (*f).nestedClassCount; i++) {
        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                (i32) (*f).nestedClasses[i].className.len, (*f).nestedClasses[i].className.data);
    }
    if ((*f).parentName.len > 0u) {
        bool already = false;
        for (bytes i = 0u; i < (*f).importCount; i++) {
            if (VexStr_equals((*f).imports[i].className, (*f).parentName)) {
                already = true;
            }
        }
        if (!already) {
            fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) (*f).parentName.len, (*f).parentName.data);
        }
    }
    if ((*f).genericParamCount > 0u) {
        for (bytes i = 0u; i < instCount; i++) {
            if (!VexStr_equals(insts[i].className, (*f).className)) {
                continue;
            }
            for (bytes a = 0u; a < insts[i].typeArgCount; a++) {
                VexStr targ = insts[i].typeArgs[a];
                VexStr baseTarg = targ;
                for (bytes ci = 0u; ci < targ.len; ci++) {
                    if (targ.data[ci] == '_') {
                        baseTarg.len = ci;
                        break;
                    }
                }
                if (VexStr_equals(baseTarg, (*f).className)) {
                    continue;
                }
                bool isCls = false;
                for (bytes fc = 0u; fc < fileCount; fc++) {
                    if (VexStr_equals(files[fc].className, baseTarg)) {
                        isCls = true;
                        break;
                    }
                }
                if (!isCls) {
                    continue;
                }
                bool already = false;
                for (bytes k = 0u; k < (*f).importCount; k++) {
                    if (VexStr_equals((*f).imports[k].className, baseTarg)) {
                        already = true;
                        break;
                    }
                }
                if (!already) {
                    fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) baseTarg.len, baseTarg.data);
                }
            }
        }
    }
    fputc('\n', hf);

    for (bytes i = 0u; i < (*f).enumCount; i++) {
        readonly VexEnumDecl *ed = &(*f).enums[i];
        bool collideWithStruct = (*f).hasStruct && VexStr_equals((*ed).name, (*f).className);
        if (collideWithStruct) {
            fputs("enum : u32 {\n", hf);
        } else {
            fprintf(hf, "typedef enum %.*s : u32 {\n", (i32) (*ed).name.len, (*ed).name.data);
        }
        for (bytes v = 0u; v < (*ed).variantCount; v++) {
            u32 eh = 2166136261u;
            for (bytes c = 0u; c < (*ed).name.len; c++) {
                eh = (eh ^ (u32) (u8) (*ed).name.data[c]) * 16777619u;
            }
            eh = (eh ^ (u32) '.') * 16777619u;
            for (bytes c = 0u; c < (*ed).variants[v].len; c++) {
                eh = (eh ^ (u32) (u8) (*ed).variants[v].data[c]) * 16777619u;
            }
            if (eh == 0u) {
                eh = 1u;
            }
            fprintf(hf, "    %.*s_%.*s = 0x%08Xu%s\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data,
                    eh,
                    (v + 1u < (*ed).variantCount) ? "," : "");
        }
        if (collideWithStruct) {
            fputs("};\n\n", hf);
            fprintf(hf, "static inline str %.*s_name(u32 v)\n{\n    switch (v) {\n",
                    (i32) (*ed).name.len, (*ed).name.data);
        } else {
            fprintf(hf, "} %.*s;\n\n", (i32) (*ed).name.len, (*ed).name.data);
            fprintf(hf, "static inline str %.*s_name(%.*s v)\n{\n    switch (v) {\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).name.len, (*ed).name.data);
        }
        for (bytes v = 0u; v < (*ed).variantCount; v++) {
            fprintf(hf, "        case %.*s_%.*s: return \"%.*s\";\n",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data);
        }
        fputs("        default: return \"?\";\n    }\n}\n\n", hf);
    }

    for (bytes i = 0u; i < (*f).annotationCount; i++) {
        readonly VexAnnotationItem *an = &(*f).annotations[i];
        fprintf(hf, "typedef struct %.*s_Annotation_%.*s {\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*an).name.len, (*an).name.data);
        if ((*an).paramCount == 0u) {
            fputs("    u8 present;\n", hf);
        } else {
            for (bytes p = 0u; p < (*an).paramCount; p++) {
                fputs("    ", hf);
                VexEmit_typeCtx(nullptr, hf, (*an).params[p].typeName);
                fprintf(hf, " %.*s;\n", (i32) (*an).params[p].name.len, (*an).params[p].name.data);
            }
        }
        fprintf(hf, "} %.*s_Annotation_%.*s;\n\n",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*an).name.len, (*an).name.data);
    }

    VexEmitCtx ctx;
    memset(&ctx, 0, sizeof(VexEmitCtx));
    ctx.overseer = ov;
    ctx.arena = arena;
    ctx.files = files;
    ctx.fileCount = fileCount;
    ctx.cur = f;
    ctx.insts = insts;
    ctx.instCount = instCount;
    ctx.isDebug = isDebug;

    if ((*f).genericParamCount > 0u) {
        for (bytes gi = 0u; gi < instCount; gi++) {
            if (!VexStr_equals(insts[gi].className, (*f).className)) {
                continue;
            }
            ctx.substParams = (*f).genericParams;
            ctx.substArgs = insts[gi].typeArgs;
            ctx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                 ? (*f).genericParamCount : insts[gi].typeArgCount;
            ctx.substArgCount = insts[gi].typeArgCount;
            ctx.activeMangledClass = insts[gi].mangledName;
            if ((*f).hasStruct) {
                VexEmit_emitStructAndAccessors(&ctx, hf, f, insts[gi].mangledName);
            } else if (VexEmit_isStatelessAbstract(f)) {
                VexEmit_emitAbstractVTableAndHandle(&ctx, hf, f, insts[gi].mangledName);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if ((*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic || (*f).methods[m].isAbstract) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, hf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", hf);
            }
            if ((*f).hasStruct) {
                VexEmit_emitAbstractBridges(&ctx, hf, f, insts[gi].mangledName);
            }
            fputc('\n', hf);
        }
        fputs("\n#endif\n", hf);
        fclose(hf);

        FILE *cf = fopen(cPath, "w");
        if (!cf) {
            vex_err_emit_cannot_open_writing(cPath);
            return false;
        }
        fprintf(cf, "#include \"vex_gen_%.*s.h\"\n\n", (i32) (*f).className.len, (*f).className.data);
        ctx.out = cf;
        for (bytes gi = 0u; gi < instCount; gi++) {
            if (!VexStr_equals(insts[gi].className, (*f).className)) {
                continue;
            }
            ctx.substParams = (*f).genericParams;
            ctx.substArgs = insts[gi].typeArgs;
            ctx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                 ? (*f).genericParamCount : insts[gi].typeArgCount;
            ctx.substArgCount = insts[gi].typeArgCount;
            ctx.activeMangledClass = insts[gi].mangledName;
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!(*f).methods[m].isIntrinsic &&
                    (!(*f).methods[m].isPrivate || vex_overseer_is_method_live(ov, fileIdx, m))) {
                    VexEmit_hoistStmtLambdas(&ctx, (*f).methods[m].body, (*f).methods[m].bodyCount);
                }
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!(*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic ||
                    !vex_overseer_is_method_live(ov, fileIdx, m)) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, cf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", cf);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if ((*f).methods[m].isPrivate && !vex_overseer_is_method_live(ov, fileIdx, m)) {
                    continue;
                }
                VexEmit_emitMethodBody(&ctx, cf, f, insts[gi].mangledName, &(*f).methods[m], false);
            }
        }
        fclose(cf);
        return !ctx.hadError;
    }

    if ((*f).hasStruct) {
        VexEmit_emitStructAndAccessors(&ctx, hf, f, (*f).className);
    } else if (VexEmit_isStatelessAbstract(f)) {
        VexEmit_emitAbstractVTableAndHandle(&ctx, hf, f, (*f).className);
    }

    FILE *prevOut = ctx.out;
    bool savedDebug = ctx.isDebug;
    ctx.out = hf;
    ctx.isDebug = false;
    ctx.inConstInit = true;
    bool emittedConst = false;
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        readonly VexModuleVar *mv = &(*f).modVars[i];
        if ((*mv).isIntrinsic || !(*mv).isFinal || (*mv).isAtomic || (*mv).isSlice ||
            (*mv).arrayLen.len > 0u || !VexEmit_isHeaderConstExpr((*mv).init)) {
            continue;
        }
        fputs("[[maybe_unused]] static const ", hf);
        VexEmit_typeSpec(&ctx, hf, (*mv).typeName, false);
        fprintf(hf, " %.*s_%.*s = ",
                (i32) (*f).className.len, (*f).className.data,
                (i32) (*mv).name.len, (*mv).name.data);
        VexEmit_expr(&ctx, (*mv).init);
        fputs(";\n", hf);
        emittedConst = true;
    }
    if (emittedConst) {
        fputc('\n', hf);
    }
    ctx.inConstInit = false;
    ctx.isDebug = savedDebug;
    ctx.out = prevOut;

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if ((*m).isPrivate || (*m).isIntrinsic || (*m).isAbstract || !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if (!(*m).isConstruct && ((*m).isGetter || (*m).isSetter || (*m).isInline)) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, hf, (*f).className, m);
        fputs(";\n", hf);
    }
    ctx.out = hf;
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if ((*m).isPrivate || (*m).isIntrinsic || (*m).isAbstract || (*m).isConstruct ||
            !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if ((*m).isGetter || (*m).isSetter || (*m).isInline) {
            VexEmit_emitMethodBody(&ctx, hf, f, (*f).className, m, true);
        }
    }
    ctx.out = prevOut;

    if ((*f).parentName.len > 0u) {
        readonly VexFile *parent = VexEmit_findClass(&ctx, (*f).parentName);
        if (parent) {
            bytes parentIdx = (bytes) (parent - files);
            fputc('\n', hf);
            for (bytes i = 0u; i < (*parent).methodCount; i++) {
                readonly VexMethod *pm = &(*parent).methods[i];
                if ((*pm).isPrivate || (*pm).isConstruct || (*pm).isDeconstruct || (*pm).isIntrinsic ||
                    (*pm).isAbstract || !vex_overseer_is_method_live(ov, parentIdx, i)) {
                    continue;
                }
                if (VexEmit_classHasMethod(f, (*pm).name)) {
                    continue;
                }

                fputs("static inline ", hf);
                VexEmit_typeSpec(&ctx, hf, (*pm).returnType, (*pm).returnIsSlice);
                fprintf(hf, " %.*s_%.*s(",
                        (i32) (*f).className.len, (*f).className.data,
                        (i32) (*pm).name.len, (*pm).name.data);
                if ((*pm).paramCount == 0u) {
                    fputs("void", hf);
                } else {
                    for (bytes p = 0u; p < (*pm).paramCount; p++) {
                        if (p > 0u) {
                            fputs(", ", hf);
                        }
                        if ((*pm).params[p].isSelf) {
                            fprintf(hf, "%.*s self", (i32) (*f).className.len, (*f).className.data);
                        } else {
                            VexEmit_typeSpec(&ctx, hf, (*pm).params[p].typeName, (*pm).params[p].isSlice);
                            fprintf(hf, " %.*s", (i32) (*pm).params[p].name.len, (*pm).params[p].name.data);
                        }
                    }
                }
                fputs(")\n{\n    ", hf);
                if ((*pm).returnType.len > 0u) {
                    fputs("return ", hf);
                }
                fprintf(hf, "%.*s_%.*s(",
                        (i32) (*parent).className.len, (*parent).className.data,
                        (i32) (*pm).name.len, (*pm).name.data);
                for (bytes p = 0u; p < (*pm).paramCount; p++) {
                    if (p > 0u) {
                        fputs(", ", hf);
                    }
                    if ((*pm).params[p].isSelf) {
                        fprintf(hf, "(%.*s){ self.id, &(*self.ptr).base }",
                                (i32) (*parent).className.len, (*parent).className.data);
                    } else {
                        fprintf(hf, "%.*s", (i32) (*pm).params[p].name.len, (*pm).params[p].name.data);
                    }
                }
                fputs(");\n}\n\n", hf);
            }
        }
    }

    fputs("\n#endif\n", hf);
    fclose(hf);

    FILE *cf = fopen(cPath, "w");
    if (!cf) {
        vex_err_emit_cannot_open_writing(cPath);
        return false;
    }

    fprintf(cf, "#include \"vex_gen_%.*s.h\"\n\n", (i32) (*f).className.len, (*f).className.data);
    ctx.out = cf;

    ctx.isDebug = false;
    ctx.inConstInit = true;
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        if ((*f).modVars[i].isIntrinsic) {
            continue;
        }
        fputs("[[maybe_unused]] static ", cf);
        if ((*f).modVars[i].isFinal) {
            fputs("const ", cf);
        }
        if ((*f).modVars[i].isAtomic) {
            fputs("_Atomic ", cf);
        }
        VexEmit_typeSpec(&ctx, cf, (*f).modVars[i].typeName, (*f).modVars[i].isSlice);
        fprintf(cf, " %.*s", (i32) (*f).modVars[i].name.len, (*f).modVars[i].name.data);
        if ((*f).modVars[i].arrayLen.len > 0u) {
            fprintf(cf, "[%.*s]", (i32) (*f).modVars[i].arrayLen.len, (*f).modVars[i].arrayLen.data);
        }
        if ((*f).modVars[i].init) {
            fputs(" = ", cf);
            VexEmit_expr(&ctx, (*f).modVars[i].init);
        }
        fputs(";\n", cf);
    }
    ctx.inConstInit = false;
    ctx.isDebug = savedDebug;
    if ((*f).modVarCount > 0u) {
        fputc('\n', cf);
    }

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isPrivate || (*f).methods[i].isIntrinsic || (*f).methods[i].isAbstract ||
            !vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, cf, (*f).className, &(*f).methods[i]);
        fputs(";\n", cf);
    }
    fputc('\n', cf);

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isIntrinsic && vex_overseer_is_method_live(ov, fileIdx, i)) {
            VexEmit_hoistStmtLambdas(&ctx, (*f).methods[i].body, (*f).methods[i].bodyCount);
        }
    }

    readonly VexMethod *mainMeth = nullptr;
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (f == &files[0] && !(*m).hasSelf && VexStr_equalsC((*m).name, "main")) {
            mainMeth = m;
        }
        if (!vex_overseer_is_method_live(ov, fileIdx, i)) {
            continue;
        }
        if (!(*m).isPrivate && !(*m).isConstruct && ((*m).isGetter || (*m).isSetter || (*m).isInline)) {
            continue;
        }
        VexEmit_emitMethodBody(&ctx, cf, f, (*f).className, m, false);
    }

    if (mainMeth) {
        bool hasArgs = (*mainMeth).paramCount > 0u;
        bool hasRet = (*mainMeth).returnType.len > 0u;
        if (hasArgs) {
            fputs("int main(int argc, char **argv)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            fputs("    VexSlice_string vex_args = vex_args_from_argv(vex_ctx_arena(), argc, argv);\n", cf);
            if (hasRet) {
                fprintf(cf, "    i32 vex_rc = %.*s_main(vex_args);\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fprintf(cf, "    %.*s_main(vex_args);\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        } else {
            fputs("int main(void)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            if (hasRet) {
                fprintf(cf, "    i32 vex_rc = %.*s_main();\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fprintf(cf, "    %.*s_main();\n",
                        (i32) (*f).className.len, (*f).className.data);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        }
    }

    fclose(cf);
    return !ctx.hadError;
}

/**
 * Emits clean C23 .h and .c pairs for every parsed VexFile into outDir,
 * including monomorphized generic classes and hoisted captureless lambdas.
 * @param arena     compiler arena
 * @param files     array of parsed VexFile units
 * @param fileCount number of files
 * @param outDir    destination directory for generated C23 files
 * @param isDebug   true when compiling with --debug runtime traps
 * @return true when all files were emitted successfully
 */
bool vex_emit_c_program(readonly VexOverseer *ov, VexCompilerArena *arena, readonly VexFile *files,
                        bytes fileCount, string outDir, bool isDebug, bool isLib)
{
    (discard) isLib;
    (discard) mkdir(outDir, 0755);

    VexGenericInst *insts = nullptr;
    bytes instCount = 0u;
    bool changed = true;
    while (changed) {
        changed = false;
        for (bytes i = 0u; i < fileCount; i++) {
            readonly VexFile *f = &files[i];
            if ((*f).genericParamCount == 0u) {
                VexEmitCtx scanCtx;
                memset(&scanCtx, 0, sizeof(VexEmitCtx));
                scanCtx.arena = arena;
                scanCtx.overseer = ov;
                scanCtx.files = files;
                scanCtx.fileCount = fileCount;
                for (bytes m = 0u; m < (*f).methodCount; m++) {
                    if (!(*f).methods[m].isIntrinsic) {
                        changed |= VexEmit_scanStmtsForGenerics(
                            arena, &scanCtx, (*f).methods[m].body,
                            (*f).methods[m].bodyCount, &insts, &instCount);
                    }
                }
                for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
                    if ((*f).fields[fi].genericArgCount > 0u) {
                        VexStr fClsName = (*f).fields[fi].typeName;
                        readonly VexFile *fCls = vex_overseer_find_class(ov, fClsName);
                        if (fCls) {
                            fClsName = (*fCls).className;
                        }
                        changed |= VexEmit_collectInst(
                            arena, &insts, &instCount, fClsName,
                            (*f).fields[fi].genericArgs, (*f).fields[fi].genericArgCount);
                    }
                }
            } else {
                for (bytes gi = 0u; gi < instCount; gi++) {
                    if (!VexStr_equals(insts[gi].className, (*f).className)) {
                        continue;
                    }
                    VexEmitCtx scanCtx;
                    memset(&scanCtx, 0, sizeof(VexEmitCtx));
                    scanCtx.arena = arena;
                    scanCtx.overseer = ov;
                    scanCtx.files = files;
                    scanCtx.fileCount = fileCount;
                    scanCtx.substParams = (*f).genericParams;
                    scanCtx.substArgs = insts[gi].typeArgs;
                    scanCtx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                             ? (*f).genericParamCount : insts[gi].typeArgCount;
                    scanCtx.substArgCount = insts[gi].typeArgCount;
                    for (bytes m = 0u; m < (*f).methodCount; m++) {
                        if (!(*f).methods[m].isIntrinsic) {
                            changed |= VexEmit_scanStmtsForGenerics(
                                arena, &scanCtx, (*f).methods[m].body,
                                (*f).methods[m].bodyCount, &insts, &instCount);
                        }
                    }
                    for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
                        if ((*f).fields[fi].genericArgCount > 0u) {
                            VexStr fClsName = (*f).fields[fi].typeName;
                            readonly VexFile *fCls = vex_overseer_find_class(ov, fClsName);
                            if (fCls) {
                                fClsName = (*fCls).className;
                            }
                            VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                                arena, (*f).fields[fi].genericArgCount * sizeof(VexStr));
                            for (bytes g = 0u; g < (*f).fields[fi].genericArgCount; g++) {
                                subArgs[g] = VexEmit_substType(&scanCtx, (*f).fields[fi].genericArgs[g]);
                            }
                            changed |= VexEmit_collectInst(
                                arena, &insts, &instCount, fClsName,
                                subArgs, (*f).fields[fi].genericArgCount);
                        }
                    }
                }
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        if (VexEmit_isBuiltinIntrinsicClass(files[i].className)) {
            continue;
        }
        if (!VexEmit_oneFile(ov, arena, files, fileCount, i, outDir, insts, instCount, isDebug)) {
            return false;
        }
    }
    return true;
}
