#include "vex_emit_c.h"

#include <ctype.h>
#include <sys/stat.h>

static readonly VexFile *VexEmit_findClass(readonly VexEmitCtx *ctx, VexStr name)
{
    for (bytes i = 0u; i < (*ctx).fileCount; i++) {
        if (VexStr_equals((*ctx).files[i].className, name)) {
            return &(*ctx).files[i];
        }
    }
    return nullptr;
}

static bool VexEmit_isBuiltinIntrinsicClass(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Chars");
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

static bool VexEmit_classHasSetter(readonly VexFile *cls, VexStr fieldName)
{
    if (fieldName.len == 0u) {
        return false;
    }
    char first = fieldName.data[0];
    if (first >= 'a' && first <= 'z') {
        first = (char) (first - 'a' + 'A');
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct || (*m).isDeconstruct || (*m).name.len != fieldName.len + 3u) {
            continue;
        }
        if ((*m).name.data[0] != 's' || (*m).name.data[1] != 'e' || (*m).name.data[2] != 't' ||
            (*m).name.data[3] != first) {
            continue;
        }
        if (fieldName.len == 1u ||
            memcmp((*m).name.data + 4, fieldName.data + 1, fieldName.len - 1u) == 0) {
            return true;
        }
    }
    return false;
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
    for (bytes i = 0u; i < (*ctx).substCount; i++) {
        if (VexStr_equals((*ctx).substParams[i], ty)) {
            return (*ctx).substArgs[i];
        }
    }
    return ty;
}

static VexStr VexEmit_mangleGeneric(VexCompilerArena *arena, VexStr cls,
                                    const VexStr *args, bytes argCount)
{
    bytes total = cls.len;
    for (bytes i = 0u; i < argCount; i++) {
        total = total + 1u + args[i].len;
    }
    char *buf = (char*) VexCompilerArena_alloc(arena, total + 1u);
    bytes pos = 0u;
    memcpy(buf + pos, cls.data, cls.len);
    pos = pos + cls.len;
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
    loc.name = name;
    loc.typeName = typeName;
    loc.mangledType = mangledType;
    loc.arrayLen = arrayLen;
    loc.isSlice = isSlice;
    loc.isAtomic = isAtomic;
    (*ctx).locals[(*ctx).localCount] = loc;
    (*ctx).localCount = (*ctx).localCount + 1u;
}

static bool VexEmit_isClassHandleType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "string") || VexStr_equalsC(ty, "chars") ||
        VexStr_equalsC(ty, "Class") || VexStr_equalsC(ty, "Range") ||
        VexStr_equalsC(ty, "any")) {
        return false;
    }
    readonly VexFile *cls = VexEmit_findClass(ctx, ty);
    return cls && (*cls).hasStruct;
}

static bool VexEmit_isAggregateZeroType(readonly VexEmitCtx *ctx, VexStr ty, bool isSlice)
{
    if (isSlice || VexStr_equalsC(ty, "chars") || VexStr_equalsC(ty, "any")) {
        return true;
    }
    return VexEmit_isClassHandleType(ctx, ty, false);
}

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
    }
    if (!ownerCls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*ownerCls).fieldCount; i++) {
        readonly VexField *f = &(*ownerCls).fields[i];
        if (VexStr_equals((*f).name, fldName)) {
            if (outMangledType) {
                VexStr baseTy = VexEmit_substType(ctx, (*f).typeName);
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
    }
    return nullptr;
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
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && !(*f).isSlice) {
            return VexStr_equalsC(mt, "string") || VexStr_equalsC(mt, "str");
        }
    }
    return false;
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
           VexStr_equalsC(name, "any") || VexStr_equalsC(name, "chars");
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

static bool VexEmit_exprIsChars(readonly VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*e).as.lit);
        return loc && !(*loc).isSlice && VexStr_equalsC((*loc).typeName, "chars");
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        VexStr mt;
        readonly VexField *f = VexEmit_resolveMemberField(ctx, e, &mt);
        if (f && !(*f).isSlice && VexStr_equalsC(mt, "chars")) {
            return true;
        }
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexEmit_exprIsChars(ctx, (*e).as.slice.object);
    }
    if ((*e).kind == VEX_EXPR_CAST && !(*e).as.cast.isSlice &&
        VexStr_equalsC((*e).as.cast.typeName, "chars")) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*e).as.call.callee).as.lit, "chars") &&
        (*e).as.call.argCount == 1u) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*e).as.call.callee).as.member.object &&
        (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Array") &&
        VexStr_equalsC((*(*e).as.call.callee).as.member.field, "copy") &&
        (*e).as.call.argCount == 1u) {
        return VexEmit_exprIsChars(ctx, (*e).as.call.args[0]);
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
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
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
    if (VexEmit_isBlockInstantiator(ctx, e, outElemTy)) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*e).as.call.callee).as.member.object &&
        (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Array") &&
        VexStr_equalsC((*(*e).as.call.callee).as.member.field, "copy") &&
        (*e).as.call.argCount == 1u) {
        return VexEmit_exprIsSlice(ctx, (*e).as.call.args[0], outElemTy);
    }
    return false;
}

static bool VexEmit_exprIsClassHandle(readonly VexEmitCtx *ctx, readonly VexExpr *e, VexStr *outMangled)
{
    if (!e) {
        return false;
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
    if (VexStr_equalsC(ty, "chars")) { fputs("VexChars", out); return; }
    if (VexStr_equalsC(ty, "Class")) { fputs("const VexClass*", out); return; }
    if (VexStr_equalsC(ty, "Range")) { fputs("VexRange", out); return; }
    fprintf(out, "%.*s", (i32) ty.len, ty.data);
}

static fn VexEmit_typeCtx(readonly VexEmitCtx *ctx, FILE *out, VexStr rawTy)
{
    VexEmit_typeSpec(ctx, out, rawTy, false);
}

static fn VexEmit_capIdent(FILE *out, VexStr s)
{
    if (s.len == 0u) {
        return;
    }
    fputc(toupper((unsigned char) s.data[0]), out);
    if (s.len > 1u) {
        fprintf(out, "%.*s", (i32) (s.len - 1u), s.data + 1);
    }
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
        for (bytes i = 0u; i < (*fld).fnParamCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            VexEmit_typeCtx(ctx, out, (*fld).fnParamTypes[i]);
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
static fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth);

static fn VexEmit_selfFieldAccess(VexEmitCtx *ctx, VexStr field)
{
    readonly VexFile *cur = (*ctx).cur;
    string ptrExpr = (*ctx).isDebug
                         ? "(vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__), self.ptr)"
                         : "self.ptr";
    if (VexEmit_classHasOwnField(cur, field)) {
        fprintf((*ctx).out, "(*%s).%.*s", ptrExpr, (i32) field.len, field.data);
    } else if ((*cur).inheritsStruct && (*cur).parentName.len > 0u) {
        fprintf((*ctx).out, "(*%s).base.%.*s", ptrExpr, (i32) field.len, field.data);
    } else {
        fprintf((*ctx).out, "(*%s).%.*s", ptrExpr, (i32) field.len, field.data);
    }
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

static fn VexEmit_expr(VexEmitCtx *ctx, readonly VexExpr *e)
{
    if (!e) {
        return;
    }

    FILE *out = (*ctx).out;

    switch ((*e).kind) {
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_STRING:
        case VEX_EXPR_CHAR:
            fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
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
            fprintf(out, "%.*s", (i32) (*e).as.lit.len, (*e).as.lit.data);
            break;

        case VEX_EXPR_LAMBDA:
            fprintf(out, "&_vex_lambda_%u", (*e).as.lambda.lambdaId);
            break;

        case VEX_EXPR_SIZEOF:
            fputs((*e).as.sizeQuery.isAlign ? "alignof(" : "sizeof(", out);
            VexEmit_typeCtx(ctx, out, (*e).as.sizeQuery.typeName);
            fputc(')', out);
            break;

        case VEX_EXPR_TERNARY:
            fputc('(', out);
            VexEmit_expr(ctx, (*e).as.ternary.cond);
            fputs(" ? ", out);
            VexEmit_expr(ctx, (*e).as.ternary.thenExpr);
            fputs(" : ", out);
            VexEmit_expr(ctx, (*e).as.ternary.elseExpr);
            fputc(')', out);
            break;

        case VEX_EXPR_INDEX: {
            VexStr instElemTy;
            if (VexEmit_isBlockInstantiator(ctx, e, &instElemTy)) {
                fprintf(out, "((VexSlice_%.*s){ (", (i32) instElemTy.len, instElemTy.data);
                VexEmit_typeCtx(ctx, out, instElemTy);
                fputs("*) vex_slice_alloc_raw(vex_ctx_arena(), sizeof(", out);
                VexEmit_typeCtx(ctx, out, instElemTy);
                fputs("), (bytes)(", out);
                VexEmit_expr(ctx, (*e).as.index.index);
                fputs(")), (bytes)(", out);
                VexEmit_expr(ctx, (*e).as.index.index);
                fputs(") })", out);
                break;
            }
            readonly VexExpr *obj = (*e).as.index.object;
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(VexStr));
            bool isSliceObj = VexEmit_exprIsSlice(ctx, obj, &elemTy);
            bool isCharsObj = VexEmit_exprIsChars(ctx, obj);
            bool isStrObj = VexEmit_exprIsString(ctx, obj);
            if (isSliceObj || isCharsObj) {
                VexEmit_expr(ctx, obj);
                fputs(".ptr[", out);
                if ((*ctx).isDebug) {
                    fputs("vex_checked_idx((i64)(", out);
                    VexEmit_expr(ctx, (*e).as.index.index);
                    fputs("), ", out);
                    VexEmit_expr(ctx, obj);
                    fputs(".len, __FILE__, __LINE__)", out);
                } else {
                    VexEmit_expr(ctx, (*e).as.index.index);
                }
                fputc(']', out);
                break;
            }
            VexEmit_expr(ctx, obj);
            fputc('[', out);
            if ((*ctx).isDebug && isStrObj) {
                fputs("vex_checked_idx((i64)(", out);
                VexEmit_expr(ctx, (*e).as.index.index);
                fputs("), vex_str_len(", out);
                VexEmit_expr(ctx, obj);
                fputs("), __FILE__, __LINE__)", out);
            } else if ((*ctx).isDebug && obj && (*obj).kind == VEX_EXPR_IDENT) {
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
            if (VexEmit_exprIsChars(ctx, obj)) {
                fputs("vex_chars_slice(", out);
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
                    VexEmit_expr(ctx, obj);
                    fputs(".len", out);
                }
                fputs("), __FILE__, __LINE__)", out);
                break;
            }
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
                fprintf(out, "((VexSlice_%.*s){ (", (i32) elemTy.len, elemTy.data);
                VexEmit_expr(ctx, obj);
                fputs(").ptr + (", out);
                if ((*e).as.slice.start) {
                    VexEmit_expr(ctx, (*e).as.slice.start);
                } else {
                    fputc('0', out);
                }
                if ((*ctx).isDebug) {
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
                        VexEmit_expr(ctx, obj);
                        fputs(".len", out);
                    }
                    fputs("), ", out);
                    VexEmit_expr(ctx, obj);
                    fputs(".len, __FILE__, __LINE__) })", out);
                } else {
                    fputs("), (bytes)((", out);
                    if ((*e).as.slice.end) {
                        VexEmit_expr(ctx, (*e).as.slice.end);
                    } else {
                        VexEmit_expr(ctx, obj);
                        fputs(".len", out);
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
                    if ((*ctx).isDebug) {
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
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if (!(*e).as.cast.isSlice &&
                       VexStr_equalsC((*e).as.cast.typeName, "string") &&
                       VexEmit_exprIsChars(ctx, (*e).as.cast.operand)) {
                fputs("vex_chars_to_string(vex_ctx_arena(), ", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputc(')', out);
            } else if (!(*e).as.cast.isSlice &&
                       VexStr_equalsC((*e).as.cast.typeName, "chars") &&
                       VexEmit_exprIsString(ctx, (*e).as.cast.operand)) {
                fputs("vex_chars_from_lit(vex_ctx_arena(), ", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs(", vex_str_len(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs("))", out);
            } else if (!(*e).as.cast.isSlice && VexStr_equalsC((*e).as.cast.typeName, "any")) {
                readonly VexExpr *op = (*e).as.cast.operand;
                if (op && (*op).kind == VEX_EXPR_SELF && (*ctx).cur && (*(*ctx).cur).hasStruct) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                    fprintf(out, "vex_any_box(&%.*s_CLASS, self.ptr)",
                            (i32) cname.len, cname.data);
                    break;
                }
                if (op && (*op).kind == VEX_EXPR_IDENT) {
                    VexStr lt = VexEmit_findLocalType(ctx, (*op).as.lit);
                    readonly VexFile *lcls = VexEmit_findClass(ctx, lt);
                    if (lcls && (*lcls).hasStruct) {
                        VexStr mt = VexEmit_findLocalMangledType(ctx, (*op).as.lit);
                        fprintf(out, "vex_any_box(&%.*s_CLASS, %.*s.ptr)",
                                (i32) mt.len, mt.data,
                                (i32) (*op).as.lit.len, (*op).as.lit.data);
                        break;
                    }
                }
                fputs("vex_any_naked((void*)(uintptr_t)(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs("))", out);
            } else if (!(*e).as.cast.isSlice &&
                       VexEmit_isClassHandleType(ctx, (*e).as.cast.typeName, false) &&
                       (*e).as.cast.operand &&
                       (*(*e).as.cast.operand).kind == VEX_EXPR_IDENT &&
                       VexStr_equalsC(VexEmit_findLocalType(ctx, (*(*e).as.cast.operand).as.lit), "any")) {
                VexStr target = VexEmit_substType(ctx, (*e).as.cast.typeName);
                VexStr argName = (*(*e).as.cast.operand).as.lit;
                fprintf(out, "((%.*s){ vex_handle_id_from_ptr(%.*s.ptr), (%.*sData*) %.*s.ptr })",
                        (i32) target.len, target.data,
                        (i32) argName.len, argName.data,
                        (i32) target.len, target.data,
                        (i32) argName.len, argName.data);
            } else if ((*e).as.cast.operand &&
                       (*(*e).as.cast.operand).kind == VEX_EXPR_EMPTY_BLOCK) {
                fputs("((", out);
                VexEmit_typeSpec(ctx, out, (*e).as.cast.typeName, (*e).as.cast.isSlice);
                fputs("){0})", out);
            } else {
                fputs("((", out);
                VexEmit_typeSpec(ctx, out, (*e).as.cast.typeName, (*e).as.cast.isSlice);
                fputs(")(", out);
                VexEmit_expr(ctx, (*e).as.cast.operand);
                fputs("))", out);
            }
            break;

        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            if (op && (*op).kind == VEX_EXPR_IDENT && VexEmit_isLocalAtomic(ctx, (*op).as.lit)) {
                if ((*e).as.postfix.op == VEX_TOK_PLUS_PLUS) {
                    fprintf(out, "atomic_fetch_add(&%.*s, 1)", (i32) (*op).as.lit.len, (*op).as.lit.data);
                } else {
                    fprintf(out, "atomic_fetch_sub(&%.*s, 1)", (i32) (*op).as.lit.len, (*op).as.lit.data);
                }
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
                VexEmit_selfFieldAccess(ctx, fld);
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
                if (VexEmit_exprIsChars(ctx, obj) || VexEmit_exprIsSlice(ctx, obj, &sliceElem)) {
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
                        if ((*ctx).isDebug) {
                            fprintf(out, "(*(vex_checked_handle(%.*s.id, %.*s.ptr, __FILE__, __LINE__), %.*s.ptr)).%s%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    VexEmit_classHasOwnField(lcls, fld) ? "" : "base.",
                                    (i32) fld.len, fld.data);
                        } else if (VexEmit_classHasOwnField(lcls, fld)) {
                            fprintf(out, "(*%.*s.ptr).%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) fld.len, fld.data);
                        } else {
                            fprintf(out, "(*%.*s.ptr).base.%.*s",
                                    (i32) (*obj).as.lit.len, (*obj).as.lit.data,
                                    (i32) fld.len, fld.data);
                        }
                        return;
                    }
                }
            }
            if ((*obj).kind == VEX_EXPR_MEMBER && (*(*obj).as.member.object).kind == VEX_EXPR_IDENT) {
                readonly VexFile *owner = VexEmit_findClass(ctx, (*(*obj).as.member.object).as.lit);
                if (owner && VexEmit_classHasEnum(owner, (*obj).as.member.field)) {
                    fprintf(out, "%.*s_%.*s",
                            (i32) (*obj).as.member.field.len, (*obj).as.member.field.data,
                            (i32) fld.len, fld.data);
                    return;
                }
            }
            VexEmit_expr(ctx, obj);
            fprintf(out, ".%.*s", (i32) fld.len, fld.data);
            break;
        }

        case VEX_EXPR_CALL: {
            readonly VexExpr *callee = (*e).as.call.callee;

            if ((*e).as.call.isConstructDelegate) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                fprintf(out, "self = %.*s_%zu(vex_arena", (i32) cname.len, cname.data, (*e).as.call.argCount);
                for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[i]);
                }
                fputc(')', out);
                return;
            }

            if ((*callee).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*callee).as.lit, "chars") && (*e).as.call.argCount == 1u) {
                    fputs("vex_chars_alloc(vex_ctx_arena(), (bytes)(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputs("))", out);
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
                    fprintf(out, "%.*s_%zu(vex_ctx_arena()", (i32) cname.len, cname.data, (*e).as.call.argCount);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs(", ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                    fputc(')', out);
                    return;
                }
                if (VexEmit_classHasMethod((*ctx).cur, (*callee).as.lit)) {
                    VexStr cname = (*ctx).activeMangledClass.len > 0u
                                       ? (*ctx).activeMangledClass
                                       : (*(*ctx).cur).className;
                    fprintf(out, "%.*s_%.*s(",
                            (i32) cname.len, cname.data,
                            (i32) (*callee).as.lit.len, (*callee).as.lit.data);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                    }
                    fputc(')', out);
                    return;
                }
            }

            if ((*callee).kind == VEX_EXPR_MEMBER &&
                (*(*callee).as.member.object).kind == VEX_EXPR_SELF &&
                VexEmit_classHasMethod((*ctx).cur, (*callee).as.member.field)) {
                VexStr cname = (*ctx).activeMangledClass.len > 0u
                                   ? (*ctx).activeMangledClass
                                   : (*(*ctx).cur).className;
                bool takesSelf = true;
                for (bytes mi = 0u; mi < (*(*ctx).cur).methodCount; mi++) {
                    if (VexStr_equals((*(*ctx).cur).methods[mi].name, (*callee).as.member.field)) {
                        takesSelf = (*(*ctx).cur).methods[mi].hasSelf;
                        break;
                    }
                }
                fprintf(out, "%.*s_%.*s(",
                        (i32) cname.len, cname.data,
                        (i32) (*callee).as.member.field.len, (*callee).as.member.field.data);
                if (takesSelf) {
                    fputs("self", out);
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

                if (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "print")) {
                    fputs("do { ", out);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs("vex_print_one(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                        fputs("); ", out);
                    }
                    fputs("vex_print_nl(); } while (0)", out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Console") && VexStr_equalsC(fnName, "throw")) {
                    fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs("vex_throw_one(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                        fputs("); ", out);
                    }
                    fputs("vex_print_nl_stream(stderr); } while (0)", out);
                    return;
                }

                if (VexStr_equalsC(clsName, "System") && VexStr_equalsC(fnName, "crash")) {
                    fputs("do { vex_throw_prefix(__FILE__, __LINE__); ", out);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        fputs("vex_throw_one(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[i]);
                        fputs("); ", out);
                    }
                    fputs("vex_print_nl_stream(stderr); vex_crash_now(__FILE__, __LINE__); } while (0)", out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 1u) {
                    fputs("VexClass_of(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "name") && (*e).as.call.argCount == 1u) {
                    fputs("VexClass_name(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputc(')', out);
                    return;
                }

                if (VexStr_equalsC(clsName, "Class") && VexStr_equalsC(fnName, "equals") && (*e).as.call.argCount == 2u) {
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

                if (VexStr_equalsC(clsName, "Range") && VexStr_equalsC(fnName, "of") && (*e).as.call.argCount == 2u) {
                    fputs("VexRange_of(", out);
                    VexEmit_expr(ctx, (*e).as.call.args[0]);
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.call.args[1]);
                    fputc(')', out);
                    return;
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
                    if (VexEmit_exprIsChars(ctx, (*e).as.call.args[0])) {
                        fputs("vex_chars_copy(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                }

                if (VexStr_equalsC(clsName, "Chars")) {
                    if (VexStr_equalsC(fnName, "toString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_chars_to_string(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputc(')', out);
                        return;
                    }
                    if (VexStr_equalsC(fnName, "fromString") && (*e).as.call.argCount == 1u) {
                        fputs("vex_chars_from_lit(vex_ctx_arena(), ", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs(", vex_str_len(", out);
                        VexEmit_expr(ctx, (*e).as.call.args[0]);
                        fputs("))", out);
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
                    readonly VexMethod *calledMeth = nullptr;
                    for (bytes mi = 0u; mi < (*targetCls).methodCount; mi++) {
                        if (VexStr_equals((*targetCls).methods[mi].name, fnName)) {
                            calledMeth = &(*targetCls).methods[mi];
                            break;
                        }
                    }
                    fprintf(out, "%.*s_%.*s(",
                            (i32) dispatchCls.len, dispatchCls.data,
                            (i32) fnName.len, fnName.data);
                    for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                        if (i > 0u) {
                            fputs(", ", out);
                        }
                        if (calledMeth && i < (*calledMeth).paramCount &&
                            ((*(*e).as.call.args[i]).kind == VEX_EXPR_NULL ||
                             (*(*e).as.call.args[i]).kind == VEX_EXPR_EMPTY_BLOCK) &&
                            VexEmit_isAggregateZeroType(ctx, (*calledMeth).params[i].typeName,
                                                        (*calledMeth).params[i].isSlice)) {
                            fputc('(', out);
                            VexEmit_typeSpec(ctx, out, (*calledMeth).params[i].typeName,
                                             (*calledMeth).params[i].isSlice);
                            fputs("){0}", out);
                        } else {
                            VexEmit_expr(ctx, (*e).as.call.args[i]);
                        }
                    }
                    fputc(')', out);
                    return;
                }
            }

            VexEmit_expr(ctx, callee);
            fputc('(', out);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (i > 0u) {
                    fputs(", ", out);
                }
                VexEmit_expr(ctx, (*e).as.call.args[i]);
            }
            fputc(')', out);
            break;
        }

        case VEX_EXPR_UNARY:
            fputc('(', out);
            VexEmit_op(out, (*e).as.unary.op);
            VexEmit_expr(ctx, (*e).as.unary.operand);
            fputc(')', out);
            break;

        case VEX_EXPR_BINARY: {
            if ((*e).as.binary.op == VEX_TOK_STAR_STAR) {
                fputs("vex_pow_f64((f64)(", out);
                VexEmit_expr(ctx, (*e).as.binary.left);
                fputs("), (f64)(", out);
                VexEmit_expr(ctx, (*e).as.binary.right);
                fputs("))", out);
                break;
            }
            if ((*ctx).isDebug && ((*e).as.binary.op == VEX_TOK_SLASH || (*e).as.binary.op == VEX_TOK_PERCENT)) {
                fputs((*e).as.binary.op == VEX_TOK_SLASH ? "VEX_DBG_DIV(" : "VEX_DBG_MOD(", out);
                VexEmit_expr(ctx, (*e).as.binary.left);
                fputs(", ", out);
                VexEmit_expr(ctx, (*e).as.binary.right);
                fputs(", __FILE__, __LINE__)", out);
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
                if (VexEmit_exprIsChars(ctx, (*e).as.binary.left) &&
                    VexEmit_exprIsChars(ctx, (*e).as.binary.right)) {
                    if ((*e).as.binary.op == VEX_TOK_NEQ) {
                        fputc('!', out);
                    }
                    fputs("vex_chars_eq(", out);
                    VexEmit_expr(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.binary.right);
                    fputc(')', out);
                    break;
                }
                if (VexEmit_exprIsString(ctx, (*e).as.binary.left) ||
                    VexEmit_exprIsString(ctx, (*e).as.binary.right)) {
                    if ((*e).as.binary.op == VEX_TOK_NEQ) {
                        fputc('!', out);
                    }
                    fputs("vex_str_eq(", out);
                    VexEmit_expr(ctx, (*e).as.binary.left);
                    fputs(", ", out);
                    VexEmit_expr(ctx, (*e).as.binary.right);
                    fputc(')', out);
                    break;
                }
            }
            fputc('(', out);
            VexEmit_expr(ctx, (*e).as.binary.left);
            fputc(' ', out);
            VexEmit_op(out, (*e).as.binary.op);
            fputc(' ', out);
            VexEmit_expr(ctx, (*e).as.binary.right);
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

static fn VexEmit_stmts(VexEmitCtx *ctx, VexStmt *readonly *stmts, bytes count, i32 depth)
{
    FILE *out = (*ctx).out;
    bytes saved = (*ctx).localCount;

    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        VexEmit_indent(out, depth);
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                VexStr resolvedTy = VexEmit_substType(ctx, (*s).as.varDecl.typeName);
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
                    if (!(*s).as.varDecl.isSlice &&
                        VexStr_equalsC(resolvedTy, "chars") &&
                        (*initE).kind == VEX_EXPR_STRING) {
                        fprintf(out, "vex_chars_from_lit(vex_ctx_arena(), %.*s, (bytes)(sizeof(%.*s) - 1u))",
                                (i32) (*initE).as.lit.len, (*initE).as.lit.data,
                                (i32) (*initE).as.lit.len, (*initE).as.lit.data);
                    } else if (((*initE).kind == VEX_EXPR_NULL || (*initE).kind == VEX_EXPR_EMPTY_BLOCK) &&
                               VexEmit_isAggregateZeroType(ctx, mangled, (*s).as.varDecl.isSlice)) {
                        fputs("{0}", out);
                    } else if ((*s).as.varDecl.genericArgCount > 0u &&
                               (*initE).kind == VEX_EXPR_CALL &&
                               (*(*initE).as.call.callee).kind == VEX_EXPR_IDENT &&
                               VexStr_equals((*(*initE).as.call.callee).as.lit, (*s).as.varDecl.typeName) &&
                               (*initE).as.call.genericArgCount == 0u) {
                        fprintf(out, "%.*s_%zu(vex_ctx_arena()",
                                (i32) mangled.len, mangled.data, (*initE).as.call.argCount);
                        for (bytes a = 0u; a < (*initE).as.call.argCount; a++) {
                            fputs(", ", out);
                            VexEmit_expr(ctx, (*initE).as.call.args[a]);
                        }
                        fputc(')', out);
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
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT && VexEmit_isLocalAtomic(ctx, (*tgt).as.lit)) {
                    if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN) {
                        fprintf(out, "atomic_fetch_add(&%.*s, ", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(");\n", out);
                        break;
                    }
                    if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN) {
                        fprintf(out, "atomic_fetch_sub(&%.*s, ", (i32) (*tgt).as.lit.len, (*tgt).as.lit.data);
                        VexEmit_expr(ctx, (*s).as.assign.value);
                        fputs(");\n", out);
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
                VexEmit_expr(ctx, tgt);
                fputc(' ', out);
                VexEmit_op(out, (*s).as.assign.op);
                fputc(' ', out);
                VexEmit_expr(ctx, (*s).as.assign.value);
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
                            VexEmit_expr(ctx, (*s).as.ret.value);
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
                        VexEmit_expr(ctx, (*s).as.ret.value);
                    }
                    fputs(";\n", out);
                } else {
                    fputs((*ctx).inConstruct ? "return self;\n" : "return;\n", out);
                }
                break;

            case VEX_STMT_IF:
                fputs("if (", out);
                VexEmit_expr(ctx, (*s).as.ifStmt.cond);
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
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                fputs("while (", out);
                VexEmit_expr(ctx, (*s).as.whileStmt.cond);
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                break;

            case VEX_STMT_DO_WHILE:
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                fputs("do {\n", out);
                VexEmit_stmts(ctx, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth + 1);
                VexEmit_indent(out, depth);
                fputs("} while (", out);
                VexEmit_expr(ctx, (*s).as.whileStmt.cond);
                fputs(");\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                break;

            case VEX_STMT_FOR_C: {
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                fputs("for (", out);
                if ((*s).as.forC.initCount > 0u) {
                    if ((*s).as.forC.inits[0].typeName.len > 0u) {
                        VexEmit_typeSpec(ctx, out, (*s).as.forC.inits[0].typeName, (*s).as.forC.inits[0].isSlice);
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
                            VexEmit_expr(ctx, (*s).as.forC.inits[k].init);
                        }
                        VexStr empty;
                        empty.data = nullptr;
                        empty.len = 0u;
                        VexEmit_pushLocal(ctx,
                                          (*s).as.forC.inits[k].varName,
                                          (*s).as.forC.inits[k].typeName,
                                          (*s).as.forC.inits[k].typeName,
                                          empty, (*s).as.forC.inits[k].isSlice, false);
                    }
                }
                fputs("; ", out);
                if ((*s).as.forC.cond) {
                    VexEmit_expr(ctx, (*s).as.forC.cond);
                }
                fputs("; ", out);
                if ((*s).as.forC.step) {
                    VexEmit_expr(ctx, (*s).as.forC.step);
                }
                fputs(") {\n", out);
                VexEmit_stmts(ctx, (*s).as.forC.body, (*s).as.forC.bodyCount, depth + 1);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
                (*ctx).loopDepth = (*ctx).loopDepth - 1u;
                (*ctx).localCount = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                bytes loopSaved = (*ctx).localCount;
                (*ctx).loopCtxDepths[(*ctx).loopDepth] = (*ctx).ctxDepth;
                (*ctx).loopDepth = (*ctx).loopDepth + 1u;
                VexStr sliceElem;
                bool isCharsIt = VexEmit_exprIsChars(ctx, (*s).as.forIn.iterable);
                bool isSliceIt = VexEmit_exprIsSlice(ctx, (*s).as.forIn.iterable, &sliceElem);
                fputs("{\n", out);
                if (isCharsIt || isSliceIt) {
                    VexStr elemTy = isCharsIt ? VexStr_fromC("utf8") : sliceElem;
                    VexEmit_indent(out, depth + 1);
                    VexEmit_typeSpec(ctx, out, isCharsIt ? VexStr_fromC("chars") : elemTy, !isCharsIt);
                    fputs(" _vex_it = ", out);
                    VexEmit_expr(ctx, (*s).as.forIn.iterable);
                    fputs(";\n", out);
                    VexEmit_indent(out, depth + 1);
                    fputs("for (bytes _vex_idx = 0u; _vex_idx < _vex_it.len; _vex_idx = _vex_idx + 1u) {\n", out);
                    VexEmit_indent(out, depth + 2);
                    VexStr varTy = (*s).as.forIn.typeName.len > 0u ? (*s).as.forIn.typeName : elemTy;
                    VexEmit_typeCtx(ctx, out, varTy);
                    fprintf(out, " %.*s = _vex_it.ptr[_vex_idx];\n",
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    VexStr empty;
                    empty.data = nullptr;
                    empty.len = 0u;
                    VexEmit_pushLocal(ctx, (*s).as.forIn.varName, varTy, varTy, empty, false, false);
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
                fputs("switch (", out);
                VexEmit_expr(ctx, (*s).as.switchStmt.expr);
                fputs(") {\n", out);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    VexEmit_indent(out, depth + 1);
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        fputs("default: {\n", out);
                    } else {
                        fputs("case ", out);
                        VexEmit_expr(ctx, (*s).as.switchStmt.cases[c].value);
                        fputs(": {\n", out);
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
                break;

            case VEX_STMT_BREAK:
                if ((*ctx).loopDepth > 0u &&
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
                if ((*ctx).loopDepth > 0u &&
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

            case VEX_STMT_ASM:
                fprintf(out, "__asm__ volatile (%.*s);\n",
                        (i32) (*s).as.asmStmt.rawBody.len, (*s).as.asmStmt.rawBody.data);
                break;

            case VEX_STMT_DECONSTRUCT: {
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    readonly VexEmitLocal *loc = VexEmit_findLocal(ctx, (*tgt).as.lit);
                    if (loc && ((*loc).isSlice || VexStr_equalsC((*loc).typeName, "chars"))) {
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
                    if (fld && ((*fld).isSlice || VexStr_equalsC((*fld).typeName, "chars"))) {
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

            case VEX_STMT_PUSH_CONTEXT: {
                u32 cid = (*ctx).nextCtxId + 1u;
                (*ctx).nextCtxId = cid;
                fprintf(out, "{\n");
                VexEmit_indent(out, depth + 1);
                fprintf(out, "VexContext _vex_ctx_%u = vex_ctx_push(", cid);
                readonly VexExpr *aex = (*s).as.pushCtx.arenaExpr;
                if (aex && (*aex).kind == VEX_EXPR_MEMBER && (*aex).as.member.object &&
                    (*(*aex).as.member.object).kind == VEX_EXPR_IDENT &&
                    VexStr_equalsC((*(*aex).as.member.object).as.lit, "context")) {
                    VexEmit_expr(ctx, aex);
                } else {
                    fputs("(VexArena*) (uintptr_t) MemoryArena_raw(", out);
                    VexEmit_expr(ctx, aex);
                    fputc(')', out);
                }
                fputs(");\n", out);
                if ((*ctx).ctxDepth < 32u) {
                    (*ctx).ctxIds[(*ctx).ctxDepth] = cid;
                    (*ctx).ctxDepth = (*ctx).ctxDepth + 1u;
                    VexEmit_stmts(ctx, (*s).as.pushCtx.body, (*s).as.pushCtx.bodyCount, depth + 1);
                    (*ctx).ctxDepth = (*ctx).ctxDepth - 1u;
                } else {
                    VexEmit_stmts(ctx, (*s).as.pushCtx.body, (*s).as.pushCtx.bodyCount, depth + 1);
                }
                VexEmit_indent(out, depth + 1);
                fprintf(out, "vex_ctx_pop(_vex_ctx_%u);\n", cid);
                VexEmit_indent(out, depth);
                fputs("}\n", out);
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
            fprintf(out, "static void _vex_lambda_%u(", (*e).as.lambda.lambdaId);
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
            (*ctx).localCount = 0u;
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
            case VEX_STMT_DO_WHILE:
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
            case VEX_STMT_PUSH_CONTEXT:
                VexEmit_hoistExprLambdas(ctx, (*s).as.pushCtx.arenaExpr);
                VexEmit_hoistStmtLambdas(ctx, (*s).as.pushCtx.body, (*s).as.pushCtx.bodyCount);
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
        fprintf(out, "%.*s %.*s_%zu(VexArena *vex_arena",
                (i32) clsName.len, clsName.data,
                (i32) clsName.len, clsName.data,
                (*m).paramCount);
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            fputs(", [[maybe_unused]] ", out);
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
    fprintf(out, " %.*s_%.*s(",
            (i32) clsName.len, clsName.data,
            (i32) (*m).name.len, (*m).name.data);
    if ((*m).paramCount == 0u) {
        fputs("void", out);
    } else {
        for (bytes i = 0u; i < (*m).paramCount; i++) {
            if (i > 0u) {
                fputs(", ", out);
            }
            fputs("[[maybe_unused]] ", out);
            if ((*m).params[i].isSelf) {
                fprintf(out, "%.*s self", (i32) clsName.len, clsName.data);
            } else if ((*m).params[i].isFnParam) {
                VexEmit_fnParamDecl(ctx, out, &(*m).params[i]);
            } else if ((*m).params[i].isVariadic) {
                fputs("VexSlice_string", out);
                if ((*m).params[i].name.len > 0u) {
                    fprintf(out, " %.*s", (i32) (*m).params[i].name.len, (*m).params[i].name.data);
                } else {
                    fputs(" args", out);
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
                VexStr *subArgs = (VexStr*) VexCompilerArena_alloc(
                    arena, (*s).as.varDecl.genericArgCount * sizeof(VexStr));
                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                    subArgs[g] = VexEmit_substType(subCtx, (*s).as.varDecl.genericArgs[g]);
                }
                if (VexEmit_collectInst(arena, insts, instCount,
                                        (*s).as.varDecl.typeName,
                                        subArgs, (*s).as.varDecl.genericArgCount)) {
                    added = true;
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
        } else if ((*s).kind == VEX_STMT_WHILE || (*s).kind == VEX_STMT_DO_WHILE) {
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
        } else if ((*s).kind == VEX_STMT_PUSH_CONTEXT) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.pushCtx.body, (*s).as.pushCtx.bodyCount, insts, instCount);
        } else if ((*s).kind == VEX_STMT_BLOCK) {
            added |= VexEmit_scanStmtsForGenerics(arena, subCtx, (*s).as.block.stmts, (*s).as.block.count, insts, instCount);
        }
    }
    return added;
}

static fn VexEmit_emitStructAndAccessors(readonly VexEmitCtx *ctx, FILE *hf,
                                         readonly VexFile *f, VexStr clsName)
{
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
    fprintf(hf, "static inline VexSlice_%.*s VexSlice_%.*s_copy(VexArena *arena, VexSlice_%.*s s)\n{\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "    return (VexSlice_%.*s){ (%.*s*) vex_block_copy_raw(arena, s.ptr, sizeof(%.*s), s.len), s.len };\n}\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);
    fprintf(hf, "struct %.*sData {\n", (i32) clsName.len, clsName.data);
    if ((*f).inheritsStruct && (*f).parentName.len > 0u) {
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
                VexStr mang = VexEmit_mangleGeneric((*ctx).arena, (*f).fields[i].typeName, subArgs, n);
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

    if ((*f).inheritsStruct && (*f).parentName.len > 0u) {
        fprintf(hf, "_Static_assert(offsetof(%.*sData, base) == 0, \"inherited struct must be at offset 0\");\n\n",
                (i32) clsName.len, clsName.data);
    }

    fprintf(hf, "static const VexClass %.*s_CLASS = { \"%.*s\", sizeof(%.*sData) };\n\n",
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data,
            (i32) clsName.len, clsName.data);

    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        if (!(*f).fields[i].isPublic || (*f).fields[i].isFnField || (*f).fields[i].arrayLen.len > 0u) {
            continue;
        }
        if (!VexEmit_classHasMethod(f, (*f).fields[i].name)) {
            fputs("static inline ", hf);
            VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
            fprintf(hf, " %.*s_%.*s(%.*s self)\n{\n",
                    (i32) clsName.len, clsName.data,
                    (i32) (*f).fields[i].name.len, (*f).fields[i].name.data,
                    (i32) clsName.len, clsName.data);
            if ((*ctx).isDebug) {
                fputs("    vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__);\n", hf);
            }
            fprintf(hf, "    return (*self.ptr).%.*s;\n}\n\n",
                    (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
        }

        if (!(*f).fields[i].isFinal && !VexEmit_classHasSetter(f, (*f).fields[i].name)) {
            fprintf(hf, "static inline void %.*s_set", (i32) clsName.len, clsName.data);
            VexEmit_capIdent(hf, (*f).fields[i].name);
            fprintf(hf, "(%.*s self, ", (i32) clsName.len, clsName.data);
            VexEmit_typeSpec(ctx, hf, (*f).fields[i].typeName, (*f).fields[i].isSlice);
            fputs(" val)\n{\n", hf);
            if ((*ctx).isDebug) {
                fputs("    vex_checked_handle(self.id, self.ptr, __FILE__, __LINE__);\n", hf);
            }
            fprintf(hf, "    (*self.ptr).%.*s = val;\n}\n\n",
                    (i32) (*f).fields[i].name.len, (*f).fields[i].name.data);
        }
    }
}

static fn VexEmit_emitMethodBody(VexEmitCtx *ctx, FILE *cf, readonly VexFile *f,
                                 VexStr clsName, readonly VexMethod *m)
{
    if ((*m).isIntrinsic) {
        return;
    }
    fprintf(cf, "#line %u \"%s\"\n", (*m).line, (*f).filename);
    VexEmit_methodSigCtx(ctx, cf, clsName, m);
    fputs("\n{\n", cf);

    (*ctx).localCount = 0u;
    (*ctx).inConstruct = (*m).isConstruct;
    (*ctx).ctxDepth = 0u;
    (*ctx).loopDepth = 0u;
    (*ctx).activeReturnType = VexEmit_substType(ctx, (*m).returnType);
    (*ctx).activeReturnIsSlice = (*m).returnIsSlice;

    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    for (bytes p = 0u; p < (*m).paramCount; p++) {
        if ((*m).params[p].isSelf) {
            VexEmit_pushLocal(ctx, (*m).params[p].name, (*f).className, clsName, empty, false, false);
        } else if ((*m).params[p].isVariadic) {
            VexStr vname = (*m).params[p].name.len > 0u ? (*m).params[p].name : VexStr_fromC("args");
            VexEmit_pushLocal(ctx, vname, VexStr_fromC("string"), VexStr_fromC("string"), empty, true, false);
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
        u64 tag = VexEmit_classTag(clsName);
        fprintf(cf, "    %.*s self;\n", (i32) clsName.len, clsName.data);
        fprintf(cf, "    self.ptr = (%.*sData*) vex_arena_alloc(vex_arena, 0x%04llXULL, sizeof(%.*sData), &self.id);\n",
                (i32) clsName.len, clsName.data,
                (unsigned long long) tag,
                (i32) clsName.len, clsName.data);
        VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
        fputs("    return self;\n", cf);
    } else {
        VexEmit_stmts(ctx, (*m).body, (*m).bodyCount, 1);
    }
    fputs("}\n\n", cf);
}

static bool VexEmit_oneFile(VexCompilerArena *arena, readonly VexFile *files,
                            bytes fileCount, readonly VexFile *f, string outDir,
                            const VexGenericInst *insts, bytes instCount, bool isDebug)
{
    char hPath[512];
    char cPath[512];
    snprintf(hPath, sizeof(hPath), "%s/vex_gen_%.*s.h", outDir, (i32) (*f).className.len, (*f).className.data);
    snprintf(cPath, sizeof(cPath), "%s/vex_gen_%.*s.c", outDir, (i32) (*f).className.len, (*f).className.data);

    FILE *hf = fopen(hPath, "w");
    if (!hf) {
        fprintf(stderr, "vexc: cannot open '%s' for writing\n", hPath);
        return false;
    }

    fprintf(hf, "#ifndef VEX_GEN_%.*s_H\n#define VEX_GEN_%.*s_H\n\n",
            (i32) (*f).className.len, (*f).className.data,
            (i32) (*f).className.len, (*f).className.data);
    fputs("#include \"vex_runtime.h\"\n", hf);
    fputs("_Static_assert(VEX_RUNTIME_ABI == 2, \"vex runtime ABI mismatch\");\n", hf);

    for (bytes i = 0u; i < (*f).externCount; i++) {
        if ((*f).externs[i].header.len > 0u) {
            fprintf(hf, "#include \"%.*s\"\n",
                    (i32) (*f).externs[i].header.len, (*f).externs[i].header.data);
        }
    }

    for (bytes i = 0u; i < (*f).importCount; i++) {
        if (VexEmit_isBuiltinIntrinsicClass((*f).imports[i].className)) {
            continue;
        }
        fprintf(hf, "#include \"vex_gen_%.*s.h\"\n",
                (i32) (*f).imports[i].className.len, (*f).imports[i].className.data);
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
                if (VexStr_equals(targ, (*f).className)) {
                    continue;
                }
                bool isCls = false;
                for (bytes fc = 0u; fc < fileCount; fc++) {
                    if (VexStr_equals(files[fc].className, targ)) {
                        isCls = true;
                        break;
                    }
                }
                if (!isCls) {
                    continue;
                }
                bool already = false;
                for (bytes k = 0u; k < (*f).importCount; k++) {
                    if (VexStr_equals((*f).imports[k].className, targ)) {
                        already = true;
                        break;
                    }
                }
                if (!already) {
                    fprintf(hf, "#include \"vex_gen_%.*s.h\"\n", (i32) targ.len, targ.data);
                }
            }
        }
    }
    fputc('\n', hf);

    for (bytes i = 0u; i < (*f).enumCount; i++) {
        readonly VexEnumDecl *ed = &(*f).enums[i];
        fprintf(hf, "typedef enum %.*s {\n", (i32) (*ed).name.len, (*ed).name.data);
        for (bytes v = 0u; v < (*ed).variantCount; v++) {
            fprintf(hf, "    %.*s_%.*s",
                    (i32) (*ed).name.len, (*ed).name.data,
                    (i32) (*ed).variants[v].len, (*ed).variants[v].data);
            if ((*ed).hasVariantValue && (*ed).hasVariantValue[v]) {
                fprintf(hf, " = %lld", (long long) (*ed).variantValues[v]);
            }
            fprintf(hf, "%s\n", (v + 1u < (*ed).variantCount) ? "," : "");
        }
        fprintf(hf, "} %.*s;\n\n", (i32) (*ed).name.len, (*ed).name.data);

        fprintf(hf, "static inline str %.*s_name(%.*s v)\n{\n    switch (v) {\n",
                (i32) (*ed).name.len, (*ed).name.data,
                (i32) (*ed).name.len, (*ed).name.data);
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
            ctx.activeMangledClass = insts[gi].mangledName;
            if ((*f).hasStruct) {
                VexEmit_emitStructAndAccessors(&ctx, hf, f, insts[gi].mangledName);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if ((*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, hf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", hf);
            }
            fputc('\n', hf);
        }
        fputs("\n#endif\n", hf);
        fclose(hf);

        FILE *cf = fopen(cPath, "w");
        if (!cf) {
            fprintf(stderr, "vexc: cannot open '%s' for writing\n", cPath);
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
            ctx.activeMangledClass = insts[gi].mangledName;
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!(*f).methods[m].isIntrinsic) {
                    VexEmit_hoistStmtLambdas(&ctx, (*f).methods[m].body, (*f).methods[m].bodyCount);
                }
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                if (!(*f).methods[m].isPrivate || (*f).methods[m].isIntrinsic) {
                    continue;
                }
                VexEmit_methodSigCtx(&ctx, cf, insts[gi].mangledName, &(*f).methods[m]);
                fputs(";\n", cf);
            }
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                VexEmit_emitMethodBody(&ctx, cf, f, insts[gi].mangledName, &(*f).methods[m]);
            }
        }
        fclose(cf);
        return true;
    }

    if ((*f).hasStruct) {
        VexEmit_emitStructAndAccessors(&ctx, hf, f, (*f).className);
    }

    FILE *prevOut = ctx.out;
    ctx.out = hf;
    bool emittedConst = false;
    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        readonly VexModuleVar *mv = &(*f).modVars[i];
        if (!(*mv).isFinal || (*mv).isAtomic || (*mv).isSlice ||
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
    ctx.out = prevOut;

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if ((*f).methods[i].isPrivate || (*f).methods[i].isIntrinsic) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, hf, (*f).className, &(*f).methods[i]);
        fputs(";\n", hf);
    }

    if ((*f).parentName.len > 0u) {
        readonly VexFile *parent = VexEmit_findClass(&ctx, (*f).parentName);
        if (parent) {
            fputc('\n', hf);
            for (bytes i = 0u; i < (*parent).methodCount; i++) {
                readonly VexMethod *pm = &(*parent).methods[i];
                if ((*pm).isPrivate || (*pm).isConstruct || (*pm).isDeconstruct || (*pm).isIntrinsic) {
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
        fprintf(stderr, "vexc: cannot open '%s' for writing\n", cPath);
        return false;
    }

    fprintf(cf, "#include \"vex_gen_%.*s.h\"\n\n", (i32) (*f).className.len, (*f).className.data);
    ctx.out = cf;

    for (bytes i = 0u; i < (*f).modVarCount; i++) {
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
    if ((*f).modVarCount > 0u) {
        fputc('\n', cf);
    }

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isPrivate || (*f).methods[i].isIntrinsic) {
            continue;
        }
        VexEmit_methodSigCtx(&ctx, cf, (*f).className, &(*f).methods[i]);
        fputs(";\n", cf);
    }
    fputc('\n', cf);

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        if (!(*f).methods[i].isIntrinsic) {
            VexEmit_hoistStmtLambdas(&ctx, (*f).methods[i].body, (*f).methods[i].bodyCount);
        }
    }

    readonly VexMethod *mainMeth = nullptr;
    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        if (VexStr_equalsC((*f).className, "Main") && VexStr_equalsC((*m).name, "main")) {
            mainMeth = m;
        }
        VexEmit_emitMethodBody(&ctx, cf, f, (*f).className, m);
    }

    if (mainMeth) {
        bool hasArgs = (*mainMeth).paramCount > 0u;
        bool hasRet = (*mainMeth).returnType.len > 0u;
        if (hasArgs) {
            fputs("int main(int argc, char **argv)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            fputs("    VexSlice_string vex_args = vex_args_from_argv(vex_ctx_arena(), argc, argv);\n", cf);
            if (hasRet) {
                fputs("    i32 vex_rc = Main_main(vex_args);\n", cf);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fputs("    Main_main(vex_args);\n", cf);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        } else {
            fputs("int main(void)\n{\n", cf);
            fputs("    vex_runtime_init();\n", cf);
            if (hasRet) {
                fputs("    i32 vex_rc = Main_main();\n", cf);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return (int) vex_rc;\n", cf);
            } else {
                fputs("    Main_main();\n", cf);
                fputs("    vex_runtime_shutdown();\n", cf);
                fputs("    return 0;\n", cf);
            }
            fputs("}\n", cf);
        }
    }

    fclose(cf);
    return true;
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
bool vex_emit_c_program(VexCompilerArena *arena, readonly VexFile *files,
                        bytes fileCount, string outDir, bool isDebug)
{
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
                for (bytes m = 0u; m < (*f).methodCount; m++) {
                    if (!(*f).methods[m].isIntrinsic) {
                        changed |= VexEmit_scanStmtsForGenerics(
                            arena, &scanCtx, (*f).methods[m].body,
                            (*f).methods[m].bodyCount, &insts, &instCount);
                    }
                }
                for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
                    if ((*f).fields[fi].genericArgCount > 0u) {
                        changed |= VexEmit_collectInst(
                            arena, &insts, &instCount, (*f).fields[fi].typeName,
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
                    scanCtx.substParams = (*f).genericParams;
                    scanCtx.substArgs = insts[gi].typeArgs;
                    scanCtx.substCount = (*f).genericParamCount < insts[gi].typeArgCount
                                             ? (*f).genericParamCount : insts[gi].typeArgCount;
                    for (bytes m = 0u; m < (*f).methodCount; m++) {
                        if (!(*f).methods[m].isIntrinsic) {
                            changed |= VexEmit_scanStmtsForGenerics(
                                arena, &scanCtx, (*f).methods[m].body,
                                (*f).methods[m].bodyCount, &insts, &instCount);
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
        if (!VexEmit_oneFile(arena, files, fileCount, &files[i], outDir, insts, instCount, isDebug)) {
            return false;
        }
    }
    return true;
}
