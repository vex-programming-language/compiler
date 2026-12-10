#include "vex_check.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>

static bool g_vexCheckStrict = false;
static bool g_vexCheckHadWarning = false;

fn vex_check_set_strict(bool strict)
{
    g_vexCheckStrict = strict;
}

static fn VexCheck_onWarn(void)
{
    g_vexCheckHadWarning = true;
}

static bool VexCheck_isReservedPrimitive(VexStr name)
{
    static const char *const prims[] = {
        "i8", "i16", "i32", "i64", "i128",
        "u8", "u16", "u32", "u64", "u128", "bytes",
        "b16", "f16", "f32", "f64",
        "bool", "utf8", "string", "any", "enum",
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

static VexLocalVar *VexScope_findInCurrentScope(VexScope *sc, VexStr name)
{
    for (bytes i = (*sc).count; i > 0u; i--) {
        if ((*sc).vars[i - 1u].scopeDepth < (*sc).scopeDepth) {
            break;
        }
        if (VexStr_equals((*sc).vars[i - 1u].name, name)) {
            return &(*sc).vars[i - 1u];
        }
    }
    return nullptr;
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
    memset(&entry, 0, sizeof(VexLocalVar));
    entry.name = name;
    entry.typeName = typeName;
    entry.isSlice = isSlice;
    entry.state = VEX_LIVE_ALIVE;
    entry.isFinal = isFinal;
    entry.isAtomic = isAtomic;
    entry.isNullKnown = isNullKnown;
    entry.isNotNull = isNotNull;
    entry.liveGroupId = groupId > 0u ? groupId : VexScope_nextGroup(sc);
    entry.scopeDepth = (*sc).scopeDepth;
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

static u32 VexScope_findSelfFieldDecon(readonly VexScope *sc, VexStr field)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            return (*sc).deconSelfLines[i];
        }
    }
    return 0u;
}

static fn VexScope_markSelfFieldDecon(VexScope *sc, VexStr field, u32 line)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            (*sc).deconSelfLines[i] = line;
            return;
        }
    }
    bytes n = (*sc).deconSelfCount;
    (*sc).deconSelfFields = (VexStr*) VexCompilerArena_grow(
        (*sc).arena, (*sc).deconSelfFields,
        n * sizeof(VexStr), (n + 1u) * sizeof(VexStr));
    (*sc).deconSelfLines = (u32*) VexCompilerArena_grow(
        (*sc).arena, (*sc).deconSelfLines,
        n * sizeof(u32), (n + 1u) * sizeof(u32));
    (*sc).deconSelfFields[n] = field;
    (*sc).deconSelfLines[n] = line;
    (*sc).deconSelfCount = n + 1u;
}

static fn VexScope_clearSelfFieldDecon(VexScope *sc, VexStr field)
{
    for (bytes i = 0u; i < (*sc).deconSelfCount; i++) {
        if (VexStr_equals((*sc).deconSelfFields[i], field)) {
            (*sc).deconSelfFields[i] = (*sc).deconSelfFields[(*sc).deconSelfCount - 1u];
            (*sc).deconSelfLines[i] = (*sc).deconSelfLines[(*sc).deconSelfCount - 1u];
            (*sc).deconSelfCount = (*sc).deconSelfCount - 1u;
            return;
        }
    }
}

static readonly VexFile *VexCheck_findClass(readonly VexFile *files, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        if (VexStr_equals(files[i].className, name) ||
            (files[i].primitiveAlias.len > 0u &&
             VexStr_equals(files[i].primitiveAlias, name))) {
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
    return vex_overseer_find_method(cls, name);
}

static bool VexCheck_isVecType(VexStr name)
{
    return VexStr_equalsC(name, "vec2f") || VexStr_equalsC(name, "vec3f") ||
           VexStr_equalsC(name, "vec4f") || VexStr_equalsC(name, "vec2d") ||
           VexStr_equalsC(name, "vec3d") || VexStr_equalsC(name, "vec4d") ||
           VexStr_equalsC(name, "vec2i") || VexStr_equalsC(name, "vec3i") ||
           VexStr_equalsC(name, "vec4i") || VexStr_equalsC(name, "vec2u") ||
           VexStr_equalsC(name, "vec3u") || VexStr_equalsC(name, "vec4u");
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
           VexStr_equalsC(name, "any") || VexStr_equalsC(name, "enum") ||
           VexCheck_isVecType(name) ||
           VexStr_equalsC(name, "mat2f") || VexStr_equalsC(name, "mat3f") ||
           VexStr_equalsC(name, "mat4f") || VexStr_equalsC(name, "mat2d") ||
           VexStr_equalsC(name, "mat3d") || VexStr_equalsC(name, "mat4d");
}

static bool VexCheck_isHostOnlyPrimitive(VexStr name)
{
    return VexStr_equalsC(name, "sync") || VexStr_equalsC(name, "Sync") ||
           VexStr_equalsC(name, "future") || VexStr_equalsC(name, "Future") ||
           VexStr_equalsC(name, "lazy") || VexStr_equalsC(name, "Lazy") ||
           VexStr_equalsC(name, "probable") || VexStr_equalsC(name, "Probable") ||
           VexStr_equalsC(name, "reactive") || VexStr_equalsC(name, "Reactive") ||
           VexStr_equalsC(name, "virtual") || VexStr_equalsC(name, "Virtual") ||
           VexStr_equalsC(name, "parallel") || VexStr_equalsC(name, "Parallel") ||
           VexStr_equalsC(name, "mail") || VexStr_equalsC(name, "Mail") ||
           VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "String");
}

static bool VexCheck_isGpuLegalType(readonly VexScope *sc, VexStr name)
{
    if (name.len == 0u || VexStr_equalsC(name, "string") || VexStr_equalsC(name, "any") ||
        VexCheck_isHostOnlyPrimitive(name)) {
        return false;
    }
    if (VexCheck_isBuiltinTypeName(name)) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, name);
    if (cls && (*cls).isPrimitive) {
        return true;
    }
    return false;
}

static bool VexCheck_isScalarType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "void") || VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    if (VexCheck_isBuiltinTypeName(typeName)) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_SCALAR;
            }
        }
    }
    return false;
}

static bool VexCheck_isPrimitiveType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "void") || VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    if (VexStr_equalsC(typeName, "string") || VexCheck_isBuiltinTypeName(typeName)) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       ((*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_SCALAR ||
                        (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_PRIMITIVE);
            }
        }
    }
    return false;
}

static bool VexCheck_isHandleType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "null")) {
        return true;
    }
    if (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array") ||
        VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "string") ||
        VexCheck_isBuiltinTypeName(typeName)) {
        return false;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return false;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamBounds != nullptr &&
                       (*(*sc).currentFile).genericParamBounds[g] == VEX_GBOUND_HANDLE;
            }
        }
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls) {
        return !(*cls).isPrimitive;
    }
    return false;
}

static bool VexCheck_isBuiltinIntrinsicMethod(VexStr clsName, VexStr methName)
{
    if (VexStr_equalsC(clsName, "Console")) {
        return VexStr_equalsC(methName, "print") || VexStr_equalsC(methName, "printf") ||
               VexStr_equalsC(methName, "write") || VexStr_equalsC(methName, "error") ||
               VexStr_equalsC(methName, "warn") || VexStr_equalsC(methName, "throw") ||
               VexStr_equalsC(methName, "flush") || VexStr_equalsC(methName, "readLine");
    }
    if (VexStr_equalsC(clsName, "Object")) {
        return VexStr_equalsC(methName, "size") || VexStr_equalsC(methName, "align") ||
               VexStr_equalsC(methName, "typeName") || VexStr_equalsC(methName, "address");
    }
    if (VexStr_equalsC(clsName, "Function")) {
        return VexStr_equalsC(methName, "getName") || VexStr_equalsC(methName, "getFullName") ||
               VexStr_equalsC(methName, "isDiscrete") || VexStr_equalsC(methName, "isHotcode") ||
               VexStr_equalsC(methName, "isIntrinsic") || VexStr_equalsC(methName, "address");
    }
    if (VexStr_equalsC(clsName, "System")) {
        return VexStr_equalsC(methName, "exit") || VexStr_equalsC(methName, "args") ||
               VexStr_equalsC(methName, "env") || VexStr_equalsC(methName, "osName") ||
               VexStr_equalsC(methName, "arch") || VexStr_equalsC(methName, "timeMillis") ||
               VexStr_equalsC(methName, "timeNanos") || VexStr_equalsC(methName, "sleepMillis") ||
               VexStr_equalsC(methName, "lineSeparator");
    }
    if (VexStr_equalsC(clsName, "Class")) {
        return VexStr_equalsC(methName, "of") || VexStr_equalsC(methName, "equals") ||
               VexStr_equalsC(methName, "name") || VexStr_equalsC(methName, "fullName");
    }
    if (VexStr_equalsC(clsName, "Array")) {
        return VexStr_equalsC(methName, "length") || VexStr_equalsC(methName, "copy") ||
               VexStr_equalsC(methName, "filter") || VexStr_equalsC(methName, "forEach") ||
               VexStr_equalsC(methName, "any") || VexStr_equalsC(methName, "all") ||
               VexStr_equalsC(methName, "count") || VexStr_equalsC(methName, "get") ||
               VexStr_equalsC(methName, "set");
    }
    if (VexStr_equalsC(clsName, "String")) {
        return VexStr_equalsC(methName, "length") || VexStr_equalsC(methName, "parse") ||
               VexStr_equalsC(methName, "equals") || VexStr_equalsC(methName, "concat") ||
               VexStr_equalsC(methName, "contains") || VexStr_equalsC(methName, "startsWith") ||
               VexStr_equalsC(methName, "endsWith") || VexStr_equalsC(methName, "slice");
    }
    if (VexStr_equalsC(clsName, "UTF8")) {
        return VexStr_equalsC(methName, "fromString") || VexStr_equalsC(methName, "toString") ||
               VexStr_equalsC(methName, "length");
    }
    if (VexStr_equalsC(clsName, "Range")) {
        return VexStr_equalsC(methName, "of");
    }
    if (VexStr_equalsC(clsName, "F16") || VexStr_equalsC(clsName, "F32") || VexStr_equalsC(clsName, "F64")) {
        return VexStr_equalsC(methName, "toBits") || VexStr_equalsC(methName, "fromBits");
    }
    if (VexStr_equalsC(clsName, "ObjC")) {
        return VexStr_equalsC(methName, "getClass") || VexStr_equalsC(methName, "sel") ||
               VexStr_equalsC(methName, "nsString") || VexStr_equalsC(methName, "poolPush") ||
               VexStr_equalsC(methName, "poolPop") || VexStr_equalsC(methName, "retain") ||
               VexStr_equalsC(methName, "release") || VexStr_equalsC(methName, "defaultMetalDevice") ||
               VexStr_equalsC(methName, "send0") || VexStr_equalsC(methName, "send1") ||
               VexStr_equalsC(methName, "send2") || VexStr_equalsC(methName, "send3") ||
               VexStr_equalsC(methName, "send4") || VexStr_equalsC(methName, "sendBool0") ||
               VexStr_equalsC(methName, "sendBool1") || VexStr_equalsC(methName, "sendF64") ||
               VexStr_equalsC(methName, "sendSetF64") || VexStr_equalsC(methName, "sendRect") ||
               VexStr_equalsC(methName, "sendSetSize") || VexStr_equalsC(methName, "sendInitRect") ||
               VexStr_equalsC(methName, "sendClearColor");
    }
    return false;
}

static bool VexCheck_isBuiltinIntrinsicClassName(VexStr name)
{
    return VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Function") || VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Class") || VexStr_equalsC(name, "Array") ||
           VexStr_equalsC(name, "String") || VexStr_equalsC(name, "UTF8") ||
           VexStr_equalsC(name, "Range") || VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Math") ||
           VexStr_equalsC(name, "Memory") || VexStr_equalsC(name, "F16") ||
           VexStr_equalsC(name, "F32") || VexStr_equalsC(name, "F64") ||
           VexStr_equalsC(name, "ObjC");
}

static bool VexCheck_stmtsReachMethod(readonly VexFile *files, bytes fileCount,
                                      readonly VexFile *curCls,
                                      VexStmt *readonly *stmts, bytes stmtCount,
                                      readonly VexMethod *target,
                                      readonly VexMethod **visited, bytes *visitCount);

static bool VexCheck_exprReachesMethod(readonly VexFile *files, bytes fileCount,
                                       readonly VexFile *curCls,
                                       readonly VexExpr *e,
                                       readonly VexMethod *target,
                                       readonly VexMethod **visited, bytes *visitCount)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL: {
            readonly VexExpr *cal = (*e).as.call.callee;
            readonly VexFile *calleeCls = nullptr;
            VexStr mname;
            memset(&mname, 0, sizeof(VexStr));
            if (cal && (*cal).kind == VEX_EXPR_IDENT) {
                calleeCls = curCls;
                mname = (*cal).as.lit;
            } else if (cal && (*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                       (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                calleeCls = VexCheck_findClass(files, fileCount, (*(*cal).as.member.object).as.lit);
                mname = (*cal).as.member.field;
            }
            if (calleeCls && mname.len > 0u) {
                for (bytes mi = 0u; mi < (*calleeCls).methodCount; mi++) {
                    readonly VexMethod *cm = &(*calleeCls).methods[mi];
                    if (!(*cm).isConstruct && !(*cm).isDeconstruct && VexStr_equals((*cm).name, mname)) {
                        if (cm == target) {
                            return true;
                        }
                        bool seen = false;
                        for (bytes vi = 0u; vi < *visitCount; vi++) {
                            if (visited[vi] == cm) {
                                seen = true;
                                break;
                            }
                        }
                        if (!seen && *visitCount < 64u) {
                            visited[*visitCount] = cm;
                            *visitCount = *visitCount + 1u;
                            if (VexCheck_stmtsReachMethod(files, fileCount, calleeCls, (*cm).body, (*cm).bodyCount,
                                                          target, visited, visitCount)) {
                                return true;
                            }
                        }
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.call.args[i], target, visited, visitCount)) {
                    return true;
                }
            }
            return false;
        }
        case VEX_EXPR_BINARY:
            return VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.binary.left, target, visited, visitCount) ||
                   VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.binary.right, target, visited, visitCount);
        case VEX_EXPR_UNARY:
            return VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.unary.operand, target, visited, visitCount);
        case VEX_EXPR_CAST:
            return VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.cast.operand, target, visited, visitCount);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.ternary.cond, target, visited, visitCount) ||
                   VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.ternary.thenExpr, target, visited, visitCount) ||
                   VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.ternary.elseExpr, target, visited, visitCount);
        case VEX_EXPR_INDEX:
            return VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.index.object, target, visited, visitCount) ||
                   VexCheck_exprReachesMethod(files, fileCount, curCls, (*e).as.index.index, target, visited, visitCount);
        default:
            return false;
    }
}

static bool VexCheck_stmtsReachMethod(readonly VexFile *files, bytes fileCount,
                                      readonly VexFile *curCls,
                                      VexStmt *readonly *stmts, bytes stmtCount,
                                      readonly VexMethod *target,
                                      readonly VexMethod **visited, bytes *visitCount)
{
    for (bytes i = 0u; i < stmtCount; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.varDecl.init, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.assign.target, target, visited, visitCount) ||
                    VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.assign.value, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.exprStmt.expr, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.ret.value, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.ifStmt.cond, target, visited, visitCount) ||
                    VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, target, visited, visitCount) ||
                    VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.whileStmt.cond, target, visited, visitCount) ||
                    VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.forIn.body, (*s).as.forIn.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.forC.cond, target, visited, visitCount) ||
                    VexCheck_exprReachesMethod(files, fileCount, curCls, (*s).as.forC.step, target, visited, visitCount) ||
                    VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.forC.body, (*s).as.forC.bodyCount, target, visited, visitCount)) {
                    return true;
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsReachMethod(files, fileCount, curCls, (*s).as.block.stmts, (*s).as.block.count, target, visited, visitCount)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_isClassGenericParam(readonly VexFile *cls, VexStr name)
{
    if (!cls || name.len == 0u) {
        return false;
    }
    for (bytes g = 0u; g < (*cls).genericParamCount; g++) {
        if (VexStr_equals((*cls).genericParams[g], name)) {
            return true;
        }
    }
    return false;
}

static bool VexCheck_isSubclassOf(readonly VexScope *sc, VexStr subName, VexStr baseName)
{
    if (!sc) {
        return false;
    }
    return vex_overseer_is_subclass_of((*sc).overseer, subName, baseName);
}

static bool VexCheck_classHasExternFn(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return false;
    }
    for (bytes b = 0u; b < (*cls).externCount; b++) {
        for (bytes f = 0u; f < (*cls).externs[b].fnCount; f++) {
            if (VexStr_equals((*cls).externs[b].fns[f].name, name)) {
                return true;
            }
        }
    }
    return false;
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
    if (!sc) {
        return nullptr;
    }
    return vex_overseer_find_field((*sc).overseer, cls, name, nullptr);
}

static bool VexCheck_isClassTypeName(VexScope *sc, VexStr typeName)
{
    if (typeName.len == 0u ||
        VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "Class")) {
        return false;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    return cls && !(*cls).isPrimitive && ((*cls).hasStruct || (*cls).isAbstract);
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

typedef struct VexInferredType {
    VexStr name;
    bool   isSlice;
    bool   isLiteral;
    bool   isKnown;
} VexInferredType;

static VexInferredType VexCheck_inferType(VexScope *sc, readonly VexExpr *e);
static bool VexCheck_typesCompatible(readonly VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src);
static bool VexCheck_isPrimWrapperType(readonly VexScope *sc, VexStr ty);

static bool VexCheck_isAtomicSlot(VexScope *sc, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
        if (v && (*v).isAtomic) {
            return true;
        }
        if ((*sc).currentFile) {
            for (bytes i = 0u; i < (*(*sc).currentFile).modVarCount; i++) {
                if (VexStr_equals((*(*sc).currentFile).modVars[i].name, (*e).as.lit) &&
                    (*(*sc).currentFile).modVars[i].isAtomic) {
                    return true;
                }
            }
        }
    }
    if ((*e).kind == VEX_EXPR_MEMBER && (*e).as.member.object) {
        readonly VexExpr *obj = (*e).as.member.object;
        readonly VexFile *cls = nullptr;
        if ((*obj).kind == VEX_EXPR_SELF) {
            cls = (*sc).currentFile;
        } else {
            VexInferredType ot = VexCheck_inferType(sc, obj);
            if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
            }
        }
        if (cls) {
            readonly VexField *fld = VexCheck_findField(sc, cls, (*e).as.member.field);
            if (fld && (*fld).isAtomic) {
                return true;
            }
        }
    }
    return false;
}

static fn VexCheck_checkFinalMemberMutation(VexScope *sc, readonly VexExpr *e, u32 line, u32 col)
{
    if (!e || (*e).kind != VEX_EXPR_MEMBER || !(*e).as.member.object) {
        return;
    }
    readonly VexExpr *obj = (*e).as.member.object;
    VexStr fName = (*e).as.member.field;
    if ((*obj).kind == VEX_EXPR_SELF) {
        if ((*sc).currentFile && (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
            readonly VexField *fld = VexCheck_findField(sc, (*sc).currentFile, fName);
            if (fld && (*fld).isFinal) {
                vex_err_final_cannot_mutate_final_field_outside((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(fName.data, (bytes)((i32) fName.len)));
                (*sc).hadError = true;
            }
        }
        return;
    }
    VexInferredType ot = VexCheck_inferType(sc, obj);
    if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
        readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
        if (cls) {
            readonly VexField *fld = VexCheck_findField(sc, cls, fName);
            if (fld && (*fld).isFinal) {
                vex_err_final_cannot_mutate_final_field((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(fName.data, (bytes)((i32) fName.len)));
                (*sc).hadError = true;
            }
        }
    }
}

static bool VexCheck_exprIsAtomic(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_CAST && (*e).as.cast.isAtomicCast) {
        return true;
    }
    return false;
}

static bool VexCheck_isMatType(VexStr name)
{
    return VexStr_equalsC(name, "mat2f") || VexStr_equalsC(name, "mat3f") ||
           VexStr_equalsC(name, "mat4f") || VexStr_equalsC(name, "mat2d") ||
           VexStr_equalsC(name, "mat3d") || VexStr_equalsC(name, "mat4d");
}

static bool VexCheck_isNumericType(VexStr ty)
{
    return VexCheck_isIntType(ty) || VexCheck_isFloatType(ty) ||
           VexStr_equalsC(ty, "int_lit") || VexStr_equalsC(ty, "float_lit") ||
           VexStr_equalsC(ty, "utf8");
}

static bool VexCheck_isScalarAtomicType(VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    return VexCheck_isIntType(ty) || VexCheck_isFloatType(ty) ||
           VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "utf8");
}

static u32 VexCheck_intBitWidth(VexStr ty)
{
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "utf8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "u64") || VexStr_equalsC(ty, "bytes")) {
        return 64u;
    }
    if (VexStr_equalsC(ty, "i128") || VexStr_equalsC(ty, "u128")) {
        return 128u;
    }
    return 0u;
}

static bool VexCheck_evalConstInt(readonly VexExpr *e, i64 *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        char buf[128];
        bytes p = 0u;
        for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
            char c = (*e).as.lit.data[i];
            if (c != '_') {
                buf[p] = c;
                p = p + 1u;
            }
        }
        buf[p] = '\0';
        if (p == 0u) {
            return false;
        }
        if (p > 2u && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
            i64 acc = 0;
            for (bytes i = 2u; i < p; i++) {
                acc = (acc << 1) | (buf[i] == '1' ? 1 : 0);
            }
            *outVal = acc;
            return true;
        }
        char *endp = nullptr;
        long long v = strtoll(buf, &endp, 0);
        if (endp == buf) {
            return false;
        }
        *outVal = (i64) v;
        return true;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        i64 inner = 0;
        if (VexCheck_evalConstInt((*e).as.unary.operand, &inner)) {
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                if (inner == (-9223372036854775807LL - 1LL)) {
                    return false;
                }
                *outVal = -inner;
                return true;
            }
            if ((*e).as.unary.op == VEX_TOK_PLUS) {
                *outVal = inner;
                return true;
            }
            if ((*e).as.unary.op == VEX_TOK_TILDE) {
                *outVal = (i64) (~(u64) inner);
                return true;
            }
        }
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        i64 lv = 0;
        i64 rv = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &lv) &&
            VexCheck_evalConstInt((*e).as.binary.right, &rv)) {
            switch ((*e).as.binary.op) {
                case VEX_TOK_PLUS:
                    *outVal = (i64) ((u64) lv + (u64) rv);
                    return true;
                case VEX_TOK_MINUS:
                    *outVal = (i64) ((u64) lv - (u64) rv);
                    return true;
                case VEX_TOK_STAR:
                    *outVal = (i64) ((u64) lv * (u64) rv);
                    return true;
                case VEX_TOK_SLASH:
                    if (rv == 0 || (lv == (-9223372036854775807LL - 1LL) && rv == -1)) {
                        return false;
                    }
                    *outVal = lv / rv;
                    return true;
                case VEX_TOK_PERCENT:
                    if (rv == 0 || (lv == (-9223372036854775807LL - 1LL) && rv == -1)) {
                        return false;
                    }
                    *outVal = lv % rv;
                    return true;
                case VEX_TOK_AMP:
                    *outVal = (i64) ((u64) lv & (u64) rv);
                    return true;
                case VEX_TOK_PIPE:
                    *outVal = (i64) ((u64) lv | (u64) rv);
                    return true;
                case VEX_TOK_CARET:
                    *outVal = (i64) ((u64) lv ^ (u64) rv);
                    return true;
                case VEX_TOK_SHL:
                    if (rv < 0 || rv >= 64) {
                        return false;
                    }
                    *outVal = (i64) ((u64) lv << (u64) rv);
                    return true;
                case VEX_TOK_SHR:
                    if (rv < 0 || rv >= 64) {
                        return false;
                    }
                    *outVal = lv >> rv;
                    return true;
                default:
                    break;
            }
        }
    }
    return false;
}

static bool VexCheck_evalConstIntUnwrap(readonly VexExpr *e, i64 *outVal)
{
    while (e && (*e).kind == VEX_EXPR_CAST &&
           !(*e).as.cast.isDiscard && !(*e).as.cast.isSlice && !(*e).as.cast.isAtomicCast) {
        e = (*e).as.cast.operand;
    }
    return VexCheck_evalConstInt(e, outVal);
}

static bool VexCheck_evalConstIntWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                           bytes initCount, i64 *outVal);

static bool VexCheck_evalConstFloatZero(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_MINUS) {
        return VexCheck_evalConstFloatZero((*e).as.unary.operand);
    }
    if ((*e).kind != VEX_EXPR_FLOAT) {
        return false;
    }
    char buf[128];
    bytes p = 0u;
    for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
        char c = (*e).as.lit.data[i];
        if (c != '_' && c != 'f' && c != 'F' && c != 'd' && c != 'D') {
            buf[p] = c;
            p = p + 1u;
        }
    }
    buf[p] = '\0';
    if (p == 0u) {
        return false;
    }
    char *endp = nullptr;
    f64 v = strtod(buf, &endp);
    return endp != buf && v == 0.0;
}

static fn VexCheck_checkFloatLitInf(VexScope *sc, VexStr dstTy, bool dstSlice,
                                    readonly VexExpr *e, u32 line, u32 col)
{
    if (dstSlice) {
        return;
    }
    if (dstTy.len > 0u && VexCheck_isFloatType(dstTy)) {
        i64 intVal = 0;
        if (VexCheck_evalConstInt(e, &intVal)) {
            if (VexStr_equalsC(dstTy, "f32") && (intVal > 16777216LL || intVal < -16777216LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            } else if (VexStr_equalsC(dstTy, "f64") && (intVal > 9007199254740992LL || intVal < -9007199254740992LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly_file_line_col((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            } else if (VexStr_equalsC(dstTy, "f16") && (intVal > 2048LL || intVal < -2048LL)) {
                vex_warn_w_num_003_integer_literal_cannot_represented_exactly_2((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) intVal));
            }
            return;
        }
    }
    while (e && (*e).kind == VEX_EXPR_UNARY &&
           ((*e).as.unary.op == VEX_TOK_MINUS || (*e).as.unary.op == VEX_TOK_PLUS)) {
        e = (*e).as.unary.operand;
    }
    if (!e || (*e).kind != VEX_EXPR_FLOAT) {
        return;
    }
    char buf[128];
    bytes p = 0u;
    bool hasFSuffix = false;
    for (bytes i = 0u; i < (*e).as.lit.len && p + 1u < sizeof(buf); i++) {
        char c = (*e).as.lit.data[i];
        if (c == '_') {
            continue;
        }
        if (c == 'f' || c == 'F') {
            hasFSuffix = true;
            continue;
        }
        if (c == 'd' || c == 'D') {
            continue;
        }
        buf[p] = c;
        p = p + 1u;
    }
    buf[p] = '\0';
    if (p == 0u) {
        return;
    }
    char *endp = nullptr;
    f64 v = strtod(buf, &endp);
    if (endp == buf) {
        return;
    }
    if (dstTy.len == 0u) {
        if (isinf(v)) {
            vex_err_float_inf_floating_point_literal_overflows_f64((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        } else if (hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            vex_err_float_inf_floating_point_literal_overflows_f32((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        }
        return;
    }
    if (!isinf(v)) {
        if (VexStr_equalsC(dstTy, "f32") && !hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            vex_err_float_inf_floating_point_literal_overflows_f32((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        } else if (VexStr_equalsC(dstTy, "f16") && fabs(v) > 65504.0) {
            vex_err_float_inf_floating_point_literal_overflows_f16((*sc).filename, (u32)(line), (u32)(col));
            (*sc).hadError = true;
        }
    }
}

static bool VexCheck_isEnumType(readonly VexScope *sc, VexStr ty)
{
    if (ty.len == 0u) {
        return false;
    }
    if (VexStr_equalsC(ty, "enum")) {
        return true;
    }
    return sc && VexCheck_findEnum((*sc).files, (*sc).fileCount, ty) != nullptr;
}

static readonly VexModuleVar *VexCheck_findModVar(readonly VexFile *cls, VexStr name)
{
    return vex_overseer_find_mod_var(cls, name);
}

static readonly VexMethod *VexCheck_findMethodAncestors(readonly VexFile *files, bytes fileCount,
                                                        readonly VexFile *cls, VexStr name)
{
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        readonly VexMethod *m = VexCheck_findMethod(cur, name);
        if (m) {
            return m;
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = VexCheck_findClass(files, fileCount, (*cur).parentName);
    }
    return nullptr;
}

static bool VexCheck_isDeclaredIdent(VexScope *sc, VexStr name)
{
    if (name.len == 0u) {
        return true;
    }
    if (VexScope_find(sc, name) != nullptr) {
        return true;
    }
    if (VexCheck_isBuiltinTypeName(name)) {
        return true;
    }
    if (VexStr_equalsC(name, "context") || VexStr_equalsC(name, "construct") ||
        VexStr_equalsC(name, "String") || VexStr_equalsC(name, "Array") ||
        VexStr_equalsC(name, "Console") || VexStr_equalsC(name, "System") ||
        VexStr_equalsC(name, "Object") || VexStr_equalsC(name, "Class") ||
        VexStr_equalsC(name, "Function") || VexStr_equalsC(name, "Range") ||
        VexStr_equalsC(name, "UTF8") || VexStr_equalsC(name, "File") ||
        VexStr_equalsC(name, "Annotation") || VexStr_equalsC(name, "Enum") ||
        VexStr_equalsC(name, "Math") || VexStr_equalsC(name, "Arena") ||
        VexStr_equalsC(name, "Memory") || VexStr_equalsC(name, "ObjC")) {
        return true;
    }
    if (VexCheck_findClass((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, name) != nullptr) {
        return true;
    }
    if ((*sc).currentFile) {
        if (VexCheck_findModVar((*sc).currentFile, name) != nullptr) {
            return true;
        }
        if (VexCheck_isClassGenericParam((*sc).currentFile, name)) {
            return true;
        }
        if (VexCheck_classHasExternFn((*sc).currentFile, name)) {
            return true;
        }
        if (VexCheck_findMethodAncestors((*sc).files, (*sc).fileCount, (*sc).currentFile, name) != nullptr) {
            return true;
        }
        for (bytes imp = 0u; imp < (*(*sc).currentFile).importCount; imp++) {
            if (VexStr_equals((*(*sc).currentFile).imports[imp].className, name)) {
                return true;
            }
        }
        if ((*(*sc).currentFile).externCount > 0u) {
            return true;
        }
    }
    return false;
}

static readonly VexMethod *VexCheck_findMethodOverloadEx(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                         VexExpr *readonly *args, bytes argCount,
                                                         bool *outAmbiguous)
{
    if (outAmbiguous) {
        *outAmbiguous = false;
    }
    if (!cls) {
        return nullptr;
    }
    readonly VexMethod *first = nullptr;
    bytes matchCount = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            if (!first) {
                first = m;
            }
            matchCount = matchCount + 1u;
        }
    }
    if (matchCount <= 1u) {
        return first;
    }
    readonly VexMethod *best = first;
    i32 bestScore = -100000;
    bytes bestCount = 0u;
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct || (*m).isDeconstruct || !VexStr_equals((*m).name, name)) {
            continue;
        }
        i32 score = 0;
        if ((*m).paramCount == argCount) {
            score = score + 20;
        } else if ((*m).isVariadic && (*m).paramCount > 0u && argCount + 1u >= (*m).paramCount) {
            score = score + 10;
        } else {
            score = score - 50;
        }
        bytes cmpN = argCount < (*m).paramCount ? argCount : (*m).paramCount;
        for (bytes a = 0u; a < cmpN; a++) {
            if ((*m).params[a].isVariadic) {
                break;
            }
            VexInferredType at = VexCheck_inferType(sc, args[a]);
            if (at.isKnown) {
                if (VexStr_equals((*m).params[a].typeName, at.name) && (*m).params[a].isSlice == at.isSlice) {
                    score = score + 10;
                } else if (VexCheck_typesCompatible(sc, (*m).params[a].typeName, (*m).params[a].isSlice, at)) {
                    score = score + 4;
                } else {
                    score = score - 20;
                }
            }
        }
        if (score > bestScore) {
            bestScore = score;
            best = m;
            bestCount = 1u;
        } else if (score == bestScore) {
            bestCount = bestCount + 1u;
        }
    }
    if (outAmbiguous && bestCount > 1u && bestScore >= 0) {
        *outAmbiguous = true;
    }
    return best;
}

static readonly VexMethod *VexCheck_findMethodOverload(VexScope *sc, readonly VexFile *cls, VexStr name,
                                                       VexExpr *readonly *args, bytes argCount)
{
    return VexCheck_findMethodOverloadEx(sc, cls, name, args, argCount, nullptr);
}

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
        case VEX_EXPR_FLOAT: {
            if ((*e).as.lit.len > 0u) {
                char suf = (*e).as.lit.data[(*e).as.lit.len - 1u];
                if (suf == 'f' || suf == 'F') {
                    t.name = VexStr_fromC("f32");
                } else if (suf == 'd' || suf == 'D') {
                    t.name = VexStr_fromC("f64");
                } else {
                    t.name = VexStr_fromC("float_lit");
                }
            } else {
                t.name = VexStr_fromC("float_lit");
            }
            t.isLiteral = true;
            t.isKnown = true;
            return t;
        }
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
        case VEX_EXPR_SELF:
            if ((*sc).currentFile && (*(*sc).currentFile).className.len > 0u) {
                t.name = (*(*sc).currentFile).className;
                t.isKnown = true;
            }
            return t;
        case VEX_EXPR_INDEX:
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit)) {
                t.name = (*(*e).as.index.object).as.lit;
                t.isSlice = true;
                t.isKnown = true;
                return t;
            }
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.index.object).as.member.field, "col")) {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                if (ot.isKnown) {
                    t.name = ot.name;
                    t.isSlice = false;
                    t.isKnown = true;
                }
                return t;
            }
            {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                if (ot.isKnown && ot.isSlice) {
                    t.name = ot.name;
                    t.isSlice = false;
                    t.isKnown = true;
                } else if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                    t.name = VexStr_fromC("utf8");
                    t.isSlice = false;
                    t.isKnown = true;
                }
            }
            return t;
        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                t.name = (*v).typeName;
                t.isSlice = (*v).isSlice;
                t.isKnown = (*v).typeName.len > 0u;
                return t;
            }
            if ((*sc).currentFile) {
                readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*e).as.lit);
                if (mv && (*mv).typeName.len > 0u) {
                    t.name = (*mv).typeName;
                    t.isSlice = (*mv).isSlice;
                    t.isKnown = true;
                }
            }
            return t;
        }
        case VEX_EXPR_MEMBER: {
            readonly VexExpr *obj = (*e).as.member.object;
            VexStr fld = (*e).as.member.field;
            if (obj && (*obj).kind == VEX_EXPR_IDENT) {
                if (VexStr_equalsC((*obj).as.lit, "File") &&
                    (VexStr_equalsC(fld, "separator") || VexStr_equalsC(fld, "pathSeparator"))) {
                    t.name = VexStr_fromC("utf8");
                    t.isSlice = true;
                    t.isKnown = true;
                    return t;
                }
                if (VexStr_equalsC((*obj).as.lit, "System") && VexStr_equalsC(fld, "lineSeparator")) {
                    t.name = VexStr_fromC("string");
                    t.isKnown = true;
                    return t;
                }
                readonly VexEnumDecl *ed = VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.lit);
                if (ed) {
                    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
                        if (VexStr_equals((*ed).variants[vi], fld)) {
                            t.name = (*ed).name;
                            t.isKnown = true;
                            return t;
                        }
                    }
                }
                readonly VexFile *mcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                if (mcls) {
                    readonly VexModuleVar *mv = VexCheck_findModVar(mcls, fld);
                    if (mv && (*mv).typeName.len > 0u) {
                        t.name = (*mv).typeName;
                        t.isSlice = (*mv).isSlice;
                        t.isKnown = true;
                        return t;
                    }
                }
                VexLocalVar *v = VexScope_find(sc, (*obj).as.lit);
                if (v) {
                    if (VexStr_equalsC(fld, "len") &&
                        ((*v).isSlice || VexStr_equalsC((*v).typeName, "string"))) {
                        t.name = VexStr_fromC("bytes");
                        t.isKnown = true;
                        return t;
                    }
                    if (!(*v).isSlice && (*v).typeName.len > 0u) {
                        readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                        if (vcls) {
                            readonly VexField *vf = VexCheck_findField(sc, vcls, fld);
                            if (vf && (*vf).typeName.len > 0u && !VexCheck_isClassGenericParam(vcls, (*vf).typeName)) {
                                t.name = (*vf).typeName;
                                t.isSlice = (*vf).isSlice;
                                t.isKnown = true;
                                return t;
                            }
                        }
                    }
                }
            }
            if (VexStr_equalsC(fld, "len")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && (ot.isSlice || VexStr_equalsC(ot.name, "string"))) {
                    t.name = VexStr_fromC("bytes");
                    t.isKnown = true;
                    return t;
                }
            }
            if (VexStr_equalsC(fld, "col")) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown) {
                    if (VexStr_equalsC(ot.name, "mat4f")) { t.name = VexStr_fromC("vec4f"); t.isKnown = true; return t; }
                    if (VexStr_equalsC(ot.name, "mat3f")) { t.name = VexStr_fromC("vec3f"); t.isKnown = true; return t; }
                    if (VexStr_equalsC(ot.name, "mat2f")) { t.name = VexStr_fromC("vec2f"); t.isKnown = true; return t; }
                    if (VexStr_equalsC(ot.name, "mat4d")) { t.name = VexStr_fromC("vec4d"); t.isKnown = true; return t; }
                    if (VexStr_equalsC(ot.name, "mat3d")) { t.name = VexStr_fromC("vec3d"); t.isKnown = true; return t; }
                    if (VexStr_equalsC(ot.name, "mat2d")) { t.name = VexStr_fromC("vec2d"); t.isKnown = true; return t; }
                }
            }
            if (obj && (*obj).kind == VEX_EXPR_SELF && (*sc).currentFile) {
                readonly VexField *f = VexCheck_findField(sc, (*sc).currentFile, fld);
                if (f && (*f).typeName.len > 0u && !VexCheck_isClassGenericParam((*sc).currentFile, (*f).typeName)) {
                    t.name = (*f).typeName;
                    t.isSlice = (*f).isSlice;
                    t.isKnown = true;
                    return t;
                }
            }
            if (obj && (*obj).kind != VEX_EXPR_SELF && (*obj).kind != VEX_EXPR_IDENT) {
                VexInferredType ot = VexCheck_inferType(sc, obj);
                if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                    readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
                    if (vcls) {
                        readonly VexField *vf = VexCheck_findField(sc, vcls, fld);
                        if (vf && (*vf).typeName.len > 0u && !VexCheck_isClassGenericParam(vcls, (*vf).typeName)) {
                            t.name = (*vf).typeName;
                            t.isSlice = (*vf).isSlice;
                            t.isKnown = true;
                            return t;
                        }
                    }
                }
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
            } else if ((*e).as.cast.isAtomicCast) {
                return VexCheck_inferType(sc, (*e).as.cast.operand);
            }
            return t;
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_BANG) {
                t.name = VexStr_fromC("bool");
                t.isKnown = true;
                return t;
            }
            return VexCheck_inferType(sc, (*e).as.unary.operand);
        case VEX_EXPR_POSTFIX:
            return VexCheck_inferType(sc, (*e).as.postfix.operand);
        case VEX_EXPR_TERNARY: {
            VexInferredType tt = VexCheck_inferType(sc, (*e).as.ternary.thenExpr);
            if (tt.isKnown && !VexStr_equalsC(tt.name, "null")) {
                return tt;
            }
            return VexCheck_inferType(sc, (*e).as.ternary.elseExpr);
        }
        case VEX_EXPR_VIEW_LIT: {
            t.isSlice = true;
            t.isKnown = true;
            if ((*e).as.viewLit.itemCount == 0u) {
                t.name = VexStr_fromC("any");
                return t;
            }
            VexStr elemTy;
            memset(&elemTy, 0, sizeof(elemTy));
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexInferredType it = VexCheck_inferType(sc, (*e).as.viewLit.items[i]);
                if (!it.isKnown || it.isSlice || VexStr_equalsC(it.name, "any")) {
                    elemTy = VexStr_fromC("any");
                    break;
                }
                if (elemTy.len == 0u) {
                    elemTy = it.name;
                } else if (!VexStr_equals(elemTy, it.name)) {
                    if (VexStr_equalsC(elemTy, "int_lit") && VexCheck_isIntType(it.name)) {
                        elemTy = it.name;
                    } else if (VexStr_equalsC(it.name, "int_lit") && VexCheck_isIntType(elemTy)) {
                    } else if (VexStr_equalsC(elemTy, "float_lit") && VexCheck_isFloatType(it.name)) {
                        elemTy = it.name;
                    } else if (VexStr_equalsC(it.name, "float_lit") && VexCheck_isFloatType(elemTy)) {
                    } else {
                        elemTy = VexStr_fromC("any");
                        break;
                    }
                }
            }
            t.name = elemTy.len > 0u ? elemTy : VexStr_fromC("any");
            return t;
        }
        case VEX_EXPR_BINARY: {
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
            VexInferredType lt = VexCheck_inferType(sc, (*e).as.binary.left);
            VexInferredType rt = VexCheck_inferType(sc, (*e).as.binary.right);
            if (lt.isLiteral && rt.isKnown && !rt.isLiteral) {
                return rt;
            }
            return lt;
        }
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr cal = (*(*e).as.call.callee).as.lit;
                VexLocalVar *fnVar = VexScope_find(sc, cal);
                if (fnVar && (*fnVar).isFnVar) {
                    if ((*fnVar).fnReturnType.len > 0u) {
                        t.name = (*fnVar).fnReturnType;
                        t.isKnown = true;
                    }
                    return t;
                }
                if (VexStr_equalsC(cal, "String") && (*e).as.call.argCount == 1u) {
                    t.name = VexStr_fromC("string");
                    t.isKnown = true;
                    return t;
                }
                if (VexCheck_isVecType(cal)) {
                    t.name = cal;
                    t.isKnown = true;
                    return t;
                }
                readonly VexFile *ctorCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                if (ctorCls && ((*ctorCls).hasStruct || (*ctorCls).isPrimitive)) {
                    t.name = (*ctorCls).className;
                    t.isKnown = true;
                    return t;
                }
                if ((*sc).currentFile && !VexCheck_classHasExternFn((*sc).currentFile, cal)) {
                    readonly VexMethod *sm = VexCheck_findMethodOverload(sc, (*sc).currentFile, cal,
                                                                         (*e).as.call.args, (*e).as.call.argCount);
                    if (sm && (*sm).returnType.len > 0u &&
                        !VexCheck_isClassGenericParam((*sc).currentFile, (*sm).returnType)) {
                        t.name = (*sm).returnType;
                        t.isSlice = (*sm).returnIsSlice;
                        t.isKnown = true;
                        return t;
                    }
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
                    if ((VexStr_equalsC((*obj).as.lit, "Console") && VexStr_equalsC(mname, "readLine")) ||
                        (VexStr_equalsC((*obj).as.lit, "System") &&
                         (VexStr_equalsC(mname, "osName") || VexStr_equalsC(mname, "arch") || VexStr_equalsC(mname, "env"))) ||
                        (VexStr_equalsC((*obj).as.lit, "Object") && VexStr_equalsC(mname, "typeName")) ||
                        (VexStr_equalsC((*obj).as.lit, "Class") && VexStr_equalsC(mname, "name")) ||
                        (VexStr_equalsC((*obj).as.lit, "UTF8") && VexStr_equalsC(mname, "toString"))) {
                        t.name = VexStr_fromC("string");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "UTF8") && VexStr_equalsC(mname, "fromString")) {
                        t.name = VexStr_fromC("utf8");
                        t.isSlice = true;
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") && (*e).as.call.argCount >= 1u &&
                        (VexStr_equalsC(mname, "copy") || VexStr_equalsC(mname, "filter"))) {
                        return VexCheck_inferType(sc, (*e).as.call.args[0]);
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") &&
                        (VexStr_equalsC(mname, "any") || VexStr_equalsC(mname, "all"))) {
                        t.name = VexStr_fromC("bool");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "Array") && VexStr_equalsC(mname, "count")) {
                        t.name = VexStr_fromC("bytes");
                        t.isKnown = true;
                        return t;
                    }
                    if (VexStr_equalsC((*obj).as.lit, "ObjC")) {
                        if (VexStr_equalsC(mname, "sendBool0") || VexStr_equalsC(mname, "sendBool1")) {
                            t.name = VexStr_fromC("bool");
                        } else if (VexStr_equalsC(mname, "sendF64")) {
                            t.name = VexStr_fromC("f64");
                        } else if (VexStr_equalsC(mname, "sendRect")) {
                            t.name = VexStr_fromC("vec4d");
                        } else if (VexStr_equalsC(mname, "poolPop") || VexStr_equalsC(mname, "release") ||
                                   VexStr_equalsC(mname, "sendSetF64") || VexStr_equalsC(mname, "sendSetSize") ||
                                   VexStr_equalsC(mname, "sendClearColor")) {
                            t.name = VexStr_fromC("fn");
                        } else {
                            t.name = VexStr_fromC("u64");
                        }
                        t.isKnown = true;
                        return t;
                    }
                    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
                    if (cls) {
                        readonly VexMethod *m = VexCheck_findMethodOverload(sc, cls, mname,
                                                                            (*e).as.call.args, (*e).as.call.argCount);
                        if (m && (*m).returnType.len > 0u) {
                            bool isGenParam = false;
                            for (bytes gp = 0u; gp < (*cls).genericParamCount; gp++) {
                                if (VexStr_equals((*cls).genericParams[gp], (*m).returnType)) {
                                    isGenParam = true;
                                    break;
                                }
                            }
                            if (!isGenParam) {
                                t.name = (*m).returnType;
                                t.isSlice = (*m).returnIsSlice;
                                t.isKnown = true;
                            }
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

static bool VexCheck_isNonNullableScalar(VexStr ty)
{
    return VexCheck_isIntType(ty) || VexCheck_isFloatType(ty) ||
           VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "utf8") ||
           VexStr_equalsC(ty, "vec2f") || VexStr_equalsC(ty, "vec3f") || VexStr_equalsC(ty, "vec4f") ||
           VexStr_equalsC(ty, "vec2d") || VexStr_equalsC(ty, "vec3d") || VexStr_equalsC(ty, "vec4d") ||
           VexStr_equalsC(ty, "vec2i") || VexStr_equalsC(ty, "vec3i") || VexStr_equalsC(ty, "vec4i") ||
           VexStr_equalsC(ty, "vec2u") || VexStr_equalsC(ty, "vec3u") || VexStr_equalsC(ty, "vec4u") ||
           VexStr_equalsC(ty, "mat2f") || VexStr_equalsC(ty, "mat3f") || VexStr_equalsC(ty, "mat4f") ||
           VexStr_equalsC(ty, "mat2d") || VexStr_equalsC(ty, "mat3d") || VexStr_equalsC(ty, "mat4d");
}

static bool VexCheck_typesCompatible(readonly VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src)
{
    if (!src.isKnown || dstTy.len == 0u) {
        return true;
    }
    if (VexStr_equalsC(dstTy, "any") || VexStr_equalsC(src.name, "any")) {
        return true;
    }
    if (VexStr_equalsC(src.name, "null")) {
        if (!dstSlice && VexCheck_isNonNullableScalar(dstTy)) {
            return false;
        }
        return true;
    }
    if (VexStr_equalsC(src.name, "empty_block")) {
        return dstSlice;
    }
    if (dstSlice || src.isSlice) {
        if (dstSlice != src.isSlice) {
            if (dstSlice && VexCheck_isPrimWrapperType(sc, src.name)) {
                return true;
            }
            if (src.isSlice && VexCheck_isPrimWrapperType(sc, dstTy)) {
                return true;
            }
            return false;
        }
        if (VexStr_equals(dstTy, src.name)) {
            return true;
        }
        if (VexStr_equalsC(src.name, "int_lit")) {
            return VexCheck_isIntType(dstTy) || VexCheck_isFloatType(dstTy);
        }
        if (VexStr_equalsC(src.name, "float_lit")) {
            return VexCheck_isFloatType(dstTy);
        }
        readonly VexFile *dc = VexCheck_findClass((*sc).files, (*sc).fileCount, dstTy);
        readonly VexFile *scCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
        return dc && dc == scCls;
    }
    if (VexStr_equalsC(dstTy, "string")) {
        return VexStr_equalsC(src.name, "string") || VexCheck_isPrimWrapperType(sc, src.name);
    }
    {
        readonly VexFile *dc = VexCheck_findClass((*sc).files, (*sc).fileCount, dstTy);
        readonly VexFile *scCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
        if (dc && dc == scCls) {
            return true;
        }
        if (dc && (*dc).isPrimitive && (*dc).primitiveFieldCount > 0u) {
            return true;
        }
        if (scCls && (*scCls).isPrimitive && (*scCls).primitiveFieldCount > 0u) {
            return true;
        }
    }
    bool dstEnum = VexCheck_isEnumType(sc, dstTy);
    bool srcEnum = VexCheck_isEnumType(sc, src.name);
    if (dstEnum || srcEnum) {
        if (!dstEnum || !srcEnum) {
            return false;
        }
        if (VexStr_equalsC(dstTy, "enum") || VexStr_equalsC(src.name, "enum")) {
            return true;
        }
        return VexStr_equals(dstTy, src.name);
    }
    if (VexStr_equalsC(src.name, "int_lit")) {
        return VexCheck_isIntType(dstTy) || VexCheck_isFloatType(dstTy);
    }
    if (VexStr_equalsC(src.name, "float_lit")) {
        return VexCheck_isFloatType(dstTy);
    }
    if (VexStr_equals(dstTy, src.name)) {
        return true;
    }
    return VexCheck_isSubclassOf(sc, src.name, dstTy);
}

static fn VexCheck_checkIntLitRange(VexScope *sc, VexStr dstTy, bool dstSlice,
                                     readonly VexExpr *rhs, u32 line, u32 col)
{
    if (dstSlice || !rhs || !VexCheck_isIntType(dstTy)) {
        return;
    }
    i64 val = 0;
    if (!VexCheck_evalConstInt(rhs, &val)) {
        return;
    }
    if (VexStr_equalsC(dstTy, "u8") || VexStr_equalsC(dstTy, "u16") ||
        VexStr_equalsC(dstTy, "u32") || VexStr_equalsC(dstTy, "u64") ||
        VexStr_equalsC(dstTy, "u128") || VexStr_equalsC(dstTy, "bytes")) {
        if (val < 0) {
            vex_err_cast_negative_integer_literal_cannot_assigned((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) val), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
            return;
        }
    }
    bool oob = false;
    if (VexStr_equalsC(dstTy, "u8")) { oob = val > 255; }
    else if (VexStr_equalsC(dstTy, "u16")) { oob = val > 65535; }
    else if (VexStr_equalsC(dstTy, "u32")) { oob = val > 4294967295LL; }
    else if (VexStr_equalsC(dstTy, "i8")) { oob = (val < -128 || val > 127); }
    else if (VexStr_equalsC(dstTy, "i16")) { oob = (val < -32768 || val > 32767); }
    else if (VexStr_equalsC(dstTy, "i32")) { oob = (val < -2147483648LL || val > 2147483647LL); }
    if (oob) {
        vex_err_cast_integer_literal_out_range((*sc).filename, (u32)(line), (u32)(col), (i64)((long long) val), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
        (*sc).hadError = true;
    }
}

static bool VexCheck_isPrimWrapperType(readonly VexScope *sc, VexStr ty)
{
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ty);
    return cls && (*cls).isPrimitive && (*cls).primitiveFieldCount > 0u;
}

static bool VexCheck_isFinalWrapperType(readonly VexScope *sc, VexStr ty)
{
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, ty);
    return cls && (*cls).isPrimitive && VexStr_equalsC((*cls).className, "Final");
}

static fn VexCheck_checkCondExpr(VexScope *sc, readonly VexExpr *cond, string stmtName, u32 line, u32 col)
{
    if (!cond) {
        return;
    }
    VexInferredType ct = VexCheck_inferType(sc, cond);
    if (!ct.isKnown) {
        return;
    }
    if (VexStr_equalsC(ct.name, "bool") && !ct.isSlice) {
        return;
    }
    if (!ct.isSlice && (VexCheck_isClassTypeName(sc, ct.name) || VexStr_equalsC(ct.name, "any") ||
                        VexStr_equalsC(ct.name, "null") || VexCheck_isPrimWrapperType(sc, ct.name))) {
        return;
    }
    vex_err_cond_condition_must_bool_class_handle((*sc).filename, (u32)(line), (u32)(col), stmtName, VexStr_fromParts(ct.name.data, (bytes)((i32) ct.name.len)), ct.isSlice ? "[]" : "");
    (*sc).hadError = true;
}

static fn VexCheck_checkGenericArity(VexScope *sc, VexStr typeName, bytes genericArgCount, u32 line, u32 col)
{
    if (genericArgCount == 0u || typeName.len == 0u) {
        return;
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (!cls) {
        return;
    }
    bool arityBad = (*cls).hasVariadicGeneric
                        ? (genericArgCount + 1u < (*cls).genericParamCount)
                        : ((*cls).genericParamCount != genericArgCount);
    if (arityBad) {
        vex_err_generic_class_expects_generic_type_argument((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), (*cls).hasVariadicGeneric ? "at least " : "", (bytes)((*cls).hasVariadicGeneric ? ((*cls).genericParamCount - 1u) : (*cls).genericParamCount), (bytes)(genericArgCount));
        (*sc).hadError = true;
    }
}

static fn VexCheck_checkGenericBounds(VexScope *sc, VexStr typeName, const VexStr *genericArgs,
                                      bytes genericArgCount, u32 line, u32 col)
{
    if (genericArgCount == 0u || !genericArgs || typeName.len == 0u) {
        return;
    }
    for (bytes g = 0u; g < genericArgCount; g++) {
        if (VexStr_equalsC(genericArgs[g], "any") || VexStr_equalsC(genericArgs[g], "any[]")) {
            vex_err_generic_any_opaque_pointer_not_concrete((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(typeName.data, (bytes)((i32) typeName.len)));
            (*sc).hadError = true;
            return;
        }
    }
    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (targetCls && (*targetCls).genericParamBounds) {
        for (bytes g = 0u; g < genericArgCount; g++) {
            bytes pidx = g < (*targetCls).genericParamCount
                             ? g
                             : ((*targetCls).hasVariadicGeneric && (*targetCls).genericParamCount > 0u
                                    ? (*targetCls).genericParamCount - 1u
                                    : (*targetCls).genericParamCount);
            if (pidx < (*targetCls).genericParamCount) {
                VexGenericBound bound = (*targetCls).genericParamBounds[pidx];
                if (bound != VEX_GBOUND_NONE) {
                    VexStr argBase = genericArgs[g];
                    bool argIsSlice = false;
                    if (argBase.len >= 2u && argBase.data[argBase.len - 2u] == '[' && argBase.data[argBase.len - 1u] == ']') {
                        argBase.len = argBase.len - 2u;
                        argIsSlice = true;
                    }
                    if (bound == VEX_GBOUND_HANDLE) {
                        if (!VexCheck_isHandleType(sc, argBase, argIsSlice)) {
                            vex_err_handle_generic_parameter_requires_owned_handle((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    } else if (bound == VEX_GBOUND_PRIMITIVE) {
                        if (!VexCheck_isPrimitiveType(sc, argBase, argIsSlice)) {
                            vex_err_primitive_generic_parameter_requires_primitive((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    } else if (bound == VEX_GBOUND_SCALAR) {
                        if (!VexCheck_isScalarType(sc, argBase, argIsSlice)) {
                            vex_err_scalar_generic_parameter_requires_scalar((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts((*targetCls).genericParams[pidx].data, (bytes)((i32) (*targetCls).genericParams[pidx].len)), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)), VexStr_fromParts(genericArgs[g].data, (bytes)((i32) genericArgs[g].len)));
                            (*sc).hadError = true;
                        }
                    }
                }
            }
        }
    }
    if (VexStr_equalsC(typeName, "atomic") || VexStr_equalsC(typeName, "Atomic")) {
        VexStr inner = genericArgs[0];
        bool ok = VexCheck_isScalarAtomicType(inner, false) ||
                  ((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, inner));
        if (!ok) {
            vex_err_generic_bound_atomic_requires_lock_free_scalar((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)));
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            vex_err_generic_bound_array_cannot_hold_elements((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)));
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "virtual") || VexStr_equalsC(typeName, "Virtual")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            vex_err_generic_bound_virtual_cannot_store_gpu_vram((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)));
            (*sc).hadError = true;
            return;
        }
        readonly VexFile *innerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, inner);
        if (innerCls && !(*innerCls).isPrimitive) {
            vex_err_generic_bound_virtual_cannot_store_cpu_heap((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)));
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "mail") || VexStr_equalsC(typeName, "Mail")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            vex_err_generic_bound_mail_cannot_store_triple_buffered((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)), VexStr_fromParts(inner.data, (bytes)((i32) inner.len)));
            (*sc).hadError = true;
        }
    }
}

static fn VexCheck_checkCast(VexScope *sc, VexStr dstTy, bool dstSlice, VexInferredType src, u32 line, u32 col)
{
    if (!src.isKnown || dstTy.len == 0u) {
        return;
    }
    if (VexStr_equalsC(dstTy, "any") || VexStr_equalsC(src.name, "any") ||
        VexStr_equalsC(src.name, "null") || VexStr_equalsC(src.name, "empty_block")) {
        return;
    }
    if (dstSlice != src.isSlice) {
        vex_err_cast_cannot_cast((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), src.isSlice ? "[]" : "", VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)), dstSlice ? "[]" : "");
        (*sc).hadError = true;
        return;
    }
    if (dstSlice && src.isSlice) {
        return;
    }
    bool dstStr = VexStr_equalsC(dstTy, "string");
    bool srcStr = VexStr_equalsC(src.name, "string");
    if (dstStr != srcStr) {
        vex_err_cast_cannot_cast_file_line_col((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
        (*sc).hadError = true;
        return;
    }
    bool dstCls = VexCheck_isClassTypeName(sc, dstTy);
    bool srcCls = VexCheck_isClassTypeName(sc, src.name);
    if (dstCls || srcCls) {
        if (!dstCls || !srcCls ||
            (!VexCheck_isSubclassOf(sc, src.name, dstTy) && !VexCheck_isSubclassOf(sc, dstTy, src.name))) {
            vex_err_cast_cannot_cast_unrelated_type((*sc).filename, (u32)(line), (u32)(col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), VexStr_fromParts(dstTy.data, (bytes)((i32) dstTy.len)));
            (*sc).hadError = true;
        }
        return;
    }
}

static fn VexCheck_checkUnaryOp(VexScope *sc, readonly VexExpr *e)
{
    VexInferredType ot = VexCheck_inferType(sc, (*e).as.unary.operand);
    if (!ot.isKnown) {
        return;
    }
    VexTokenKind op = (*e).as.unary.op;
    if (op == VEX_TOK_TILDE) {
        bool ok = !ot.isSlice && (VexCheck_isIntType(ot.name) || VexStr_equalsC(ot.name, "int_lit") ||
                                  VexCheck_isPrimWrapperType(sc, ot.name));
        if (!ok) {
            vex_err_op_bitwise_requires_integer_operand_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)), ot.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
    } else if (op == VEX_TOK_MINUS) {
        bool ok = !ot.isSlice && (VexCheck_isNumericType(ot.name) || VexCheck_isVecType(ot.name) ||
                                  VexCheck_isPrimWrapperType(sc, ot.name));
        if (!ok) {
            vex_err_op_unary_requires_numeric_operand_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)), ot.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
    }
}

static fn VexCheck_checkBinaryOp(VexScope *sc, readonly VexExpr *e)
{
    VexTokenKind op = (*e).as.binary.op;
    VexInferredType lt = VexCheck_inferType(sc, (*e).as.binary.left);
    VexInferredType rt = VexCheck_inferType(sc, (*e).as.binary.right);

    if (op == VEX_TOK_SLASH || op == VEX_TOK_PERCENT) {
        i64 rhsInt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &rhsInt) && rhsInt == 0) {
            vex_err_div_zero_division_modulo_constant_zero((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
        } else if (op == VEX_TOK_SLASH && VexCheck_evalConstFloatZero((*e).as.binary.right)) {
            if (VexCheck_evalConstFloatZero((*e).as.binary.left) ||
                (VexCheck_evalConstInt((*e).as.binary.left, &rhsInt) && rhsInt == 0)) {
                vex_err_float_nan_n_0_0_0_0_produces((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            } else {
                vex_err_div_zero_floating_point_division_constant_0((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
        }
    }
    if (op == VEX_TOK_STAR_STAR) {
        i64 baseInt = 0;
        i64 expInt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &baseInt)) {
            if (baseInt < 0 && (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_FLOAT) {
                vex_err_float_nan_negative_base_fractional_exponent_produces((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            } else if (VexCheck_evalConstInt((*e).as.binary.right, &expInt) && expInt >= 0) {
                bool powOvf = false;
                if (expInt > 63 && (baseInt > 1 || baseInt < -1)) {
                    powOvf = true;
                } else if (baseInt != 0 && baseInt != 1 && baseInt != -1) {
                    i64 acc = 1;
                    for (i64 k = 0; k < expInt; k++) {
                        if (__builtin_mul_overflow(acc, baseInt, &acc)) {
                            powOvf = true;
                            break;
                        }
                    }
                }
                if (powOvf) {
                    vex_err_op_pow_constant_exponentiation_overflows_64_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) baseInt), (i64)((long long) expInt));
                    (*sc).hadError = true;
                }
            }
        }
    }

    if (op == VEX_TOK_SHL || op == VEX_TOK_SHR) {
        i64 shAmt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &shAmt)) {
            u32 width = (lt.isKnown && !lt.isSlice) ? VexCheck_intBitWidth(lt.name) : 64u;
            if (width == 0u) {
                width = 64u;
            }
            if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) shAmt), (u32)(width));
                (*sc).hadError = true;
            }
        }
    }

    if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR) {
        i64 lval = 0;
        i64 rval = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &lval) &&
            VexCheck_evalConstInt((*e).as.binary.right, &rval)) {
            i64 out = 0;
            bool ovf = false;
            if (op == VEX_TOK_PLUS) {
                ovf = __builtin_add_overflow(lval, rval, &out);
            } else if (op == VEX_TOK_MINUS) {
                ovf = __builtin_sub_overflow(lval, rval, &out);
            } else {
                ovf = __builtin_mul_overflow(lval, rval, &out);
            }
            if (ovf) {
                vex_err_overflow_constant_integer_arithmetic_overflows_64((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
        }
    }
    bool warnedSelfCmp = false;
    if ((op == VEX_TOK_EQ || op == VEX_TOK_NEQ) &&
        (*e).as.binary.left && (*e).as.binary.right &&
        (*(*e).as.binary.left).kind == VEX_EXPR_IDENT &&
        (*(*e).as.binary.right).kind == VEX_EXPR_IDENT &&
        VexStr_equals((*(*e).as.binary.left).as.lit, (*(*e).as.binary.right).as.lit)) {
        vex_warn_w_num_004_tautological_self_comparison_nan_forbidden((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.binary.left).as.lit.data, (bytes)((i32) (*(*e).as.binary.left).as.lit.len)), op == VEX_TOK_EQ ? "==" : "!=", VexStr_fromParts((*(*e).as.binary.right).as.lit.data, (bytes)((i32) (*(*e).as.binary.right).as.lit.len)));
        warnedSelfCmp = true;
    }
    if (!warnedSelfCmp && (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) &&
        ((lt.isKnown && !lt.isSlice && VexCheck_isFloatType(lt.name)) ||
         (rt.isKnown && !rt.isSlice && VexCheck_isFloatType(rt.name))) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.left) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.right)) {
        vex_warn_w_num_001_direct_comparison_floating_point_values((*sc).filename, (u32)((*e).line), (u32)((*e).col), op == VEX_TOK_EQ ? "==" : "!=");
    }
    if ((op == VEX_TOK_LT || op == VEX_TOK_GTE) && lt.isKnown && !lt.isSlice &&
        (VexStr_equalsC(lt.name, "u8") || VexStr_equalsC(lt.name, "u16") ||
         VexStr_equalsC(lt.name, "u32") || VexStr_equalsC(lt.name, "u64") ||
         VexStr_equalsC(lt.name, "u128") || VexStr_equalsC(lt.name, "bytes"))) {
        i64 rv = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &rv) && rv == 0) {
            vex_warn_w_num_005_unsigned_comparison_0_always((*sc).filename, (u32)((*e).line), (u32)((*e).col), op == VEX_TOK_GTE ? "true" : "false");
        }
    }

    if (!lt.isKnown || !rt.isKnown) {
        return;
    }

    if (op == VEX_TOK_AMP || op == VEX_TOK_PIPE || op == VEX_TOK_CARET ||
        op == VEX_TOK_SHL || op == VEX_TOK_SHR) {
        bool lInt = !lt.isSlice && (VexCheck_isIntType(lt.name) || VexStr_equalsC(lt.name, "int_lit") || VexStr_equalsC(lt.name, "utf8") || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rInt = !rt.isSlice && (VexCheck_isIntType(rt.name) || VexStr_equalsC(rt.name, "int_lit") || VexStr_equalsC(rt.name, "utf8") || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lInt || !rInt) {
            vex_err_op_bitwise_shift_operator_requires_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PERCENT) {
        bool lInt = !lt.isSlice && (VexCheck_isIntType(lt.name) || VexStr_equalsC(lt.name, "int_lit") || VexStr_equalsC(lt.name, "utf8") || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rInt = !rt.isSlice && (VexCheck_isIntType(rt.name) || VexStr_equalsC(rt.name, "int_lit") || VexStr_equalsC(rt.name, "utf8") || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lInt || !rInt) {
            vex_err_op_modulo_requires_integer_operands_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_STAR_STAR) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            vex_err_op_pow_exponentiation_requires_numeric_operands_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR ||
        op == VEX_TOK_SLASH) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isVecType(lt.name) || VexCheck_isMatType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isVecType(rt.name) || VexCheck_isMatType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            vex_err_op_arithmetic_operator_requires_numeric_operands((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_LT || op == VEX_TOK_LTE || op == VEX_TOK_GT || op == VEX_TOK_GTE) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            vex_err_op_relational_operator_requires_numeric_operands((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) {
        if (VexStr_equalsC(lt.name, "null") || VexStr_equalsC(rt.name, "null") ||
            VexStr_equalsC(lt.name, "any") || VexStr_equalsC(rt.name, "any") ||
            (!lt.isSlice && VexCheck_isPrimWrapperType(sc, lt.name)) ||
            (!rt.isSlice && VexCheck_isPrimWrapperType(sc, rt.name))) {
            return;
        }
        bool lEnum = !lt.isSlice && VexCheck_isEnumType(sc, lt.name);
        bool rEnum = !rt.isSlice && VexCheck_isEnumType(sc, rt.name);
        if (lEnum || rEnum) {
            if (!lEnum || !rEnum ||
                (!VexStr_equalsC(lt.name, "enum") && !VexStr_equalsC(rt.name, "enum") &&
                 !VexStr_equals(lt.name, rt.name))) {
                vex_err_enum_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            return;
        }
        if ((VexStr_equalsC(lt.name, "string") && !lt.isSlice) != (VexStr_equalsC(rt.name, "string") && !rt.isSlice)) {
            vex_err_op_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
            return;
        }
        if ((VexStr_equalsC(lt.name, "bool") && !lt.isSlice) != (VexStr_equalsC(rt.name, "bool") && !rt.isSlice)) {
            vex_err_op_cannot_compare((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(lt.name.data, (bytes)((i32) lt.name.len)), lt.isSlice ? "[]" : "", VexStr_fromParts(rt.name.data, (bytes)((i32) rt.name.len)), rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
            return;
        }
    }
}

static bool VexCheck_exprMutatesState(readonly VexFile *cls, readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_POSTFIX: {
            readonly VexExpr *op = (*e).as.postfix.operand;
            if (op && (*op).kind == VEX_EXPR_MEMBER && (*op).as.member.object &&
                (*(*op).as.member.object).kind == VEX_EXPR_SELF) {
                return true;
            }
            if (op && (*op).kind == VEX_EXPR_IDENT && VexCheck_findModVar(cls, (*op).as.lit)) {
                return true;
            }
            return VexCheck_exprMutatesState(cls, op);
        }
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                readonly VexExpr *op = (*e).as.unary.operand;
                if (op && (*op).kind == VEX_EXPR_MEMBER && (*op).as.member.object &&
                    (*(*op).as.member.object).kind == VEX_EXPR_SELF) {
                    return true;
                }
                if (op && (*op).kind == VEX_EXPR_IDENT && VexCheck_findModVar(cls, (*op).as.lit)) {
                    return true;
                }
            }
            return VexCheck_exprMutatesState(cls, (*e).as.unary.operand);
        case VEX_EXPR_BINARY:
            return VexCheck_exprMutatesState(cls, (*e).as.binary.left) ||
                   VexCheck_exprMutatesState(cls, (*e).as.binary.right);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprMutatesState(cls, (*e).as.ternary.cond) ||
                   VexCheck_exprMutatesState(cls, (*e).as.ternary.thenExpr) ||
                   VexCheck_exprMutatesState(cls, (*e).as.ternary.elseExpr);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprMutatesState(cls, (*e).as.viewLit.items[i])) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_CALL:
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprMutatesState(cls, (*e).as.call.args[i])) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

static bool VexCheck_stmtsMutatesState(readonly VexFile *cls, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_ASSIGN: {
                readonly VexExpr *tgt = (*s).as.assign.target;
                if (tgt && (*tgt).kind == VEX_EXPR_MEMBER && (*tgt).as.member.object &&
                    (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                    return true;
                }
                if (tgt && (*tgt).kind == VEX_EXPR_IDENT && VexCheck_findModVar(cls, (*tgt).as.lit)) {
                    return true;
                }
                if (VexCheck_exprMutatesState(cls, (*s).as.assign.value)) {
                    return true;
                }
                break;
            }
            case VEX_STMT_DECONSTRUCT:
                return true;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprMutatesState(cls, (*s).as.varDecl.init)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprMutatesState(cls, (*s).as.ret.value)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprMutatesState(cls, (*s).as.exprStmt.expr)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_exprMutatesState(cls, (*s).as.ifStmt.cond) ||
                    VexCheck_stmtsMutatesState(cls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount) ||
                    VexCheck_stmtsMutatesState(cls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_exprMutatesState(cls, (*s).as.whileStmt.cond) ||
                    VexCheck_stmtsMutatesState(cls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsMutatesState(cls, (*s).as.forC.body, (*s).as.forC.bodyCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsMutatesState(cls, (*s).as.forIn.body, (*s).as.forIn.bodyCount)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsMutatesState(cls, (*s).as.switchStmt.cases[c].body,
                                                   (*s).as.switchStmt.cases[c].bodyCount)) {
                        return true;
                    }
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_stmtsAllocate(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth);

static bool VexCheck_exprAllocates(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, readonly VexExpr *e, u32 depth)
{
    if (!e || depth > 8u) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INDEX:
            if ((*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                (VexCheck_isBuiltinTypeName((*(*e).as.index.object).as.lit) ||
                 VexCheck_findClass(files, fileCount, (*(*e).as.index.object).as.lit) != nullptr)) {
                return true;
            }
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.index.object, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.index.index, depth);
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    if (VexStr_equalsC((*cal).as.lit, "String")) {
                        return true;
                    }
                    readonly VexFile *tc = VexCheck_findClass(files, fileCount, (*cal).as.lit);
                    if (tc && (*tc).hasStruct && !(*tc).isPrimitive) {
                        return true;
                    }
                    if (cls) {
                        readonly VexMethod *sm = VexCheck_findMethod(cls, (*cal).as.lit);
                        if (sm && !(*sm).isIntrinsic && !(*sm).isAbstract &&
                            VexCheck_stmtsAllocate(files, fileCount, cls, (*sm).body, (*sm).bodyCount, depth + 1u)) {
                            return true;
                        }
                    }
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                           (*(*cal).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr cn = (*(*cal).as.member.object).as.lit;
                    VexStr mn = (*cal).as.member.field;
                    if ((VexStr_equalsC(cn, "Console") &&
                         (VexStr_equalsC(mn, "print") || VexStr_equalsC(mn, "throw") || VexStr_equalsC(mn, "readLine"))) ||
                        (VexStr_equalsC(cn, "Array") && (VexStr_equalsC(mn, "copy") || VexStr_equalsC(mn, "filter"))) ||
                        (VexStr_equalsC(cn, "String") && VexStr_equalsC(mn, "parse")) ||
                        (VexStr_equalsC(cn, "UTF8") && (VexStr_equalsC(mn, "fromString") || VexStr_equalsC(mn, "toString")))) {
                        return true;
                    }
                    readonly VexFile *tc = VexCheck_findClass(files, fileCount, cn);
                    if (tc) {
                        readonly VexMethod *tm = VexCheck_findMethod(tc, mn);
                        if (tm && !(*tm).isIntrinsic && !(*tm).isAbstract &&
                            VexCheck_stmtsAllocate(files, fileCount, tc, (*tm).body, (*tm).bodyCount, depth + 1u)) {
                            return true;
                        }
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprAllocates(files, fileCount, cls, (*e).as.call.args[i], depth)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_BINARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.binary.left, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.binary.right, depth);
        case VEX_EXPR_UNARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.unary.operand, depth);
        case VEX_EXPR_CAST:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.cast.operand, depth);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.cond, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.thenExpr, depth) ||
                   VexCheck_exprAllocates(files, fileCount, cls, (*e).as.ternary.elseExpr, depth);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprAllocates(files, fileCount, cls, (*e).as.viewLit.items[i], depth)) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

static bool VexCheck_stmtsAllocate(readonly VexFile *files, bytes fileCount,
                                   readonly VexFile *cls, VexStmt *readonly *stmts, bytes count, u32 depth)
{
    if (depth > 8u) {
        return false;
    }
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.varDecl.init, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.assign.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.ret.value, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprAllocates(files, fileCount, cls, (*s).as.exprStmt.expr, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, depth) ||
                    VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.forC.body, (*s).as.forC.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_IN:
                if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.forIn.body, (*s).as.forIn.bodyCount, depth)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsAllocate(files, fileCount, cls, (*s).as.switchStmt.cases[c].body,
                                               (*s).as.switchStmt.cases[c].bodyCount, depth)) {
                        return true;
                    }
                }
                break;
            default:
                break;
        }
    }
    return false;
}



static readonly VexMethod *VexCheck_findConstructOverload(readonly VexFile *cls, bytes argCount, bool *hasAnyCtor)
{
    if (hasAnyCtor) {
        *hasAnyCtor = false;
    }
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if ((*m).isConstruct) {
            if (hasAnyCtor) {
                *hasAnyCtor = true;
            }
            if ((*m).paramCount == argCount) {
                return m;
            }
        }
    }
    return nullptr;
}

static fn VexCheck_stmts(VexScope *sc, VexStmt *readonly *stmts, bytes count);

static fn VexCheck_checkPrintfCall(VexScope *sc, readonly VexExpr *e)
{
    bytes argc = (*e).as.call.argCount;
    if (argc == 0u) {
        vex_err_fmt_console_printf_requires_format_string((*sc).filename, (u32)((*e).line), (u32)((*e).col));
        (*sc).hadError = true;
        return;
    }
    readonly VexExpr *fmt = (*e).as.call.args[0];
    if (!fmt || (*fmt).kind != VEX_EXPR_STRING || (*fmt).as.lit.len < 2u) {
        vex_err_fmt_console_printf_format_argument_must((*sc).filename, (u32)((*e).line), (u32)((*e).col));
        (*sc).hadError = true;
        return;
    }
    string s = (*fmt).as.lit.data;
    bytes len = (*fmt).as.lit.len;
    bytes expectedArgs = 0u;
    for (bytes i = 1u; i + 1u < len; i++) {
        char ch = s[i];
        if (ch == '\\') {
            if (i + 2u < len) {
                i = i + 1u;
            }
            continue;
        }
        if (ch != '%') {
            continue;
        }
        i = i + 1u;
        if (i + 1u >= len) {
            vex_err_fmt_incomplete_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        if (s[i] == '%') {
            continue;
        }
        while (i + 1u < len &&
               (s[i] == '-' || s[i] == '+' || s[i] == ' ' || s[i] == '#' || s[i] == '0')) {
            i = i + 1u;
        }
        if (i + 1u < len && s[i] == '*') {
            expectedArgs = expectedArgs + 1u;
            i = i + 1u;
        } else {
            while (i + 1u < len && s[i] >= '0' && s[i] <= '9') {
                i = i + 1u;
            }
        }
        if (i + 1u < len && s[i] == '.') {
            i = i + 1u;
            if (i + 1u < len && s[i] == '*') {
                expectedArgs = expectedArgs + 1u;
                i = i + 1u;
            } else {
                while (i + 1u < len && s[i] >= '0' && s[i] <= '9') {
                    i = i + 1u;
                }
            }
        }
        if (i + 1u < len) {
            if ((s[i] == 'h' && i + 2u < len && s[i + 1u] == 'h') ||
                (s[i] == 'l' && i + 2u < len && s[i + 1u] == 'l')) {
                i = i + 2u;
            } else if (s[i] == 'h' || s[i] == 'l' || s[i] == 'j' ||
                       s[i] == 'z' || s[i] == 't' || s[i] == 'L') {
                i = i + 1u;
            }
        }
        if (i + 1u >= len) {
            vex_err_fmt_incomplete_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        char conv = s[i];
        if (conv == 'n') {
            vex_err_fmt_format_specifier_forbidden_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            (*sc).hadError = true;
            return;
        }
        if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' ||
            conv == 'x' || conv == 'X' || conv == 'f' || conv == 'F' ||
            conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G' ||
            conv == 'a' || conv == 'A' || conv == 'c' || conv == 's' ||
            conv == 'p' || conv == 'b' || conv == 'B') {
            expectedArgs = expectedArgs + 1u;
            if (expectedArgs < argc) {
                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[expectedArgs]);
                if (at.isKnown && !VexStr_equalsC(at.name, "any") && !VexCheck_isPrimWrapperType(sc, at.name)) {
                    bool badFmt = false;
                    if (conv == 's') {
                        badFmt = at.isSlice || (!VexStr_equalsC(at.name, "string") && !VexStr_equalsC(at.name, "null"));
                    } else if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' ||
                               conv == 'g' || conv == 'G' || conv == 'a' || conv == 'A') {
                        badFmt = at.isSlice || (!VexCheck_isFloatType(at.name) && !VexStr_equalsC(at.name, "float_lit"));
                    } else if (conv == 'd' || conv == 'i' || conv == 'u' || conv == 'o' ||
                               conv == 'x' || conv == 'X' || conv == 'b' || conv == 'B') {
                        badFmt = at.isSlice || (!VexCheck_isIntType(at.name) && !VexStr_equalsC(at.name, "int_lit") &&
                                                !VexStr_equalsC(at.name, "bool") && !VexStr_equalsC(at.name, "utf8") &&
                                                !VexCheck_isEnumType(sc, at.name));
                    }
                    if (badFmt) {
                        vex_err_fmt_type_specifier_does_not_match_argument((*sc).filename, (u32)((*e).line), (u32)((*e).col), (char)(conv), (bytes)(expectedArgs), VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                }
            }
        } else {
            vex_err_fmt_unknown_format_specifier_console_printf((*sc).filename, (u32)((*e).line), (u32)((*e).col), (char)(conv));
            (*sc).hadError = true;
            return;
        }
    }
    if (expectedArgs != argc - 1u) {
        vex_err_fmt_console_printf_expects_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(expectedArgs), (bytes)(argc - 1u));
        (*sc).hadError = true;
    }
}

static u32 VexCheck_editDist(VexStr a, VexStr b)
{
    if (a.len > 63u || b.len > 63u) {
        return 99u;
    }
    bytes diff = a.len > b.len ? (a.len - b.len) : (b.len - a.len);
    if (diff > 2u) {
        return 99u;
    }
    u32 prev[64];
    u32 curr[64];
    for (bytes j = 0u; j <= b.len; j++) {
        prev[j] = (u32) j;
    }
    for (bytes i = 1u; i <= a.len; i++) {
        curr[0] = (u32) i;
        for (bytes j = 1u; j <= b.len; j++) {
            u32 cost = a.data[i - 1u] == b.data[j - 1u] ? 0u : 1u;
            u32 del = prev[j] + 1u;
            u32 ins = curr[j - 1u] + 1u;
            u32 sub = prev[j - 1u] + cost;
            u32 best = del < ins ? del : ins;
            curr[j] = best < sub ? best : sub;
        }
        for (bytes j = 0u; j <= b.len; j++) {
            prev[j] = curr[j];
        }
    }
    return prev[b.len];
}

static VexStr VexCheck_closestLocal(readonly VexScope *sc, VexStr target)
{
    VexStr best;
    memset(&best, 0, sizeof(best));
    u32 bestDist = 3u;
    for (bytes i = 0u; i < (*sc).count; i++) {
        u32 d = VexCheck_editDist(target, (*sc).vars[i].name);
        if (d < bestDist && d > 0u) {
            bestDist = d;
            best = (*sc).vars[i].name;
        }
    }
    return best;
}

static VexStr VexCheck_closestField(readonly VexFile *cls, VexStr target)
{
    VexStr best;
    memset(&best, 0, sizeof(best));
    if (!cls) {
        return best;
    }
    u32 bestDist = 3u;
    for (bytes i = 0u; i < (*cls).fieldCount; i++) {
        u32 d = VexCheck_editDist(target, (*cls).fields[i].name);
        if (d < bestDist && d > 0u) {
            bestDist = d;
            best = (*cls).fields[i].name;
        }
    }
    return best;
}

static bytes VexCheck_strLitByteLen(VexStr raw)
{
    if (raw.len < 2u) {
        return 0u;
    }
    bytes n = 0u;
    for (bytes i = 1u; i + 1u < raw.len; i++) {
        if (raw.data[i] == '\\' && i + 2u < raw.len) {
            i = i + 1u;
        }
        n = n + 1u;
    }
    return n;
}

static fn VexCheck_exprLivenessImpl(VexScope *sc, readonly VexExpr *e, bool allowAtomicRead);

static fn VexCheck_exprLiveness(VexScope *sc, readonly VexExpr *e)
{
    VexCheck_exprLivenessImpl(sc, e, false);
}

static fn VexCheck_exprLivenessImpl(VexScope *sc, readonly VexExpr *e, bool allowAtomicRead)
{
    if (!e) {
        return;
    }

    switch ((*e).kind) {
        case VEX_EXPR_FLOAT: {
            bool hasFloatSuf = false;
            if ((*e).as.lit.len > 0u) {
                char suf = (*e).as.lit.data[(*e).as.lit.len - 1u];
                hasFloatSuf = (suf == 'f' || suf == 'F' || suf == 'd' || suf == 'D');
            }
            if (!hasFloatSuf) {
                vex_warn_float_lit_unsuffixed_float_literal((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)));
            }
            VexCheck_checkFloatLitInf(sc, (VexStr){nullptr, 0u}, false, e, (*e).line, (*e).col);
            break;
        }

        case VEX_EXPR_SELF:
            if ((*sc).currentMethod && !(*(*sc).currentMethod).hasSelf && !(*(*sc).currentMethod).isConstruct) {
                vex_err_scope_self_cannot_used_inside_static((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                (*sc).hadError = true;
            }
            break;

        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                (*v).wasRead = true;
                if ((*v).state == VEX_LIVE_DECONSTRUCTED) {
                    vex_err_uaf_use_after_deconstruct_deconstructed_line((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), (u32)((*v).deconLine));
                    (*sc).hadError = true;
                }
            } else {
                bool capturedLocal = false;
                readonly VexScope *outer = (*sc).outerScope;
                while (outer) {
                    if (VexScope_find((VexScope*) outer, (*e).as.lit) != nullptr) {
                        capturedLocal = true;
                        break;
                    }
                    outer = (*outer).outerScope;
                }
                if (capturedLocal) {
                    vex_err_capture_anonymous_function_cannot_capture_local((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)));
                    (*sc).hadError = true;
                } else if (!VexCheck_isDeclaredIdent(sc, (*e).as.lit)) {
                    VexStr hint = VexCheck_closestLocal(sc, (*e).as.lit);
                    if (hint.len > 0u) {
                        vex_err_scope_undeclared_identifier_did_you_mean((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                    } else {
                        vex_err_scope_undeclared_identifier((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)));
                    }
                    (*sc).hadError = true;
                }
            }
            (void) allowAtomicRead;
            break;
        }
        case VEX_EXPR_MEMBER:
            VexCheck_exprLivenessImpl(sc, (*e).as.member.object, false);
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF && (*sc).currentFile) {
                u32 deconLine = VexScope_findSelfFieldDecon(sc, (*e).as.member.field);
                if (deconLine > 0u) {
                    vex_err_uaf_use_self_after_deconstruct_deconstructed((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), (u32)(deconLine));
                    (*sc).hadError = true;
                }
                if ((*(*sc).currentFile).hasStruct &&
                    !VexCheck_findField(sc, (*sc).currentFile, (*e).as.member.field) &&
                    !VexCheck_findMethod((*sc).currentFile, (*e).as.member.field)) {
                    VexStr hint = VexCheck_closestField((*sc).currentFile, (*e).as.member.field);
                    if (hint.len > 0u) {
                        vex_err_field_unknown_field_self_class_did((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                    } else {
                        vex_err_field_unknown_field_self_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    }
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*(*e).as.member.object).as.lit);
                if (v) {
                    if ((*v).isNullKnown && !VexStr_equalsC((*e).as.member.field, "len")) {
                        vex_err_null_dereference_provably_null_handle((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        (*sc).hadError = true;
                    }
                    if (!(*v).isSlice && (*v).typeName.len > 0u) {
                        readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                        if (vcls) {
                            readonly VexField *vf = VexCheck_findField(sc, vcls, (*e).as.member.field);
                            if (vf && vcls != (*sc).currentFile) {
                                if ((*vf).isPrivate) {
                                    vex_err_vis_cannot_access_private_field((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts((*vf).name.data, (bytes)((i32) (*vf).name.len)));
                                    (*sc).hadError = true;
                                } else if ((*vf).isInternal && (*sc).currentFile &&
                                           !VexStr_equals((*(*sc).currentFile).packageName, (*vcls).packageName)) {
                                    vex_err_vis_cannot_access_internal_field_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts((*vf).name.data, (bytes)((i32) (*vf).name.len)));
                                    (*sc).hadError = true;
                                }
                            } else if (!vf && (*vcls).hasStruct && !(*vcls).isPrimitive &&
                                       !VexCheck_findMethod(vcls, (*e).as.member.field) &&
                                       !VexStr_equalsC((*e).as.member.field, "len")) {
                                VexStr hint = VexCheck_closestField(vcls, (*e).as.member.field);
                                if (hint.len > 0u) {
                                    vex_err_field_unknown_field_class_did_you((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)), VexStr_fromParts(hint.data, (bytes)((i32) hint.len)));
                                } else {
                                    vex_err_field_unknown_field_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), VexStr_fromParts((*vcls).className.data, (bytes)((i32) (*vcls).className.len)));
                                }
                                (*sc).hadError = true;
                            }
                        }
                    }
                } else if (!(*sc).inCallCallee) {
                    VexStr objName = (*(*e).as.member.object).as.lit;
                    VexStr fldName = (*e).as.member.field;
                    readonly VexFile *mcls = VexCheck_findClass((*sc).files, (*sc).fileCount, objName);
                    bool isStaticMethodRef = false;
                    if (mcls && VexCheck_findMethod(mcls, fldName) && !VexCheck_findModVar(mcls, fldName)) {
                        isStaticMethodRef = true;
                    } else if (!mcls && VexCheck_isBuiltinIntrinsicMethod(objName, fldName)) {
                        isStaticMethodRef = true;
                    }
                    if (isStaticMethodRef) {
                        vex_err_fn_ref_static_method_reference_must_use((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(objName.data, (bytes)((i32) objName.len)), VexStr_fromParts(fldName.data, (bytes)((i32) fldName.len)), VexStr_fromParts(objName.data, (bytes)((i32) objName.len)), VexStr_fromParts(fldName.data, (bytes)((i32) fldName.len)));
                        (*sc).hadError = true;
                    }
                }
            }
            break;

        case VEX_EXPR_INDEX: {
            bool isBlockAlloc = (*e).as.index.object &&
                                (*(*e).as.index.object).kind == VEX_EXPR_IDENT &&
                                VexCheck_isTypeName(sc, (*(*e).as.index.object).as.lit);
            if (isBlockAlloc && (*sc).currentFile &&
                !((*(*sc).currentFile).packageName.len >= 5u &&
                  memcmp((*(*sc).currentFile).packageName.data, "core.", 5u) == 0)) {
                vex_err_array_raw_slice_allocation_forbidden_non((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)));
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && isBlockAlloc) {
                vex_err_hot_cannot_allocate_block_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*(*e).as.index.object).as.lit.data, (bytes)((i32) (*(*e).as.index.object).as.lit.len)));
                (*sc).hadError = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.index.object);
            VexCheck_exprLiveness(sc, (*e).as.index.index);
            if (!isBlockAlloc) {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                if (ot.isKnown && !ot.isSlice &&
                    !VexStr_equalsC(ot.name, "string") && !VexCheck_isVecType(ot.name) &&
                    !VexCheck_isPrimWrapperType(sc, ot.name)) {
                    vex_err_index_cannot_index_into_non_slice((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)));
                    (*sc).hadError = true;
                }
            }
            VexInferredType it = VexCheck_inferType(sc, (*e).as.index.index);
            if (it.isKnown && (it.isSlice || (!VexCheck_isIntType(it.name) &&
                                              !VexStr_equalsC(it.name, "int_lit") &&
                                              !VexStr_equalsC(it.name, "utf8")))) {
                vex_err_index_index_expression_must_integer_type((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(it.name.data, (bytes)((i32) it.name.len)), it.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            i64 idxConst = 0;
            bool hasIdxConst = VexCheck_evalConstIntWithInits((*e).as.index.index, nullptr, 0u, &idxConst);
            if (hasIdxConst && idxConst < 0) {
                vex_err_index_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), isBlockAlloc ? "block allocation length" : "index", (i64)((long long) idxConst));
                (*sc).hadError = true;
            }
            if (!isBlockAlloc && (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_STRING) {
                bytes slen = VexCheck_strLitByteLen((*(*e).as.index.object).as.lit);
                if (slen == 0u || (hasIdxConst && idxConst >= 0 && (bytes) idxConst >= slen)) {
                    vex_err_str_empty_index_out_bounds_string_literal((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(slen));
                    (*sc).hadError = true;
                }
            }
            break;
        }

        case VEX_EXPR_SLICE: {
            VexCheck_exprLiveness(sc, (*e).as.slice.object);
            VexCheck_exprLiveness(sc, (*e).as.slice.start);
            VexCheck_exprLiveness(sc, (*e).as.slice.end);
            VexInferredType ot = VexCheck_inferType(sc, (*e).as.slice.object);
            if (ot.isKnown && !ot.isSlice && !VexStr_equalsC(ot.name, "string") &&
                !VexCheck_isPrimWrapperType(sc, ot.name)) {
                vex_err_index_cannot_slice_non_slice_type((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(ot.name.data, (bytes)((i32) ot.name.len)));
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                vex_err_hot_cannot_allocate_string_sub_slice((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            if ((*e).as.slice.start) {
                VexInferredType st = VexCheck_inferType(sc, (*e).as.slice.start);
                if (st.isKnown && (st.isSlice || (!VexCheck_isIntType(st.name) && !VexStr_equalsC(st.name, "int_lit")))) {
                    vex_err_index_slice_start_bound_must_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(st.name.data, (bytes)((i32) st.name.len)), st.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.slice.end) {
                VexInferredType et = VexCheck_inferType(sc, (*e).as.slice.end);
                if (et.isKnown && (et.isSlice || (!VexCheck_isIntType(et.name) && !VexStr_equalsC(et.name, "int_lit")))) {
                    vex_err_index_slice_end_bound_must_integer((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(et.name.data, (bytes)((i32) et.name.len)), et.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            i64 startConst = 0;
            i64 endConst = 0;
            bool hasStartConst = (*e).as.slice.start &&
                                 VexCheck_evalConstIntWithInits((*e).as.slice.start, nullptr, 0u, &startConst);
            bool hasEndConst = (*e).as.slice.end &&
                               VexCheck_evalConstIntWithInits((*e).as.slice.end, nullptr, 0u, &endConst);
            if (hasStartConst && startConst < 0) {
                vex_err_index_slice_start_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst));
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                vex_err_index_slice_end_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            if ((*e).as.slice.object && (*(*e).as.slice.object).kind == VEX_EXPR_STRING) {
                bytes slen = VexCheck_strLitByteLen((*(*e).as.slice.object).as.lit);
                if ((hasStartConst && startConst >= 0 && (bytes) startConst > slen) ||
                    (hasEndConst && endConst >= 0 && (bytes) endConst > slen)) {
                    vex_err_str_empty_slice_bounds_exceed_string_literal((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(slen));
                    (*sc).hadError = true;
                }
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                vex_err_index_slice_start_bound_exceeds_end((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CAST:
            if ((*e).as.cast.isDiscard &&
                (!(*e).as.cast.operand || (*(*e).as.cast.operand).kind != VEX_EXPR_CALL)) {
                vex_err_discard_fn_can_only_discard_function((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            VexCheck_exprLivenessImpl(sc, (*e).as.cast.operand, false);
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast) {
                bool strippedAtomic = false;
                if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *cv = VexScope_find(sc, (*(*e).as.cast.operand).as.lit);
                    if (cv && ((*cv).isAtomic || (!(*cv).isSlice && (VexStr_equalsC((*cv).typeName, "atomic") || VexStr_equalsC((*cv).typeName, "Atomic"))))) {
                        vex_warn_w_thread_001_explicit_cast_strips_atomicity_atomic((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cv).name.data, (bytes)((i32) (*cv).name.len)));
                        strippedAtomic = true;
                    }
                }
                if (!(*e).as.cast.isSlice && VexCheck_isFloatType((*e).as.cast.typeName)) {
                    VexCheck_checkFloatLitInf(sc, (*e).as.cast.typeName, false,
                                              (*e).as.cast.operand, (*e).line, (*e).col);
                    if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_BINARY &&
                        (*(*e).as.cast.operand).as.binary.op == VEX_TOK_SLASH) {
                        VexInferredType dlt = VexCheck_inferType(sc, (*(*e).as.cast.operand).as.binary.left);
                        VexInferredType drt = VexCheck_inferType(sc, (*(*e).as.cast.operand).as.binary.right);
                        bool lInt = dlt.isKnown && !dlt.isSlice &&
                                    (VexCheck_isIntType(dlt.name) || VexStr_equalsC(dlt.name, "int_lit"));
                        bool rInt = drt.isKnown && !drt.isSlice &&
                                    (VexCheck_isIntType(drt.name) || VexStr_equalsC(drt.name, "int_lit"));
                        if (lInt && rInt) {
                            vex_warn_w_num_006_integer_division_cast_truncates_before((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)));
                        }
                    }
                }
                VexInferredType src = VexCheck_inferType(sc, (*e).as.cast.operand);
                if (!strippedAtomic && src.isKnown && !src.isLiteral &&
                    VexStr_equals((*e).as.cast.typeName, src.name) &&
                    (*e).as.cast.isSlice == src.isSlice) {
                    vex_warn_w_empty_005_redundant_cast_expression_already_has((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)), (*e).as.cast.isSlice ? "[]" : "");
                }
                if (!(*e).as.cast.isSlice && src.isKnown && !src.isSlice &&
                    !VexCheck_isEnumType(sc, src.name)) {
                    bool isPtrLike = VexStr_equalsC(src.name, "any");
                    if (!isPtrLike) {
                        readonly VexFile *srcCls = VexCheck_findClass((*sc).files, (*sc).fileCount, src.name);
                        isPtrLike = srcCls && (*srcCls).hasStruct && !(*srcCls).isPrimitive;
                    }
                    if (isPtrLike) {
                        u32 dstW = VexCheck_intBitWidth((*e).as.cast.typeName);
                        if (dstW > 0u && dstW < 64u) {
                            vex_warn_w_num_007_casting_pointer_handle_smaller_bit((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(src.name.data, (bytes)((i32) src.name.len)), (u32)(dstW), VexStr_fromParts((*e).as.cast.typeName.data, (bytes)((i32) (*e).as.cast.typeName.len)));
                        }
                    }
                }
                VexCheck_checkCast(sc, (*e).as.cast.typeName, (*e).as.cast.isSlice, src, (*e).line, (*e).col);
            }
            break;

        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexCheck_exprLiveness(sc, (*e).as.viewLit.items[i]);
            }
            break;

        case VEX_EXPR_TERNARY: {
            VexCheck_exprLiveness(sc, (*e).as.ternary.cond);
            VexCheck_exprLiveness(sc, (*e).as.ternary.thenExpr);
            VexCheck_exprLiveness(sc, (*e).as.ternary.elseExpr);
            VexInferredType tt = VexCheck_inferType(sc, (*e).as.ternary.thenExpr);
            VexInferredType et = VexCheck_inferType(sc, (*e).as.ternary.elseExpr);
            if (tt.isKnown && et.isKnown &&
                !VexStr_equalsC(tt.name, "null") && !VexStr_equalsC(et.name, "null") &&
                !VexStr_equalsC(tt.name, "any") && !VexStr_equalsC(et.name, "any") &&
                !VexCheck_typesCompatible(sc, tt.name, tt.isSlice, et) &&
                !VexCheck_typesCompatible(sc, et.name, et.isSlice, tt) &&
                !(!tt.isSlice && !et.isSlice &&
                  (VexCheck_isSubclassOf(sc, tt.name, et.name) || VexCheck_isSubclassOf(sc, et.name, tt.name)))) {
                vex_err_op_incompatible_ternary_branch_types((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(tt.name.data, (bytes)((i32) tt.name.len)), tt.isSlice ? "[]" : "", VexStr_fromParts(et.name.data, (bytes)((i32) et.name.len)), et.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_FN_REF: {
            VexStr fnOwner = (*e).as.fnRef.owner;
            VexStr fnTarget = (*e).as.fnRef.target;
            VexLocalVar *instVar = VexScope_find(sc, fnOwner);
            if (instVar) {
                vex_err_fn_ref_cannot_use_instance_did_you((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                (*sc).hadError = true;
                break;
            }
            readonly VexFile *ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, fnOwner);
            if (ownerCls) {
                if (!VexCheck_findMethod(ownerCls, fnTarget) &&
                    !VexCheck_classHasExternFn(ownerCls, fnTarget) &&
                    !VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    vex_err_method_unknown_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                    (*sc).hadError = true;
                }
            } else if (VexCheck_isBuiltinIntrinsicClassName(fnOwner)) {
                if (!VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    vex_err_method_unknown_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)), VexStr_fromParts(fnTarget.data, (bytes)((i32) fnTarget.len)));
                    (*sc).hadError = true;
                }
            } else {
                vex_err_scope_unknown_class_function_reference((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fnOwner.data, (bytes)((i32) fnOwner.len)));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_LAMBDA: {
            if ((*e).as.lambda.bodyCount == 0u) {
                vex_warn_empty_empty_lambda_body((*sc).filename, (u32)((*e).line), (u32)((*e).col));
            }
            if ((*sc).inDiscrete) {
                vex_err_discrete_closures_lambdas_forbidden_inside_discrete((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            VexMethod lamMeth;
            memset(&lamMeth, 0, sizeof(VexMethod));
            lamMeth.name = VexStr_fromC("<lambda>");
            lamMeth.returnType = (*e).as.lambda.returnType.len > 0u
                                 ? (*e).as.lambda.returnType
                                 : VexStr_fromC("fn");
            lamMeth.returnIsSlice = (*e).as.lambda.returnIsSlice;
            VexScope lamSc;
            lamSc.overseer = (*sc).overseer;
            lamSc.outerScope = sc;
            lamSc.arena = (*sc).arena;
            lamSc.files = (*sc).files;
            lamSc.fileCount = (*sc).fileCount;
            lamSc.currentFile = (*sc).currentFile;
            lamSc.currentMethod = &lamMeth;
            lamSc.inHotcode = (*sc).inHotcode;
            lamSc.inDiscrete = (*sc).inDiscrete;
            lamSc.inCallCallee = false;
            lamSc.vars = nullptr;
            lamSc.count = 0u;
            lamSc.cap = 0u;
            lamSc.filename = (*sc).filename;
            lamSc.loopDepth = 0u;
            lamSc.switchDepth = 0u;
            lamSc.scopeDepth = 0u;
            lamSc.nextGroupId = (*sc).nextGroupId;
            lamSc.deconSelfFields = nullptr;
            lamSc.deconSelfLines = nullptr;
            lamSc.deconSelfCount = 0u;
            lamSc.hadError = false;
            for (bytes p = 0u; p < (*e).as.lambda.paramCount; p++) {
                if (VexScope_findInCurrentScope(&lamSc, (*e).as.lambda.params[p].name)) {
                    vex_err_scope_duplicate_lambda_parameter((*sc).filename, (u32)((*e).as.lambda.params[p].line), VexStr_fromParts((*e).as.lambda.params[p].name.data, (bytes)((i32) (*e).as.lambda.params[p].name.len)));
                    lamSc.hadError = true;
                }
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
            if (VexCheck_isAtomicSlot(sc, op)) {
                VexCheck_exprLivenessImpl(sc, op, true);
            } else {
                VexCheck_exprLivenessImpl(sc, op, false);
            }
            if (op && (*op).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*op).as.lit);
                if (v && ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName)))) {
                    vex_err_final_cannot_mutate_final_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                    (*sc).hadError = true;
                } else if (!v && (*sc).currentFile) {
                    readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                    if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                        vex_err_final_cannot_mutate_final_module_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                        (*sc).hadError = true;
                    }
                }
            } else if (op && (*op).kind == VEX_EXPR_MEMBER) {
                VexCheck_checkFinalMemberMutation(sc, op, (*e).line, (*e).col);
            }
            i64 startConst = 0;
            i64 endConst = 0;
            bool hasStartConst = (*e).as.slice.start &&
                                 VexCheck_evalConstIntWithInits((*e).as.slice.start, nullptr, 0u, &startConst);
            bool hasEndConst = (*e).as.slice.end &&
                               VexCheck_evalConstIntWithInits((*e).as.slice.end, nullptr, 0u, &endConst);
            if (hasStartConst && startConst < 0) {
                vex_err_index_slice_start_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst));
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                vex_err_index_slice_end_bound_cannot_negative((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                vex_err_index_slice_start_bound_exceeds_end((*sc).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) startConst), (i64)((long long) endConst));
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CALL: {
            if ((*e).as.call.isConstructDelegate &&
                (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
                vex_err_scope_construct_delegation_only_valid_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            if ((*sc).loopDepth > 0u && (*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "revalidate")) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                bool isLazyReval = false;
                if (obj && (*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "Lazy")) {
                    isLazyReval = true;
                } else if (obj) {
                    VexInferredType ot = VexCheck_inferType(sc, obj);
                    if (ot.isKnown && !ot.isSlice &&
                        (VexStr_equalsC(ot.name, "lazy") || VexStr_equalsC(ot.name, "Lazy"))) {
                        isLazyReval = true;
                    }
                }
                if (isLazyReval) {
                    vex_warn_w_mem_002_lazy_revalidate_called_inside_loop((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                }
            }
            if ((*sc).loopDepth > 0u && (*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "concat")) {
                readonly VexExpr *obj = (*(*e).as.call.callee).as.member.object;
                bool isStrConcat = false;
                if (obj && (*obj).kind == VEX_EXPR_IDENT && VexStr_equalsC((*obj).as.lit, "String")) {
                    isStrConcat = true;
                } else if (obj) {
                    VexInferredType ot = VexCheck_inferType(sc, obj);
                    if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                        isStrConcat = true;
                    }
                }
                if (isStrConcat) {
                    vex_warn_w_mem_008_string_concatenation_inside_loop_allocates((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr calName = (*(*e).as.call.callee).as.lit;
                VexLocalVar *fnVar = VexScope_find(sc, calName);
                if (fnVar && (*fnVar).isFnVar) {
                    (*fnVar).wasRead = true;
                    if ((*sc).inDiscrete) {
                        vex_err_discrete_cannot_call_function_pointer_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)));
                        (*sc).hadError = true;
                    }
                    if ((*fnVar).isNullKnown) {
                        vex_err_null_calling_provably_null_function_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)));
                        (*sc).hadError = true;
                    }
                    if (!(*fnVar).fnVariadic && (*e).as.call.argCount != (*fnVar).fnParamCount) {
                        vex_err_arity_expects_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)), (bytes)((*fnVar).fnParamCount), (bytes)((*e).as.call.argCount));
                        (*sc).hadError = true;
                    }
                    for (bytes a = 0u; a < (*e).as.call.argCount && a < (*fnVar).fnParamCount; a++) {
                        if ((*fnVar).fnVariadic && a + 1u == (*fnVar).fnParamCount) {
                            break;
                        }
                        VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                        bool pSl = (*fnVar).fnParamSlices ? (*fnVar).fnParamSlices[a] : false;
                        if (at.isKnown && !VexCheck_typesCompatible(sc, (*fnVar).fnParamTypes[a], pSl, at)) {
                            vex_err_arg_type_argument_expects_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*fnVar).name.data, (bytes)((i32) (*fnVar).name.len)), VexStr_fromParts((*fnVar).fnParamTypes[a].data, (bytes)((i32) (*fnVar).fnParamTypes[a].len)), pSl ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    VexCheck_exprLiveness(sc, (*e).as.call.callee);
                    for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                        VexCheck_exprLiveness(sc, (*e).as.call.args[a]);
                    }
                    break;
                }
                if ((*e).as.call.genericArgCount > 0u) {
                    VexCheck_checkGenericArity(sc, calName, (*e).as.call.genericArgCount, (*e).line, (*e).col);
                    VexCheck_checkGenericBounds(sc, calName, (*e).as.call.genericArgs,
                                                (*e).as.call.genericArgCount, (*e).line, (*e).col);
                }
                if (VexStr_equalsC(calName, "Array") && (*e).as.call.argCount == 1u) {
                    i64 arrLen = -1;
                    if (VexCheck_evalConstIntUnwrap((*e).as.call.args[0], &arrLen) && arrLen == 0) {
                        vex_warn_w_mem_007_array_0_allocates_zero_length((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    }
                }
                readonly VexFile *instCls = VexCheck_findClass((*sc).files, (*sc).fileCount, calName);
                bool isBuiltinStateless = !instCls &&
                    !VexScope_find(sc, calName) &&
                    !((*sc).currentFile && VexCheck_findMethod((*sc).currentFile, calName)) &&
                    (VexStr_equalsC(calName, "Object") ||
                     VexStr_equalsC(calName, "Class") ||
                     VexStr_equalsC(calName, "Function") ||
                     VexStr_equalsC(calName, "Console") ||
                     VexStr_equalsC(calName, "System") ||
                     VexStr_equalsC(calName, "Annotation") ||
                     VexStr_equalsC(calName, "Enum") ||
                     VexStr_equalsC(calName, "Array") ||
                     VexStr_equalsC(calName, "UTF8") ||
                     VexStr_equalsC(calName, "Math") ||
                     VexStr_equalsC(calName, "Memory") ||
                     VexStr_equalsC(calName, "ObjC"));
                if (isBuiltinStateless) {
                    vex_err_ctor_class_does_not_allow_any((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(calName.data, (bytes)((i32) calName.len)));
                    (*sc).hadError = true;
                } else if (instCls && (*instCls).isAbstract) {
                    vex_err_abstract_cannot_instantiate_abstract_class((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                    (*sc).hadError = true;
                } else if (instCls && !(*instCls).hasStruct && !(*instCls).isPrimitive &&
                           !VexStr_equalsC(calName, "String") &&
                           !((*sc).currentFile && VexCheck_findMethod((*sc).currentFile, calName))) {
                    vex_err_ctor_class_does_not_allow_any((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                    (*sc).hadError = true;
                } else if (instCls && ((*instCls).hasStruct || (*instCls).isPrimitive)) {
                    bool hasAnyCtor = false;
                    readonly VexMethod *ctor = VexCheck_findConstructOverload(instCls, (*e).as.call.argCount, &hasAnyCtor);
                    if (!ctor && (hasAnyCtor || (*e).as.call.argCount > 0u)) {
                        vex_err_ctor_arity_no_matching_construct_argument((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)), (bytes)((*e).as.call.argCount));
                        (*sc).hadError = true;
                    } else if (ctor) {
                        if ((*sc).currentFile && instCls != (*sc).currentFile) {
                            if ((*ctor).isPrivate) {
                                vex_err_vis_cannot_call_private_constructor((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                (*sc).hadError = true;
                            } else if ((*ctor).isInternal &&
                                       !VexStr_equals((*(*sc).currentFile).packageName, (*instCls).packageName)) {
                                vex_err_vis_cannot_call_internal_constructor_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                (*sc).hadError = true;
                            }
                        }
                        bool ctorHadMismatch = false;
                        for (bytes a = 0u; a < (*e).as.call.argCount && a < (*ctor).paramCount; a++) {
                            if ((*ctor).params[a].isNotNull) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argNull = arg && (*arg).kind == VEX_EXPR_NULL;
                                if (!argNull && arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isNullKnown) {
                                        argNull = true;
                                    }
                                }
                                if (argNull) {
                                    vex_err_null_passing_null_notnull_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*ctor).params[a].name.data, (bytes)((i32) (*ctor).params[a].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            if ((*ctor).params[a].isHandle) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argVarIsHandle = false;
                                if (arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isHandle) {
                                        argVarIsHandle = true;
                                    }
                                }
                                VexInferredType hat = VexCheck_inferType(sc, arg);
                                if (hat.isKnown && !argVarIsHandle && !VexCheck_isHandleType(sc, hat.name, hat.isSlice)) {
                                    vex_err_handle_passing_non_handle_handle_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(hat.name.data, (bytes)((i32) hat.name.len)), hat.isSlice ? "[]" : "", VexStr_fromParts((*ctor).params[a].name.data, (bytes)((i32) (*ctor).params[a].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            VexStr pty = (*ctor).params[a].typeName;
                            if (pty.len > 0u && !VexCheck_isClassGenericParam(instCls, pty)) {
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                if (at.isKnown && !VexCheck_typesCompatible(sc, pty, (*ctor).params[a].isSlice, at) &&
                                    !(!(*ctor).params[a].isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                    ctorHadMismatch = true;
                                    if (VexStr_equalsC(at.name, "null") && !(*ctor).params[a].isSlice &&
                                        VexCheck_isNonNullableScalar(pty)) {
                                        vex_err_null_prim_cannot_pass_null_non_nullable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                                    } else {
                                        vex_err_arg_type_constructor_argument_expects_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), (*ctor).params[a].isSlice ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                                    }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (ctorHadMismatch && (*e).as.call.argCount >= 2u && (*e).as.call.argCount == (*ctor).paramCount &&
                            (*ctor).paramCount <= 16u) {
                            bool usedParam[16];
                            memset(usedParam, 0, sizeof(usedParam));
                            bool permOk = true;
                            for (bytes a = 0u; a < (*e).as.call.argCount; a++) {
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                bool matched = false;
                                for (bytes p = 0u; p < (*ctor).paramCount; p++) {
                                    if (usedParam[p]) {
                                        continue;
                                    }
                                    VexStr pty = (*ctor).params[p].typeName;
                                    if (pty.len == 0u || VexCheck_isClassGenericParam(instCls, pty) ||
                                        !at.isKnown ||
                                        VexCheck_typesCompatible(sc, pty, (*ctor).params[p].isSlice, at) ||
                                        (!(*ctor).params[p].isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                        usedParam[p] = true;
                                        matched = true;
                                        break;
                                    }
                                }
                                if (!matched) {
                                    permOk = false;
                                    break;
                                }
                            }
                            if (permOk) {
                                vex_err_ctor_order_arguments_out_order((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*instCls).className.data, (bytes)((i32) (*instCls).className.len)));
                            }
                        }
                    }
                }
            }
            if ((*sc).inHotcode && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr cal = (*(*e).as.call.callee).as.lit;
                    if (VexStr_equalsC(cal, "String")) {
                        vex_err_hot_cannot_allocate_string_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(cal, "Array")) {
                        vex_err_hot_cannot_allocate_array_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    }
                    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                    if (targetCls && (*targetCls).hasStruct && !(*targetCls).isPrimitive) {
                        vex_err_hot_cannot_allocate_inside_hotcode_function((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*targetCls).className.data, (bytes)((i32) (*targetCls).className.len)));
                        (*sc).hadError = true;
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr objLit = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr fldLit = (*(*e).as.call.callee).as.member.field;
                    if (VexStr_equalsC(objLit, "Console") &&
                        (VexStr_equalsC(fldLit, "print") || VexStr_equalsC(fldLit, "printf") ||
                         VexStr_equalsC(fldLit, "throw") || VexStr_equalsC(fldLit, "readLine"))) {
                        vex_err_hot_cannot_call_console_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "Array") &&
                               (VexStr_equalsC(fldLit, "copy") || VexStr_equalsC(fldLit, "filter"))) {
                        vex_err_hot_cannot_call_allocating_array_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "UTF8") &&
                               (VexStr_equalsC(fldLit, "fromString") || VexStr_equalsC(fldLit, "toString"))) {
                        vex_err_hot_cannot_call_allocating_utf8_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(fldLit.data, (bytes)((i32) fldLit.len)));
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "String") && VexStr_equalsC(fldLit, "parse")) {
                        vex_err_hot_cannot_call_allocating_string_parse((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                        (*sc).hadError = true;
                    }
                }
            }
            if ((*e).as.call.callee &&
                (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                (*(*e).as.call.callee).as.member.object &&
                (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Console") &&
                VexStr_equalsC((*(*e).as.call.callee).as.member.field, "printf")) {
                VexCheck_checkPrintfCall(sc, e);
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
                        if (cls && (*e).as.call.genericArgCount > 0u) {
                            VexCheck_checkGenericArity(sc, (*cls).className, (*e).as.call.genericArgCount, (*e).line, (*e).col);
                            VexCheck_checkGenericBounds(sc, (*cls).className, (*e).as.call.genericArgs,
                                                        (*e).as.call.genericArgCount, (*e).line, (*e).col);
                        }
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr calLit = (*(*e).as.call.callee).as.lit;
                    if (VexCheck_classHasExternFn((*sc).currentFile, calLit)) {
                        if ((*sc).inDiscrete) {
                            vex_err_discrete_cannot_call_extern_host_function((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(calLit.data, (bytes)((i32) calLit.len)));
                            (*sc).hadError = true;
                        }
                    } else {
                        cls = (*sc).currentFile;
                        mname = calLit;
                    }
                }
                if (cls && mname.len > 0u) {
                    readonly VexFile *ownerCls = cls;
                    bool isAmbig = false;
                    readonly VexMethod *m = VexCheck_findMethodOverloadEx(sc, ownerCls, mname,
                                                                          (*e).as.call.args, (*e).as.call.argCount,
                                                                          &isAmbig);
                    for (u32 hop = 0u; !m && ownerCls && (*ownerCls).parentName.len > 0u && hop < 16u; hop++) {
                        ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*ownerCls).parentName);
                        if (ownerCls) {
                            m = VexCheck_findMethodOverloadEx(sc, ownerCls, mname,
                                                              (*e).as.call.args, (*e).as.call.argCount,
                                                              &isAmbig);
                        }
                    }
                    if (isAmbig) {
                        vex_err_overload_ambiguous_call((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts(mname.data, (bytes)((i32) mname.len)));
                        (*sc).hadError = true;
                    }
                    if (!m && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                        !VexCheck_classHasExternFn(cls, mname) &&
                        !((*cls).enumCount > 0u && VexStr_equalsC(mname, "name")) &&
                        !(VexStr_equalsC((*cls).className, "Array") && VexStr_equalsC(mname, "copy")) &&
                        !(VexStr_equalsC((*cls).className, "Class") && VexStr_equalsC(mname, "equals"))) {
                        vex_err_method_unknown_method_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts(mname.data, (bytes)((i32) mname.len)));
                        (*sc).hadError = true;
                    }
                    if (m) {
                        if ((*sc).inDiscrete) {
                            bool isGpuIntrinsic = ((*m).isIntrinsic && (
                                ((VexStr_equalsC((*ownerCls).className, "F16") ||
                                  VexStr_equalsC((*ownerCls).className, "F32") ||
                                  VexStr_equalsC((*ownerCls).className, "F64")) &&
                                 (VexStr_equalsC((*m).name, "toBits") || VexStr_equalsC((*m).name, "fromBits"))) ||
                                (VexStr_equalsC((*ownerCls).className, "Object") &&
                                 (VexStr_equalsC((*m).name, "size") || VexStr_equalsC((*m).name, "align"))))) ||
                                (VexStr_equalsC((*ownerCls).className, "Array") &&
                                 VexStr_equalsC((*m).name, "length"));
                            if (m == (*sc).currentMethod) {
                                vex_err_discrete_recursive_call_forbidden_inside_discrete((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            } else if (!(*m).isDiscrete && !(*ownerCls).isDiscrete && !isGpuIntrinsic) {
                                vex_err_discrete_cannot_call_non_discrete_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            } else if ((*sc).currentMethod && !(*m).isIntrinsic && !(*m).isAbstract) {
                                readonly VexMethod *visited[64];
                                bytes visitCount = 1u;
                                visited[0] = m;
                                if (VexCheck_stmtsReachMethod((*sc).files, (*sc).fileCount, ownerCls,
                                                              (*m).body, (*m).bodyCount,
                                                              (*sc).currentMethod, visited, &visitCount)) {
                                    vex_err_discrete_mutual_recursion_cycle_involving_forbidden((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if ((*ownerCls).hasVariadicGeneric && (*m).isVariadic && (*m).paramCount > 0u &&
                            (*m).params[(*m).paramCount - 1u].isVariadic && (*e).as.call.argCount >= 1u &&
                            (*e).as.call.args[0] && (*(*e).as.call.args[0]).kind == VEX_EXPR_IDENT) {
                            VexLocalVar *recvVar = VexScope_find(sc, (*(*e).as.call.args[0]).as.lit);
                            if (recvVar && (*recvVar).genericArgCount > 0u) {
                                bytes packPassed = (*e).as.call.argCount - 1u;
                                if (packPassed != (*recvVar).genericArgCount) {
                                    vex_err_arity_expects_pack_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*ownerCls).className.data, (bytes)((i32) (*ownerCls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), (bytes)((*recvVar).genericArgCount), (bytes)(packPassed));
                                    (*sc).hadError = true;
                                } else {
                                    for (bytes pk = 0u; pk < packPassed; pk++) {
                                        VexStr expTy = (*recvVar).genericArgs[pk];
                                        bool expSlice = false;
                                        if (expTy.len >= 2u && expTy.data[expTy.len - 2u] == '[' && expTy.data[expTy.len - 1u] == ']') {
                                            expTy.len = expTy.len - 2u;
                                            expSlice = true;
                                        }
                                        VexInferredType gotTy = VexCheck_inferType(sc, (*e).as.call.args[pk + 1u]);
                                        if (gotTy.isKnown && !VexCheck_typesCompatible(sc, expTy, expSlice, gotTy)) {
                                            vex_err_arg_type_argument_expects_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(pk + 2u), VexStr_fromParts((*ownerCls).className.data, (bytes)((i32) (*ownerCls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(expTy.data, (bytes)((i32) expTy.len)), expSlice ? "[]" : "", VexStr_fromParts(gotTy.name.data, (bytes)((i32) gotTy.name.len)), gotTy.isSlice ? "[]" : "");
                                            (*sc).hadError = true;
                                        }
                                    }
                                }
                            }
                        }
                        if ((*sc).inHotcode && !(*m).isHotcode && !(*m).isIntrinsic && !(*m).isAbstract &&
                            VexCheck_stmtsAllocate((*sc).files, (*sc).fileCount, ownerCls, (*m).body, (*m).bodyCount, 0u)) {
                            vex_err_hot_cannot_call_allocating_method_inside((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                            (*sc).hadError = true;
                        }
                        if (ownerCls != (*sc).currentFile) {
                            if ((*m).isPrivate) {
                                vex_err_vis_cannot_call_private_method((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            } else if ((*m).isInternal && (*sc).currentFile &&
                                       !VexStr_equals((*(*sc).currentFile).packageName, (*ownerCls).packageName)) {
                                vex_err_vis_cannot_call_internal_method_another((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)));
                                (*sc).hadError = true;
                            }
                        }
                        if (!(*m).isVariadic && (*e).as.call.argCount != (*m).paramCount) {
                            if ((*m).paramCount > 0u &&
                                (*m).params[(*m).paramCount - 1u].isSlice &&
                                (*e).as.call.argCount > (*m).paramCount) {
                                VexStr sliceTy = (*m).params[(*m).paramCount - 1u].typeName;
                                vex_err_varargs_view_expects_view_parameter_not_unbundled((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(sliceTy.data, (bytes)((i32) sliceTy.len)));
                            } else {
                                vex_err_arity_expects_argument_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), (bytes)((*m).paramCount), (bytes)((*e).as.call.argCount));
                            }
                            (*sc).hadError = true;
                        } else if ((*m).isVariadic && (*m).paramCount > 0u &&
                                   (*e).as.call.argCount + 1u < (*m).paramCount) {
                            vex_err_arity_expects_least_argument_got((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), (bytes)((*m).paramCount - 1u), (bytes)((*e).as.call.argCount));
                            (*sc).hadError = true;
                        }
                        for (bytes a = 0u; a < (*e).as.call.argCount && a < (*m).paramCount; a++) {
                            if ((*m).params[a].isVariadic) {
                                break;
                            }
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
                                    vex_err_null_passing_null_notnull_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*m).params[a].name.data, (bytes)((i32) (*m).params[a].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            if ((*m).params[a].isHandle) {
                                readonly VexExpr *arg = (*e).as.call.args[a];
                                bool argVarIsHandle = false;
                                if (arg && (*arg).kind == VEX_EXPR_IDENT) {
                                    VexLocalVar *av = VexScope_find(sc, (*arg).as.lit);
                                    if (av && (*av).isHandle) {
                                        argVarIsHandle = true;
                                    }
                                }
                                VexInferredType hat = VexCheck_inferType(sc, arg);
                                if (hat.isKnown && !argVarIsHandle && !VexCheck_isHandleType(sc, hat.name, hat.isSlice)) {
                                    vex_err_handle_passing_non_handle_handle_parameter((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(hat.name.data, (bytes)((i32) hat.name.len)), hat.isSlice ? "[]" : "", VexStr_fromParts((*m).params[a].name.data, (bytes)((i32) (*m).params[a].name.len)));
                                    (*sc).hadError = true;
                                }
                            }
                            VexStr pty = (*m).params[a].typeName;
                            if (pty.len > 0u && !VexCheck_isClassGenericParam(ownerCls, pty)) {
                                VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                                if (at.isKnown && !VexCheck_typesCompatible(sc, pty, (*m).params[a].isSlice, at) &&
                                    !(!(*m).params[a].isSlice && !at.isSlice && VexCheck_isSubclassOf(sc, at.name, pty))) {
                                    if ((*m).params[a].isSlice && !at.isSlice &&
                                        VexCheck_typesCompatible(sc, pty, false, at)) {
                                        vex_err_varargs_view_argument_expects_view_got_single((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)));
                                    } else {
                                        vex_err_arg_type_argument_expects_got_file_line_col((*sc).filename, (u32)((*e).line), (u32)((*e).col), (bytes)(a + 1u), VexStr_fromParts((*cls).className.data, (bytes)((i32) (*cls).className.len)), VexStr_fromParts((*m).name.data, (bytes)((i32) (*m).name.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), (*m).params[a].isSlice ? "[]" : "", VexStr_fromParts(at.name.data, (bytes)((i32) at.name.len)), at.isSlice ? "[]" : "");
                                    }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        for (bytes a = 0u; a < (*e).as.call.argCount && a < (*m).paramCount; a++) {
                            VexExpr *arg = (*e).as.call.args[a];
                            if (arg && (*arg).kind == VEX_EXPR_LAMBDA && (*m).params[a].isFnParam) {
                                for (bytes p = 0u; p < (*arg).as.lambda.paramCount && p < (*m).params[a].fnParamCount; p++) {
                                    if ((*arg).as.lambda.params[p].typeName.len == 0u) {
                                        (*arg).as.lambda.params[p].typeName = (*m).params[a].fnParamTypes[p];
                                    }
                                }
                                if ((*arg).as.lambda.returnType.len == 0u && (*m).params[a].fnReturnType.len > 0u) {
                                    (*arg).as.lambda.returnType = (*m).params[a].fnReturnType;
                                }
                            }
                        }
                    }
                    if (VexStr_equalsC((*cls).className, "Array") && (*e).as.call.argCount == 2u &&
                        (VexStr_equalsC(mname, "filter") || VexStr_equalsC(mname, "forEach") ||
                         VexStr_equalsC(mname, "any") || VexStr_equalsC(mname, "all") ||
                         VexStr_equalsC(mname, "count"))) {
                        VexExpr *lamArg = (*e).as.call.args[1];
                        if (lamArg && (*lamArg).kind == VEX_EXPR_LAMBDA) {
                            VexInferredType srcTy = VexCheck_inferType(sc, (*e).as.call.args[0]);
                            if (srcTy.isKnown && srcTy.isSlice) {
                                if ((*lamArg).as.lambda.paramCount == 1u &&
                                    (*lamArg).as.lambda.params[0].typeName.len == 0u) {
                                    (*lamArg).as.lambda.params[0].typeName = srcTy.name;
                                    (*lamArg).as.lambda.params[0].isSlice = false;
                                }
                                if ((*lamArg).as.lambda.returnType.len == 0u) {
                                    (*lamArg).as.lambda.returnType = VexStr_fromC(
                                        VexStr_equalsC(mname, "forEach") ? "fn" : "bool");
                                }
                            }
                        }
                    }
                }
            }
            bool prevCallee = (*sc).inCallCallee;
            (*sc).inCallCallee = true;
            VexCheck_exprLiveness(sc, (*e).as.call.callee);
            (*sc).inCallCallee = prevCallee;
            bool isObjAddrCall = (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                                 (*(*e).as.call.callee).as.member.object &&
                                 (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                                 VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Object") &&
                                 VexStr_equalsC((*(*e).as.call.callee).as.member.field, "address");
            if (isObjAddrCall && (*e).as.call.argCount == 1u && (*e).as.call.args[0]) {
                VexExprKind ak = (*(*e).as.call.args[0]).kind;
                if (ak != VEX_EXPR_IDENT && ak != VEX_EXPR_MEMBER && ak != VEX_EXPR_INDEX &&
                    ak != VEX_EXPR_STRING && ak != VEX_EXPR_SELF) {
                    vex_err_addr_object_address_requires_addressable_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
            }
            bool isFnMetaCall = (*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                                (*(*e).as.call.callee).as.member.object &&
                                (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT &&
                                VexStr_equalsC((*(*(*e).as.call.callee).as.member.object).as.lit, "Function");
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (isFnMetaCall && i == 0u && (*e).as.call.args[i]) {
                    VexExprKind ak = (*(*e).as.call.args[i]).kind;
                    if (ak == VEX_EXPR_IDENT) {
                        VexLocalVar *fv = VexScope_find(sc, (*(*e).as.call.args[i]).as.lit);
                        if (fv) {
                            (*fv).wasRead = true;
                        }
                        continue;
                    }
                }
                VexCheck_exprLiveness(sc, (*e).as.call.args[i]);
            }
            break;
        }

        case VEX_EXPR_UNARY:
            VexCheck_exprLiveness(sc, (*e).as.unary.operand);
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                readonly VexExpr *op = (*e).as.unary.operand;
                if (op && (*op).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*op).as.lit);
                    if (v && ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName)))) {
                        vex_err_final_cannot_mutate_final_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        (*sc).hadError = true;
                    } else if (!v && (*sc).currentFile) {
                        readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                        if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                            vex_err_final_cannot_mutate_final_module_variable((*sc).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                            (*sc).hadError = true;
                        }
                    }
                } else if (op && (*op).kind == VEX_EXPR_MEMBER) {
                    VexCheck_checkFinalMemberMutation(sc, op, (*e).line, (*e).col);
                }
            }
            VexCheck_checkUnaryOp(sc, e);
            break;

        case VEX_EXPR_BINARY:
            VexCheck_exprLiveness(sc, (*e).as.binary.left);
            VexCheck_exprLiveness(sc, (*e).as.binary.right);
            if ((*sc).inHotcode && (*e).as.binary.op == VEX_TOK_PLUS) {
                VexInferredType lt = VexCheck_inferType(sc, (*e).as.binary.left);
                VexInferredType rt = VexCheck_inferType(sc, (*e).as.binary.right);
                if ((lt.isKnown && !lt.isSlice && VexStr_equalsC(lt.name, "string")) ||
                    (rt.isKnown && !rt.isSlice && VexStr_equalsC(rt.name, "string"))) {
                    vex_err_hot_cannot_concatenate_strings_inside_hotcode((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.binary.op == VEX_TOK_EQ || (*e).as.binary.op == VEX_TOK_NEQ) {
                bool lClass = VexCheck_isClassInstanceExpr(sc, (*e).as.binary.left);
                bool rClass = VexCheck_isClassInstanceExpr(sc, (*e).as.binary.right);
                if (lClass && rClass) {
                    vex_err_eq_cannot_compare_class_instances_use((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                    (*sc).hadError = true;
                }
            }
            VexCheck_checkBinaryOp(sc, e);
            break;

        case VEX_EXPR_STRING:
            if ((*sc).inDiscrete) {
                vex_err_discrete_string_literals_forbidden_inside_discrete((*sc).filename, (u32)((*e).line), (u32)((*e).col));
                (*sc).hadError = true;
            }
            break;

        default:
            break;
    }
}

static bool VexCheck_caseMatchesEnumVariant(readonly VexExpr *val, VexStr enumName, VexStr variantName)
{
    if (!val || (*val).kind != VEX_EXPR_MEMBER || !(*val).as.member.object) {
        return false;
    }
    if (!VexStr_equals((*val).as.member.field, variantName)) {
        return false;
    }
    readonly VexExpr *obj = (*val).as.member.object;
    if ((*obj).kind == VEX_EXPR_IDENT && VexStr_equals((*obj).as.lit, enumName)) {
        return true;
    }
    if ((*obj).kind == VEX_EXPR_MEMBER && VexStr_equals((*obj).as.member.field, enumName)) {
        return true;
    }
    return false;
}

static bool VexCheck_isConstCaseExpr(readonly VexScope *sc, readonly VexExpr *val)
{
    if (!val) {
        return false;
    }
    i64 tmp = 0;
    if (VexCheck_evalConstInt(val, &tmp)) {
        return true;
    }
    if ((*val).kind == VEX_EXPR_CHAR || (*val).kind == VEX_EXPR_BOOL || (*val).kind == VEX_EXPR_STRING) {
        return true;
    }
    if ((*val).kind == VEX_EXPR_MEMBER && (*val).as.member.object) {
        readonly VexExpr *obj = (*val).as.member.object;
        if ((*obj).kind == VEX_EXPR_IDENT) {
            if (VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.lit)) {
                return true;
            }
            readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*obj).as.lit);
            if (cls) {
                readonly VexModuleVar *mv = VexCheck_findModVar(cls, (*val).as.member.field);
                if (mv && (*mv).isFinal) {
                    return true;
                }
            }
        } else if ((*obj).kind == VEX_EXPR_MEMBER) {
            if (VexCheck_findEnum((*sc).files, (*sc).fileCount, (*obj).as.member.field)) {
                return true;
            }
        }
    }
    return false;
}

static bool VexCheck_caseValuesEqual(readonly VexExpr *v1, readonly VexExpr *v2)
{
    if (!v1 || !v2) {
        return false;
    }
    i64 i1 = 0;
    i64 i2 = 0;
    if (VexCheck_evalConstInt(v1, &i1) && VexCheck_evalConstInt(v2, &i2) && i1 == i2) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_MEMBER && (*v2).kind == VEX_EXPR_MEMBER &&
        (*v1).as.member.object && (*v2).as.member.object &&
        (*(*v1).as.member.object).kind == VEX_EXPR_IDENT &&
        (*(*v2).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equals((*(*v1).as.member.object).as.lit, (*(*v2).as.member.object).as.lit) &&
        VexStr_equals((*v1).as.member.field, (*v2).as.member.field)) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_CHAR && (*v2).kind == VEX_EXPR_CHAR &&
        VexStr_equals((*v1).as.lit, (*v2).as.lit)) {
        return true;
    }
    if ((*v1).kind == VEX_EXPR_STRING && (*v2).kind == VEX_EXPR_STRING &&
        VexStr_equals((*v1).as.lit, (*v2).as.lit)) {
        return true;
    }
    return false;
}

static fn VexCheck_switchExhaustive(VexScope *sc, readonly VexStmt *s)
{
    VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
    bool isStrSw = swTy.isKnown && !swTy.isSlice && VexStr_equalsC(swTy.name, "string");
    readonly VexEnumDecl *ed = (swTy.isKnown && !swTy.isSlice && swTy.name.len > 0u)
                                   ? VexCheck_findEnum((*sc).files, (*sc).fileCount, swTy.name)
                                   : nullptr;
    bytes defaultCount = 0u;
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            defaultCount = defaultCount + 1u;
            if (defaultCount > 1u) {
                vex_err_dup_case_duplicate_default_arm_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            }
            continue;
        }
        for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
            readonly VexExpr *v1 = (*s).as.switchStmt.cases[c].values[vi];
            if (v1 && !VexCheck_isConstCaseExpr(sc, v1)) {
                vex_err_switch_case_label_must_compile_time((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            } else if (v1 && isStrSw && (*v1).kind != VEX_EXPR_STRING) {
                vex_err_switch_case_label_string_switch_must((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                (*sc).hadError = true;
            } else if (v1 && swTy.isKnown && !swTy.isSlice && !VexStr_equalsC(swTy.name, "any")) {
                VexInferredType caseTy = VexCheck_inferType(sc, v1);
                if (caseTy.isKnown && !VexCheck_typesCompatible(sc, swTy.name, false, caseTy)) {
                    bool isEnumErr = ed != nullptr || VexCheck_isEnumType(sc, caseTy.name);
                    if (isEnumErr) { vex_err_enum_case_label_type_does_not((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line), VexStr_fromParts(caseTy.name.data, (bytes)((i32) caseTy.name.len)), caseTy.isSlice ? "[]" : "", VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len))); } else { vex_err_switch_case_label_type_does_not((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line), VexStr_fromParts(caseTy.name.data, (bytes)((i32) caseTy.name.len)), caseTy.isSlice ? "[]" : "", VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len))); }
                    (*sc).hadError = true;
                }
            }
            for (bytes vj = vi + 1u; vj < (*s).as.switchStmt.cases[c].valueCount; vj++) {
                readonly VexExpr *v2 = (*s).as.switchStmt.cases[c].values[vj];
                if (VexCheck_caseValuesEqual(v1, v2)) {
                    vex_err_dup_case_duplicate_case_label_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[c].line));
                    (*sc).hadError = true;
                }
            }
            for (bytes k = c + 1u; k < (*s).as.switchStmt.caseCount; k++) {
                if ((*s).as.switchStmt.cases[k].isDefault) {
                    continue;
                }
                for (bytes vj = 0u; vj < (*s).as.switchStmt.cases[k].valueCount; vj++) {
                    readonly VexExpr *v2 = (*s).as.switchStmt.cases[k].values[vj];
                    if (VexCheck_caseValuesEqual(v1, v2)) {
                        vex_err_dup_case_duplicate_case_label_switch((*sc).filename, (u32)((*s).as.switchStmt.cases[k].line));
                        (*sc).hadError = true;
                    }
                }
            }
        }
    }

    if (!ed) {
        return;
    }
    if (defaultCount > 0u) {
        return;
    }
    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
        VexStr vname = (*ed).variants[vi];
        bool covered = false;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            for (bytes k = 0u; k < (*s).as.switchStmt.cases[c].valueCount; k++) {
                readonly VexExpr *val = (*s).as.switchStmt.cases[c].values[k];
                if (VexCheck_caseMatchesEnumVariant(val, (*ed).name, vname)) {
                    covered = true;
                    break;
                }
            }
            if (covered) {
                break;
            }
        }
        if (!covered) {
            vex_err_switch_non_exhaustive_switch_enum_missing((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*ed).name.data, (bytes)((i32) (*ed).name.len)), VexStr_fromParts((*ed).name.data, (bytes)((i32) (*ed).name.len)), VexStr_fromParts(vname.data, (bytes)((i32) vname.len)));
            (*sc).hadError = true;
        }
    }
}

static bool VexCheck_isSystemCrashCall(readonly VexExpr *e)
{
    if (!e || (*e).kind != VEX_EXPR_CALL || !(*e).as.call.callee) {
        return false;
    }
    readonly VexExpr *cal = (*e).as.call.callee;
    if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
        (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
        VexStr_equalsC((*(*cal).as.member.object).as.lit, "System") &&
        VexStr_equalsC((*cal).as.member.field, "crash")) {
        return true;
    }
    return false;
}

static bool VexCheck_switchCoversAll(VexScope *sc, readonly VexStmt *s)
{
    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
        if ((*s).as.switchStmt.cases[c].isDefault) {
            return true;
        }
    }
    if (!sc) {
        return false;
    }
    VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
    if (!swTy.isKnown || swTy.isSlice || swTy.name.len == 0u) {
        return false;
    }
    readonly VexEnumDecl *ed = VexCheck_findEnum((*sc).files, (*sc).fileCount, swTy.name);
    if (!ed || (*ed).variantCount == 0u) {
        return false;
    }
    for (bytes vi = 0u; vi < (*ed).variantCount; vi++) {
        bool covered = false;
        for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
            for (bytes k = 0u; k < (*s).as.switchStmt.cases[c].valueCount; k++) {
                readonly VexExpr *val = (*s).as.switchStmt.cases[c].values[k];
                if (VexCheck_caseMatchesEnumVariant(val, (*ed).name, (*ed).variants[vi])) {
                    covered = true;
                    break;
                }
            }
            if (covered) {
                break;
            }
        }
        if (!covered) {
            return false;
        }
    }
    return true;
}

static bool VexCheck_stmtsHasBreak(VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_BREAK:
                return true;
            case VEX_STMT_IF:
                if (VexCheck_stmtsHasBreak((*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount) ||
                    VexCheck_stmtsHasBreak((*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_stmtsAlwaysExit(VexScope *sc, VexStmt *readonly *stmts, bytes count, bool allowLoopCtrl)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_RETURN:
                return true;
            case VEX_STMT_BREAK:
                if (allowLoopCtrl) {
                    return true;
                }
                break;
            case VEX_STMT_CONTINUE:
                if (allowLoopCtrl) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if ((*s).as.ifStmt.elseCount > 0u &&
                    VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, allowLoopCtrl) &&
                    VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, allowLoopCtrl)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if ((*s).as.whileStmt.cond && (*(*s).as.whileStmt.cond).kind == VEX_EXPR_BOOL &&
                    (*(*s).as.whileStmt.cond).as.boolVal &&
                    !VexCheck_stmtsHasBreak((*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C:
                if (!(*s).as.forC.cond &&
                    !VexCheck_stmtsHasBreak((*s).as.forC.body, (*s).as.forC.bodyCount)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                if ((*s).as.switchStmt.caseCount > 0u && VexCheck_switchCoversAll(sc, s)) {
                    bool allExit = true;
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (!VexCheck_stmtsAlwaysExit(sc, (*s).as.switchStmt.cases[c].body,
                                                      (*s).as.switchStmt.cases[c].bodyCount, allowLoopCtrl)) {
                            allExit = false;
                            break;
                        }
                    }
                    if (allExit) {
                        return true;
                    }
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_exprCallsMethod(VexScope *sc, readonly VexExpr *e, VexStr clsName, readonly VexMethod *selfMeth)
{
    if (!e || !selfMeth) {
        return false;
    }
    VexStr methName = (*selfMeth).name;
    switch ((*e).kind) {
        case VEX_EXPR_CALL:
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                bool nameMatch = ((*cal).kind == VEX_EXPR_IDENT && VexStr_equals((*cal).as.lit, methName)) ||
                                 ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object &&
                                  (*(*cal).as.member.object).kind == VEX_EXPR_IDENT &&
                                  VexStr_equals((*(*cal).as.member.object).as.lit, clsName) &&
                                  VexStr_equals((*cal).as.member.field, methName));
                if (nameMatch) {
                    readonly VexMethod *target = VexCheck_findMethodOverload(
                        sc, (*sc).currentFile, methName,
                        (*e).as.call.args, (*e).as.call.argCount);
                    if (target == selfMeth) {
                        return true;
                    }
                }
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprCallsMethod(sc, (*e).as.call.args[i], clsName, selfMeth)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_BINARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.binary.left, clsName, selfMeth) ||
                   VexCheck_exprCallsMethod(sc, (*e).as.binary.right, clsName, selfMeth);
        case VEX_EXPR_UNARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.unary.operand, clsName, selfMeth);
        case VEX_EXPR_CAST:
            return VexCheck_exprCallsMethod(sc, (*e).as.cast.operand, clsName, selfMeth);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprCallsMethod(sc, (*e).as.ternary.cond, clsName, selfMeth);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprCallsMethod(sc, (*e).as.viewLit.items[i], clsName, selfMeth)) {
                    return true;
                }
            }
            return false;
        default:
            return false;
    }
}

static bool VexCheck_hasUnconditionalSelfRec(VexScope *sc, VexStr clsName, readonly VexMethod *selfMeth,
                                             VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_RETURN:
                return VexCheck_exprCallsMethod(sc, (*s).as.ret.value, clsName, selfMeth);
            case VEX_STMT_BREAK:
            case VEX_STMT_CONTINUE:
            case VEX_STMT_IF:
            case VEX_STMT_SWITCH:
            case VEX_STMT_WHILE:
            case VEX_STMT_FOR_C:
            case VEX_STMT_FOR_IN:
                return false;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    return false;
                }
                if (VexCheck_exprCallsMethod(sc, (*s).as.exprStmt.expr, clsName, selfMeth)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprCallsMethod(sc, (*s).as.varDecl.init, clsName, selfMeth)) {
                    return true;
                }
                break;
            case VEX_STMT_ASSIGN:
                if (VexCheck_exprCallsMethod(sc, (*s).as.assign.value, clsName, selfMeth)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_isAssignOp(VexTokenKind op)
{
    switch (op) {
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

static bool VexCheck_isUnsignedIntType(VexStr ty)
{
    return VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "u16") ||
           VexStr_equalsC(ty, "u32") || VexStr_equalsC(ty, "u64") ||
           VexStr_equalsC(ty, "u128") || VexStr_equalsC(ty, "bytes");
}

static bool VexCheck_exprRefsUnsignedInit(readonly VexExpr *e, readonly VexForInitVar *inits, bytes initCount)
{
    if (!e || !inits) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT:
            for (bytes k = 0u; k < initCount; k++) {
                if (VexStr_equals(inits[k].varName, (*e).as.lit)) {
                    return VexCheck_isUnsignedIntType(inits[k].typeName);
                }
            }
            return false;
        case VEX_EXPR_UNARY:
            return VexCheck_exprRefsUnsignedInit((*e).as.unary.operand, inits, initCount);
        case VEX_EXPR_BINARY:
            return VexCheck_exprRefsUnsignedInit((*e).as.binary.left, inits, initCount) ||
                   VexCheck_exprRefsUnsignedInit((*e).as.binary.right, inits, initCount);
        default:
            return false;
    }
}

static bool VexCheck_evalConstIntWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                           bytes initCount, i64 *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_INT) {
        return VexCheck_evalConstInt(e, outVal);
    }
    if ((*e).kind == VEX_EXPR_IDENT && inits) {
        for (bytes k = 0u; k < initCount; k++) {
            if (VexStr_equals(inits[k].varName, (*e).as.lit)) {
                if (!inits[k].init) {
                    return false;
                }
                i64 v = 0;
                if (!VexCheck_evalConstIntWithInits(inits[k].init, inits, k, &v)) {
                    return false;
                }
                if (VexCheck_isUnsignedIntType(inits[k].typeName) && v < 0) {
                    return false;
                }
                *outVal = v;
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_UNARY) {
        i64 inner = 0;
        if (!VexCheck_evalConstIntWithInits((*e).as.unary.operand, inits, initCount, &inner)) {
            return false;
        }
        if ((*e).as.unary.op == VEX_TOK_MINUS) {
            if (inner == INT64_MIN) {
                return false;
            }
            *outVal = -inner;
            return true;
        }
        if ((*e).as.unary.op == VEX_TOK_PLUS) {
            *outVal = inner;
            return true;
        }
        if ((*e).as.unary.op == VEX_TOK_TILDE) {
            if (VexCheck_exprRefsUnsignedInit((*e).as.unary.operand, inits, initCount)) {
                return false;
            }
            *outVal = ~inner;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        i64 lv = 0;
        i64 rv = 0;
        if (!VexCheck_evalConstIntWithInits((*e).as.binary.left, inits, initCount, &lv) ||
            !VexCheck_evalConstIntWithInits((*e).as.binary.right, inits, initCount, &rv)) {
            return false;
        }
        VexTokenKind op = (*e).as.binary.op;
        if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR) {
            if (lv < (i64) INT32_MIN || lv > (i64) INT32_MAX ||
                rv < (i64) INT32_MIN || rv > (i64) INT32_MAX) {
                return false;
            }
            u64 ul = (u64) lv;
            u64 ur = (u64) rv;
            u64 ures = 0u;
            if (op == VEX_TOK_PLUS) {
                ures = ul + ur;
            } else if (op == VEX_TOK_MINUS) {
                ures = ul - ur;
            } else {
                ures = ul * ur;
            }
            i64 res = (i64) ures;
            bool hasUnsigned = VexCheck_exprRefsUnsignedInit((*e).as.binary.left, inits, initCount) ||
                               VexCheck_exprRefsUnsignedInit((*e).as.binary.right, inits, initCount);
            if (hasUnsigned) {
                if (res < 0 || res > (i64) INT32_MAX) {
                    return false;
                }
            } else if (res < (i64) INT32_MIN || res > (i64) INT32_MAX) {
                return false;
            }
            *outVal = res;
            return true;
        }
        if (op == VEX_TOK_SLASH) {
            if (rv == 0 || (lv == INT64_MIN && rv == -1)) {
                return false;
            }
            *outVal = lv / rv;
            return true;
        }
        if (op == VEX_TOK_PERCENT) {
            if (rv == 0 || (lv == INT64_MIN && rv == -1)) {
                return false;
            }
            *outVal = lv % rv;
            return true;
        }
        if (op == VEX_TOK_AMP) {
            *outVal = lv & rv;
            return true;
        }
        if (op == VEX_TOK_PIPE) {
            *outVal = lv | rv;
            return true;
        }
        if (op == VEX_TOK_CARET) {
            *outVal = lv ^ rv;
            return true;
        }
        if (op == VEX_TOK_SHL) {
            if (rv < 0 || rv >= 31 || lv < 0) {
                return false;
            }
            *outVal = (i64) ((u64) lv << (u32) rv);
            return true;
        }
        if (op == VEX_TOK_SHR) {
            if (rv < 0 || rv >= 31 || lv < 0) {
                return false;
            }
            *outVal = lv >> rv;
            return true;
        }
    }
    return false;
}

static bool VexCheck_evalConstBoolWithInits(readonly VexExpr *e, readonly VexForInitVar *inits,
                                            bytes initCount, bool *outVal)
{
    if (!e || !outVal) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_BOOL) {
        *outVal = (*e).as.boolVal;
        return true;
    }
    if ((*e).kind == VEX_EXPR_UNARY && (*e).as.unary.op == VEX_TOK_BANG) {
        bool inner = false;
        if (VexCheck_evalConstBoolWithInits((*e).as.unary.operand, inits, initCount, &inner)) {
            *outVal = !inner;
            return true;
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        VexTokenKind op = (*e).as.binary.op;
        if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ ||
            op == VEX_TOK_LT || op == VEX_TOK_LTE ||
            op == VEX_TOK_GT || op == VEX_TOK_GTE) {
            i64 lv = 0;
            i64 rv = 0;
            if (VexCheck_evalConstIntWithInits((*e).as.binary.left, inits, initCount, &lv) &&
                VexCheck_evalConstIntWithInits((*e).as.binary.right, inits, initCount, &rv)) {
                bool hasUnsigned = VexCheck_exprRefsUnsignedInit((*e).as.binary.left, inits, initCount) ||
                                   VexCheck_exprRefsUnsignedInit((*e).as.binary.right, inits, initCount);
                if (hasUnsigned && (lv < 0 || rv < 0)) {
                    return false;
                }
                if (op == VEX_TOK_EQ) { *outVal = (lv == rv); return true; }
                if (op == VEX_TOK_NEQ) { *outVal = (lv != rv); return true; }
                if (op == VEX_TOK_LT) { *outVal = (lv < rv); return true; }
                if (op == VEX_TOK_LTE) { *outVal = (lv <= rv); return true; }
                if (op == VEX_TOK_GT) { *outVal = (lv > rv); return true; }
                *outVal = (lv >= rv);
                return true;
            }
            if (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) {
                bool lb = false;
                bool rb = false;
                if (VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb) &&
                    VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                    *outVal = (op == VEX_TOK_EQ) ? (lb == rb) : (lb != rb);
                    return true;
                }
            }
            return false;
        }
        if (op == VEX_TOK_AND) {
            bool lb = false;
            if (!VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb)) {
                return false;
            }
            if (!lb) {
                *outVal = false;
                return true;
            }
            bool rb = false;
            if (VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                *outVal = rb;
                return true;
            }
            return false;
        }
        if (op == VEX_TOK_OR) {
            bool lb = false;
            if (!VexCheck_evalConstBoolWithInits((*e).as.binary.left, inits, initCount, &lb)) {
                return false;
            }
            if (lb) {
                *outVal = true;
                return true;
            }
            bool rb = false;
            if (VexCheck_evalConstBoolWithInits((*e).as.binary.right, inits, initCount, &rb)) {
                *outVal = rb;
                return true;
            }
            return false;
        }
    }
    return false;
}

static bool VexCheck_exprHasSideEffect(readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_CALL:
            return true;
        case VEX_EXPR_POSTFIX:
            return (*e).as.postfix.op == VEX_TOK_PLUS_PLUS ||
                   (*e).as.postfix.op == VEX_TOK_MINUS_MINUS ||
                   VexCheck_exprHasSideEffect((*e).as.postfix.operand);
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                return true;
            }
            return VexCheck_exprHasSideEffect((*e).as.unary.operand);
        case VEX_EXPR_BINARY:
            if (VexCheck_isAssignOp((*e).as.binary.op)) {
                return true;
            }
            return VexCheck_exprHasSideEffect((*e).as.binary.left) ||
                   VexCheck_exprHasSideEffect((*e).as.binary.right);
        case VEX_EXPR_CAST:
            return (*e).as.cast.isDiscard || VexCheck_exprHasSideEffect((*e).as.cast.operand);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprHasSideEffect((*e).as.ternary.cond) ||
                   VexCheck_exprHasSideEffect((*e).as.ternary.thenExpr) ||
                   VexCheck_exprHasSideEffect((*e).as.ternary.elseExpr);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprHasSideEffect((*e).as.viewLit.items[i])) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_MEMBER:
            return VexCheck_exprHasSideEffect((*e).as.member.object);
        case VEX_EXPR_INDEX:
            return VexCheck_exprHasSideEffect((*e).as.index.object) ||
                   VexCheck_exprHasSideEffect((*e).as.index.index);
        case VEX_EXPR_SLICE:
            return VexCheck_exprHasSideEffect((*e).as.slice.object) ||
                   VexCheck_exprHasSideEffect((*e).as.slice.start) ||
                   VexCheck_exprHasSideEffect((*e).as.slice.end);
        default:
            return false;
    }
}

static bool VexCheck_isIdentityAssign(VexStr name, VexTokenKind op, readonly VexExpr *rhs)
{
    if (!rhs || VexCheck_exprHasSideEffect(rhs)) {
        return false;
    }
    i64 c = 0;
    if (op == VEX_TOK_PLUS_ASSIGN || op == VEX_TOK_MINUS_ASSIGN ||
        op == VEX_TOK_PIPE_ASSIGN || op == VEX_TOK_CARET_ASSIGN ||
        op == VEX_TOK_SHL_ASSIGN || op == VEX_TOK_SHR_ASSIGN) {
        return VexCheck_evalConstInt(rhs, &c) && c == 0;
    }
    if (op == VEX_TOK_STAR_ASSIGN || op == VEX_TOK_SLASH_ASSIGN) {
        return VexCheck_evalConstInt(rhs, &c) && c == 1;
    }
    if (op != VEX_TOK_ASSIGN) {
        return false;
    }
    if ((*rhs).kind == VEX_EXPR_IDENT && VexStr_equals((*rhs).as.lit, name)) {
        return true;
    }
    if ((*rhs).kind == VEX_EXPR_BINARY) {
        VexTokenKind bop = (*rhs).as.binary.op;
        readonly VexExpr *bl = (*rhs).as.binary.left;
        readonly VexExpr *br = (*rhs).as.binary.right;
        if (bl && (*bl).kind == VEX_EXPR_IDENT && VexStr_equals((*bl).as.lit, name)) {
            if (bop == VEX_TOK_PLUS || bop == VEX_TOK_MINUS || bop == VEX_TOK_PIPE ||
                bop == VEX_TOK_CARET || bop == VEX_TOK_SHL || bop == VEX_TOK_SHR) {
                return VexCheck_evalConstInt(br, &c) && c == 0;
            }
            if (bop == VEX_TOK_STAR || bop == VEX_TOK_SLASH) {
                return VexCheck_evalConstInt(br, &c) && c == 1;
            }
        }
        if (br && (*br).kind == VEX_EXPR_IDENT && VexStr_equals((*br).as.lit, name)) {
            if (bop == VEX_TOK_PLUS || bop == VEX_TOK_PIPE || bop == VEX_TOK_CARET) {
                return VexCheck_evalConstInt(bl, &c) && c == 0;
            }
            if (bop == VEX_TOK_STAR) {
                return VexCheck_evalConstInt(bl, &c) && c == 1;
            }
        }
    }
    return false;
}

static bool VexCheck_stmtsMutatesVar(VexStmt *readonly *stmts, bytes count, VexStr name);

static bool VexCheck_exprMutatesVar(readonly VexExpr *e, VexStr name)
{
    if (!e) {
        return false;
    }
    switch ((*e).kind) {
        case VEX_EXPR_POSTFIX:
            if (((*e).as.postfix.op == VEX_TOK_PLUS_PLUS || (*e).as.postfix.op == VEX_TOK_MINUS_MINUS) &&
                (*e).as.postfix.operand && (*(*e).as.postfix.operand).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.postfix.operand).as.lit, name)) {
                return true;
            }
            return VexCheck_exprMutatesVar((*e).as.postfix.operand, name);
        case VEX_EXPR_UNARY:
            if (((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) &&
                (*e).as.unary.operand && (*(*e).as.unary.operand).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.unary.operand).as.lit, name)) {
                return true;
            }
            return VexCheck_exprMutatesVar((*e).as.unary.operand, name);
        case VEX_EXPR_BINARY:
            if (VexCheck_isAssignOp((*e).as.binary.op) &&
                (*e).as.binary.left && (*(*e).as.binary.left).kind == VEX_EXPR_IDENT &&
                VexStr_equals((*(*e).as.binary.left).as.lit, name)) {
                return !VexCheck_isIdentityAssign(name, (*e).as.binary.op, (*e).as.binary.right) ||
                       VexCheck_exprMutatesVar((*e).as.binary.right, name);
            }
            return VexCheck_exprMutatesVar((*e).as.binary.left, name) ||
                   VexCheck_exprMutatesVar((*e).as.binary.right, name);
        case VEX_EXPR_CAST:
            return VexCheck_exprMutatesVar((*e).as.cast.operand, name);
        case VEX_EXPR_TERNARY:
            return VexCheck_exprMutatesVar((*e).as.ternary.cond, name) ||
                   VexCheck_exprMutatesVar((*e).as.ternary.thenExpr, name) ||
                   VexCheck_exprMutatesVar((*e).as.ternary.elseExpr, name);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (VexCheck_exprMutatesVar((*e).as.viewLit.items[i], name)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_CALL:
            if (VexCheck_exprMutatesVar((*e).as.call.callee, name)) {
                return true;
            }
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                if (VexCheck_exprMutatesVar((*e).as.call.args[i], name)) {
                    return true;
                }
            }
            return false;
        case VEX_EXPR_MEMBER:
            return VexCheck_exprMutatesVar((*e).as.member.object, name);
        case VEX_EXPR_INDEX:
            return VexCheck_exprMutatesVar((*e).as.index.object, name) ||
                   VexCheck_exprMutatesVar((*e).as.index.index, name);
        case VEX_EXPR_SLICE:
            return VexCheck_exprMutatesVar((*e).as.slice.object, name) ||
                   VexCheck_exprMutatesVar((*e).as.slice.start, name) ||
                   VexCheck_exprMutatesVar((*e).as.slice.end, name);
        case VEX_EXPR_LAMBDA:
            for (bytes pi = 0u; pi < (*e).as.lambda.paramCount; pi++) {
                if (VexStr_equals((*e).as.lambda.params[pi].name, name)) {
                    return false;
                }
            }
            return VexCheck_stmtsMutatesVar((*e).as.lambda.body, (*e).as.lambda.bodyCount, name);
        default:
            return false;
    }
}

static bool VexCheck_stmtsMutatesVar(VexStmt *readonly *stmts, bytes count, VexStr name)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_ASSIGN:
                if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_IDENT &&
                    VexStr_equals((*(*s).as.assign.target).as.lit, name)) {
                    if (!VexCheck_isIdentityAssign(name, (*s).as.assign.op, (*s).as.assign.value)) {
                        return true;
                    }
                } else if (VexCheck_exprMutatesVar((*s).as.assign.target, name)) {
                    return true;
                }
                if (VexCheck_exprMutatesVar((*s).as.assign.value, name)) {
                    return true;
                }
                break;
            case VEX_STMT_VAR_DECL:
                if (VexCheck_exprMutatesVar((*s).as.varDecl.init, name)) {
                    return true;
                }
                if (VexStr_equals((*s).as.varDecl.varName, name)) {
                    return false;
                }
                break;
            case VEX_STMT_RETURN:
                if (VexCheck_exprMutatesVar((*s).as.ret.value, name)) {
                    return true;
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                if (VexCheck_exprMutatesVar((*s).as.decon.target, name)) {
                    return true;
                }
                break;
            case VEX_STMT_EXPR:
                if (VexCheck_exprMutatesVar((*s).as.exprStmt.expr, name)) {
                    return true;
                }
                break;
            case VEX_STMT_IF:
                if (VexCheck_exprMutatesVar((*s).as.ifStmt.cond, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_WHILE:
                if (VexCheck_exprMutatesVar((*s).as.whileStmt.cond, name) ||
                    VexCheck_stmtsMutatesVar((*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_FOR_C: {
                bool shadowed = false;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (VexCheck_exprMutatesVar((*s).as.forC.inits[k].init, name)) {
                        return true;
                    }
                    if (VexStr_equals((*s).as.forC.inits[k].varName, name)) {
                        shadowed = true;
                        break;
                    }
                }
                if (!shadowed &&
                    (VexCheck_exprMutatesVar((*s).as.forC.cond, name) ||
                     VexCheck_exprMutatesVar((*s).as.forC.step, name) ||
                     VexCheck_stmtsMutatesVar((*s).as.forC.body, (*s).as.forC.bodyCount, name))) {
                    return true;
                }
                break;
            }
            case VEX_STMT_FOR_IN:
                if (VexCheck_exprMutatesVar((*s).as.forIn.iterable, name)) {
                    return true;
                }
                if (!VexStr_equals((*s).as.forIn.varName, name) &&
                    VexCheck_stmtsMutatesVar((*s).as.forIn.body, (*s).as.forIn.bodyCount, name)) {
                    return true;
                }
                break;
            case VEX_STMT_SWITCH:
                if (VexCheck_exprMutatesVar((*s).as.switchStmt.expr, name)) {
                    return true;
                }
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if (VexCheck_stmtsMutatesVar((*s).as.switchStmt.cases[c].body,
                                                 (*s).as.switchStmt.cases[c].bodyCount, name)) {
                        return true;
                    }
                }
                break;
            case VEX_STMT_BLOCK:
                if (VexCheck_stmtsMutatesVar((*s).as.block.stmts, (*s).as.block.count, name)) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
}

static bool VexCheck_condDependsOnlyOnFinal(VexScope *sc, readonly VexExpr *e,
                                           readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                           VexStmt *readonly *loopBody, bytes loopBodyCount)
{
    if (!e) {
        return true;
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT:
        case VEX_EXPR_FLOAT:
        case VEX_EXPR_STRING:
        case VEX_EXPR_CHAR:
        case VEX_EXPR_BOOL:
        case VEX_EXPR_NULL:
            return true;
        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (!v) {
                return false;
            }
            if ((*v).isAtomic) {
                return false;
            }
            if ((*v).isFinal) {
                return true;
            }
            return !VexCheck_exprMutatesVar(loopCond, (*e).as.lit) &&
                   !VexCheck_exprMutatesVar(loopStep, (*e).as.lit) &&
                   !VexCheck_stmtsMutatesVar(loopBody, loopBodyCount, (*e).as.lit);
        }
        case VEX_EXPR_UNARY:
            if ((*e).as.unary.op == VEX_TOK_PLUS_PLUS || (*e).as.unary.op == VEX_TOK_MINUS_MINUS) {
                return false;
            }
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.unary.operand, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_BINARY:
            if (VexCheck_isAssignOp((*e).as.binary.op)) {
                return false;
            }
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.binary.left, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.binary.right, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_CAST:
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.cast.operand, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_TERNARY:
            return VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.cond, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.thenExpr, loopCond, loopStep, loopBody, loopBodyCount) &&
                   VexCheck_condDependsOnlyOnFinal(sc, (*e).as.ternary.elseExpr, loopCond, loopStep, loopBody, loopBodyCount);
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                if (!VexCheck_condDependsOnlyOnFinal(sc, (*e).as.viewLit.items[i], loopCond, loopStep, loopBody, loopBodyCount)) {
                    return false;
                }
            }
            return true;
        default:
            return false;
    }
}

static bool VexCheck_loopHasReachableExit(VexScope *sc, VexStmt *readonly *stmts, bytes count,
                                          readonly VexExpr *loopCond, readonly VexExpr *loopStep,
                                          VexStmt *readonly *loopBody, bytes loopBodyCount,
                                          bool allowBreak)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_BREAK:
                if (allowBreak) {
                    return true;
                }
                break;
            case VEX_STMT_RETURN:
                return true;
            case VEX_STMT_EXPR:
                if (VexCheck_isSystemCrashCall((*s).as.exprStmt.expr)) {
                    return true;
                }
                break;
            case VEX_STMT_IF: {
                bool staticCond = VexCheck_condDependsOnlyOnFinal(
                    sc, (*s).as.ifStmt.cond, loopCond, loopStep, loopBody, loopBodyCount);
                bool constVal = false;
                bool hasConst = VexCheck_evalConstBoolWithInits((*s).as.ifStmt.cond, nullptr, 0u, &constVal);
                bool isConstTrue = hasConst && constVal;
                bool isConstFalse = hasConst && !constVal;
                if ((!staticCond || isConstTrue) &&
                    VexCheck_loopHasReachableExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount,
                                                  loopCond, loopStep, loopBody, loopBodyCount, allowBreak)) {
                    return true;
                }
                if ((!staticCond || isConstFalse) &&
                    VexCheck_loopHasReachableExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount,
                                                  loopCond, loopStep, loopBody, loopBodyCount, allowBreak)) {
                    return true;
                }
                break;
            }
            case VEX_STMT_SWITCH: {
                bool staticSw = VexCheck_condDependsOnlyOnFinal(
                    sc, (*s).as.switchStmt.expr, loopCond, loopStep, loopBody, loopBodyCount);
                if (!staticSw) {
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (VexCheck_loopHasReachableExit(sc, (*s).as.switchStmt.cases[c].body,
                                                          (*s).as.switchStmt.cases[c].bodyCount,
                                                          loopCond, loopStep, loopBody, loopBodyCount, false)) {
                            return true;
                        }
                    }
                } else if ((*s).as.switchStmt.caseCount > 0u && VexCheck_switchCoversAll(sc, s)) {
                    bool allExit = true;
                    for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                        if (!VexCheck_loopHasReachableExit(sc, (*s).as.switchStmt.cases[c].body,
                                                           (*s).as.switchStmt.cases[c].bodyCount,
                                                           loopCond, loopStep, loopBody, loopBodyCount, false)) {
                            allExit = false;
                            break;
                        }
                    }
                    if (allExit) {
                        return true;
                    }
                }
                break;
            }
            default:
                break;
        }
    }
    return false;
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
    (*sc).scopeDepth = (*sc).scopeDepth + 1u;
    bool blockTerminated = false;
    bool warnedUnreachable = false;
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        if (blockTerminated && !warnedUnreachable) {
            vex_warn_w_dead_005_unreachable_statement((*sc).filename, (u32)((*s).line), (u32)((*s).col));
            warnedUnreachable = true;
        }
        if ((*s).kind == VEX_STMT_RETURN || (*s).kind == VEX_STMT_BREAK || (*s).kind == VEX_STMT_CONTINUE ||
            ((*s).kind == VEX_STMT_EXPR && VexCheck_isSystemCrashCall((*s).as.exprStmt.expr))) {
            blockTerminated = true;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                if ((*s).as.varDecl.isFnVar) {
                    if (VexCheck_isReservedPrimitive((*s).as.varDecl.varName)) {
                        vex_err_lex_004_variable_shadows_reserved_primitive_type((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                        vex_err_scope_duplicate_local_variable_same_scope((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    } else {
                        VexLocalVar *outerFnV = VexScope_find(sc, (*s).as.varDecl.varName);
                        if (outerFnV) {
                            vex_warn_w_shadow_001_local_variable_shadows_outer_local((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (u32)((*outerFnV).declLine));
                        } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                            vex_warn_w_shadow_002_local_variable_shadows_struct_field((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                        } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                            vex_warn_w_shadow_002_local_variable_shadows_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                        }
                    }
                    if ((*s).as.varDecl.isAtomic) {
                        vex_err_atomic_atomic_not_valid_function_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                        (*sc).hadError = true;
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK &&
                        !(*s).as.varDecl.hasIntention) {
                        vex_warn_empty_empty_anonymous_function_without_intention((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA) {
                        readonly VexExpr *lam = (*s).as.varDecl.init;
                        if (!(*s).as.varDecl.fnVariadic &&
                            (*lam).as.lambda.paramCount != (*s).as.varDecl.fnParamCount) {
                            vex_err_arity_lambda_has_parameter_but_expects((*sc).filename, (u32)((*lam).line), (u32)((*lam).col), (bytes)((*lam).as.lambda.paramCount), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (bytes)((*s).as.varDecl.fnParamCount));
                            (*sc).hadError = true;
                        }
                        for (bytes p = 0u; p < (*lam).as.lambda.paramCount; p++) {
                            if ((*lam).as.lambda.params[p].typeName.len == 0u) {
                                vex_err_type_could_not_infer_type_lambda((*sc).filename, (u32)((*lam).line), (u32)((*lam).col), VexStr_fromParts((*lam).as.lambda.params[p].name.data, (bytes)((i32) (*lam).as.lambda.params[p].name.len)));
                                (*sc).hadError = true;
                            }
                        }
                    }
                    VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                    bool initNull = !(*s).as.varDecl.init ||
                                    ((*(*s).as.varDecl.init).kind == VEX_EXPR_NULL);
                    VexStr fnTag = VexStr_fromC("fn");
                    VexScope_add(sc,
                                 (*s).as.varDecl.varName,
                                 fnTag, false,
                                 (*s).as.varDecl.isFinal,
                                 false, false, initNull, 0u,
                                 (*s).line);
                    VexLocalVar *added = &(*sc).vars[(*sc).count - 1u];
                    (*added).isFnVar = true;
                    (*added).fnVariadic = (*s).as.varDecl.fnVariadic;
                    (*added).fnReturnType = (*s).as.varDecl.fnReturnType;
                    (*added).fnParamTypes = (*s).as.varDecl.fnParamTypes;
                    (*added).fnParamSlices = (*s).as.varDecl.fnParamSlices;
                    (*added).fnParamCount = (*s).as.varDecl.fnParamCount;
                    break;
                }
                if (VexCheck_isReservedPrimitive((*s).as.varDecl.varName)) {
                    vex_err_lex_004_variable_shadows_reserved_primitive_type((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                }
                if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                    vex_err_scope_duplicate_local_variable_same_scope((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                } else {
                    VexLocalVar *outerV = VexScope_find(sc, (*s).as.varDecl.varName);
                    if (outerV) {
                        vex_warn_w_shadow_001_local_variable_shadows_outer_local((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), (u32)((*outerV).declLine));
                    } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                        vex_warn_w_shadow_002_local_variable_shadows_struct_field((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                        vex_warn_w_shadow_002_local_variable_shadows_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*(*sc).currentFile).className.data, (bytes)((i32) (*(*sc).currentFile).className.len)));
                    }
                }
                if ((*s).as.varDecl.genericArgCount > 0u) {
                    VexCheck_checkGenericArity(sc, (*s).as.varDecl.typeName,
                                               (*s).as.varDecl.genericArgCount, (*s).line, (*s).col);
                    VexCheck_checkGenericBounds(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.genericArgs,
                                                (*s).as.varDecl.genericArgCount, (*s).line, (*s).col);
                }
                if ((*sc).inDiscrete && (*s).as.varDecl.typeName.len > 0u) {
                    if (!VexCheck_isGpuLegalType(sc, (*s).as.varDecl.typeName)) {
                        vex_err_discrete_discrete_function_cannot_declare_local((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                    for (bytes dga = 0u; dga < (*s).as.varDecl.genericArgCount; dga++) {
                        VexStr gty = (*s).as.varDecl.genericArgs[dga];
                        if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                            gty.len = gty.len - 2u;
                        }
                        if (!VexCheck_isGpuLegalType(sc, gty)) {
                            vex_err_discrete_discrete_local_cannot_use_non((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)), VexStr_fromParts((*s).as.varDecl.genericArgs[dga].data, (bytes)((i32) (*s).as.varDecl.genericArgs[dga].len)));
                            (*sc).hadError = true;
                        }
                    }
                }
                if ((*s).as.varDecl.isAtomic &&
                    !VexCheck_isScalarAtomicType((*s).as.varDecl.typeName, (*s).as.varDecl.isSlice)) {
                    vex_err_atomic_atomic_only_valid_scalar_numeric((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                if ((*s).as.varDecl.isAtomic && (*s).as.varDecl.init &&
                    !VexCheck_exprIsAtomic((*s).as.varDecl.init)) {
                    vex_err_atomic_initializing_atomic_non_atomic_value((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.varName.data, (bytes)((i32) (*s).as.varDecl.varName.len)));
                    (*sc).hadError = true;
                }
                if ((*s).as.varDecl.init) {
                    VexCheck_checkIntLitRange(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice,
                                              (*s).as.varDecl.init, (*s).line, (*s).col);
                    VexCheck_checkFloatLitInf(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice,
                                              (*s).as.varDecl.init, (*s).line, (*s).col);
                    VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.varDecl.init);
                    if (!VexCheck_typesCompatible(sc, (*s).as.varDecl.typeName, (*s).as.varDecl.isSlice, rhsTy)) {
                        bool isEnumErr = VexCheck_isEnumType(sc, (*s).as.varDecl.typeName) ||
                                         VexCheck_isEnumType(sc, rhsTy.name);
                        if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), (*s).as.varDecl.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                        (*sc).hadError = true;
                    } else if ((*s).as.varDecl.genericArgCount > 0u &&
                               (*(*s).as.varDecl.init).kind == VEX_EXPR_CALL &&
                               (*(*s).as.varDecl.init).as.call.callee &&
                               (*(*(*s).as.varDecl.init).as.call.callee).kind == VEX_EXPR_IDENT) {
                        readonly VexExpr *initCall = (*s).as.varDecl.init;
                        VexStr subName = (*(*initCall).as.call.callee).as.lit;
                        readonly VexFile *subCls = VexCheck_findClass((*sc).files, (*sc).fileCount, subName);
                        if (subCls && (*subCls).genericParamCount > 0u &&
                            VexCheck_isSubclassOf(sc, subName, (*s).as.varDecl.typeName)) {
                            if ((*initCall).as.call.genericArgCount == 0u) {
                                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                                    if (VexStr_equalsC((*s).as.varDecl.genericArgs[g], "any")) {
                                        vex_err_generic_cannot_infer_concrete_type_argument((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(subName.data, (bytes)((i32) subName.len)), VexStr_fromParts((*s).as.varDecl.typeName.data, (bytes)((i32) (*s).as.varDecl.typeName.len)), VexStr_fromParts(subName.data, (bytes)((i32) subName.len)));
                                        (*sc).hadError = true;
                                        break;
                                    }
                                }
                            } else {
                                bytes cmpN = (*s).as.varDecl.genericArgCount < (*initCall).as.call.genericArgCount
                                             ? (*s).as.varDecl.genericArgCount : (*initCall).as.call.genericArgCount;
                                for (bytes g = 0u; g < cmpN; g++) {
                                    if (!VexStr_equalsC((*s).as.varDecl.genericArgs[g], "any") &&
                                        !VexStr_equals((*s).as.varDecl.genericArgs[g], (*initCall).as.call.genericArgs[g])) {
                                        vex_err_generic_generic_type_argument_mismatch_expected((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.varDecl.genericArgs[g].data, (bytes)((i32) (*s).as.varDecl.genericArgs[g].len)), VexStr_fromParts((*initCall).as.call.genericArgs[g].data, (bytes)((i32) (*initCall).as.call.genericArgs[g].len)));
                                        (*sc).hadError = true;
                                    }
                                }
                            }
                        }
                    }
                }
                u32 groupId = 0u;
                bool initNull = false;
                if (!(*s).as.varDecl.init && !(*s).as.varDecl.isSlice &&
                    VexCheck_isClassTypeName(sc, (*s).as.varDecl.typeName)) {
                    initNull = true;
                } else if ((*s).as.varDecl.init) {
                    if ((*(*s).as.varDecl.init).kind == VEX_EXPR_NULL &&
                        !(!(*s).as.varDecl.isSlice && VexCheck_isPrimWrapperType(sc, (*s).as.varDecl.typeName))) {
                        initNull = true;
                    } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *srcVar = VexScope_find(sc, (*(*s).as.varDecl.init).as.lit);
                        bool lhsIsOwnedWrapper = !(*s).as.varDecl.isSlice &&
                                                 (VexStr_equalsC((*s).as.varDecl.typeName, "virtual") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "Virtual") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "mail") ||
                                                  VexStr_equalsC((*s).as.varDecl.typeName, "Mail"));
                        bool unwrappingPrim = srcVar && !(*srcVar).isSlice &&
                                              VexCheck_isPrimWrapperType(sc, (*srcVar).typeName) &&
                                              !VexStr_equals((*srcVar).typeName, (*s).as.varDecl.typeName);
                        if (srcVar && !lhsIsOwnedWrapper && !unwrappingPrim &&
                            ((*srcVar).isSlice ||
                             VexCheck_isClassTypeName(sc, (*srcVar).typeName) ||
                             VexCheck_isPrimWrapperType(sc, (*srcVar).typeName))) {
                            groupId = (*srcVar).liveGroupId;
                            initNull = (*srcVar).isNullKnown;
                        }
                    } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_SLICE &&
                               (*(*s).as.varDecl.init).as.slice.object &&
                               (*(*(*s).as.varDecl.init).as.slice.object).kind == VEX_EXPR_IDENT) {
                        VexLocalVar *srcVar = VexScope_find(sc, (*(*(*s).as.varDecl.init).as.slice.object).as.lit);
                        if (srcVar) {
                            groupId = (*srcVar).liveGroupId;
                        }
                    }
                }
                if ((*s).as.varDecl.init && !(*s).as.varDecl.isSlice &&
                    (VexStr_equalsC((*s).as.varDecl.typeName, "parallel") ||
                     VexStr_equalsC((*s).as.varDecl.typeName, "Parallel"))) {
                    readonly VexExpr *pinit = (*s).as.varDecl.init;
                    if ((*pinit).kind == VEX_EXPR_FN_REF) {
                        readonly VexFile *kCls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*pinit).as.fnRef.owner);
                        readonly VexMethod *kMeth = kCls ? VexCheck_findMethod(kCls, (*pinit).as.fnRef.target) : nullptr;
                        if (kCls && kMeth && !(*kCls).isDiscrete && !(*kMeth).isDiscrete) {
                            vex_err_discrete_parallel_kernel_must_annotated_discrete((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*pinit).as.fnRef.owner.data, (bytes)((i32) (*pinit).as.fnRef.owner.len)), VexStr_fromParts((*pinit).as.fnRef.target.data, (bytes)((i32) (*pinit).as.fnRef.target.len)));
                            (*sc).hadError = true;
                        }
                    } else if ((*pinit).kind == VEX_EXPR_IDENT && (*sc).currentFile) {
                        readonly VexMethod *kMeth = VexCheck_findMethod((*sc).currentFile, (*pinit).as.lit);
                        if (kMeth && !(*(*sc).currentFile).isDiscrete && !(*kMeth).isDiscrete) {
                            vex_err_discrete_parallel_kernel_must_annotated_discrete_file_line_col((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*pinit).as.lit.data, (bytes)((i32) (*pinit).as.lit.len)));
                            (*sc).hadError = true;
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
                if ((*sc).count > 0u) {
                    (*sc).vars[(*sc).count - 1u].genericArgs = (*s).as.varDecl.genericArgs;
                    (*sc).vars[(*sc).count - 1u].genericArgCount = (*s).as.varDecl.genericArgCount;
                }
                break;
            }

            case VEX_STMT_ASSIGN:
                if (!(*s).as.assign.target) {
                    break;
                }
                VexCheck_exprLiveness(sc, (*s).as.assign.value);
                if ((*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*(*s).as.assign.target).as.lit);
                    if (v) {
                        if ((*v).isFinal || (!(*v).isSlice && VexCheck_isFinalWrapperType(sc, (*v).typeName))) {
                            vex_err_final_cannot_reassign_final_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        }
                        if ((*v).isAtomic && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            vex_err_atomic_assigning_non_atomic_value_atomic((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        }
                        if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                            i64 rhsInt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                                (*sc).hadError = true;
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 shAmt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                                u32 width = VexCheck_intBitWidth((*v).typeName);
                                if (width == 0u) { width = 64u; }
                                if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                    vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                            (*v).wasRead = true;
                        }
                        if ((*sc).loopDepth > 0u && (*s).as.assign.op == VEX_TOK_PLUS_ASSIGN &&
                            !(*v).isSlice && VexStr_equalsC((*v).typeName, "string")) {
                            vex_warn_w_mem_008_string_concatenation_inside_loop_allocates((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*s).as.assign.value).as.lit, (*v).name)) {
                            vex_warn_w_empty_004_self_assignment_has_no_effect((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN || (*s).as.assign.op == VEX_TOK_MINUS_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_PIPE_ASSIGN || (*s).as.assign.op == VEX_TOK_CARET_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 rhsZero = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsZero) && rhsZero == 0) {
                                vex_warn_w_empty_004_compound_assignment_0_has_no((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_STAR_ASSIGN || (*s).as.assign.op == VEX_TOK_SLASH_ASSIGN) {
                            i64 rhsOne = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsOne) && rhsOne == 1) {
                                vex_warn_w_empty_004_compound_assignment_1_has_no((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            }
                        }
                        if (((*v).isAtomic || (!(*v).isSlice && (VexStr_equalsC((*v).typeName, "atomic") || VexStr_equalsC((*v).typeName, "Atomic")))) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_BINARY &&
                            (*(*s).as.assign.value).as.binary.left &&
                            (*(*(*s).as.assign.value).as.binary.left).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*(*s).as.assign.value).as.binary.left).as.lit, (*v).name)) {
                            vex_warn_w_thread_002_non_atomic_read_modify_write((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexCheck_checkIntLitRange(sc, (*v).typeName, (*v).isSlice,
                                                      (*s).as.assign.value, (*s).line, (*s).col);
                            VexCheck_checkFloatLitInf(sc, (*v).typeName, (*v).isSlice,
                                                      (*s).as.assign.value, (*s).line, (*s).col);
                            VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                            if (!VexCheck_typesCompatible(sc, (*v).typeName, (*v).isSlice, rhsTy)) {
                                bool isEnumErr = VexCheck_isEnumType(sc, (*v).typeName) ||
                                                 VexCheck_isEnumType(sc, rhsTy.name);
                                if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                (*sc).hadError = true;
                            }
                            (*v).state = VEX_LIVE_ALIVE;
                            (*v).deconLine = 0u;
                            (*v).liveGroupId = VexScope_nextGroup(sc);
                            (*v).isNullKnown = (*s).as.assign.value &&
                                               (*(*s).as.assign.value).kind == VEX_EXPR_NULL &&
                                               !(!(*v).isSlice && VexCheck_isPrimWrapperType(sc, (*v).typeName));
                        } else {
                            VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                        }
                    } else {
                        readonly VexModuleVar *mv = (*sc).currentFile
                                                        ? VexCheck_findModVar((*sc).currentFile,
                                                                              (*(*s).as.assign.target).as.lit)
                                                        : nullptr;
                        if (mv) {
                            if ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName))) {
                                vex_err_final_cannot_reassign_final_module_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).name.data, (bytes)((i32) (*mv).name.len)));
                                (*sc).hadError = true;
                            }
                            if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                                i64 rhsInt = 0;
                                if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                    vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                                    (*sc).hadError = true;
                                }
                            } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                                i64 shAmt = 0;
                                if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                                    u32 width = VexCheck_intBitWidth((*mv).typeName);
                                    if (width == 0u) {
                                        width = 64u;
                                    }
                                    if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                        vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                        (*sc).hadError = true;
                                    }
                                }
                            }
                            if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*mv).typeName.len > 0u) {
                                VexCheck_checkIntLitRange(sc, (*mv).typeName, (*mv).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, (*mv).typeName, (*mv).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                if (!VexCheck_typesCompatible(sc, (*mv).typeName, (*mv).isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, (*mv).typeName) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)), (*mv).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*mv).typeName.data, (bytes)((i32) (*mv).typeName.len)), (*mv).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            vex_err_atomic_assigning_non_atomic_value_atomic((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*s).as.assign.target).as.lit.data, (bytes)((i32) (*(*s).as.assign.target).as.lit.len)));
                            (*sc).hadError = true;
                        }
                        VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                    }
                } else {
                    if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                        i64 rhsInt = 0;
                        if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                            vex_err_div_zero_compound_division_modulo_constant_zero((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                            (*sc).hadError = true;
                        }
                    } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                        i64 shAmt = 0;
                        if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                            VexInferredType tgtTy = VexCheck_inferType(sc, (*s).as.assign.target);
                            u32 width = tgtTy.isKnown ? VexCheck_intBitWidth(tgtTy.name) : 0u;
                            if (width == 0u) {
                                width = 64u;
                            }
                            if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                vex_err_shift_shift_count_out_range_bit((*sc).filename, (u32)((*s).line), (u32)((*s).col), (i64)((long long) shAmt), (u32)(width));
                                (*sc).hadError = true;
                            }
                        }
                    }
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_SLICE) {
                        vex_err_op_cannot_assign_slice_range((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    } else if ((*(*s).as.assign.target).kind == VEX_EXPR_INDEX) {
                        VexInferredType ot = VexCheck_inferType(sc, (*(*s).as.assign.target).as.index.object);
                        if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                            vex_err_index_cannot_assign_immutable_string_element((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                            (*sc).hadError = true;
                        } else if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexInferredType elemTy = VexCheck_inferType(sc, (*s).as.assign.target);
                            if (elemTy.isKnown && elemTy.name.len > 0u &&
                                !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, elemTy.name))) {
                                VexCheck_checkIntLitRange(sc, elemTy.name, elemTy.isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, elemTy.name, elemTy.isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                if (!VexCheck_typesCompatible(sc, elemTy.name, elemTy.isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, elemTy.name) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(elemTy.name.data, (bytes)((i32) elemTy.name.len)), elemTy.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(elemTy.name.data, (bytes)((i32) elemTy.name.len)), elemTy.isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_MEMBER &&
                        (*(*s).as.assign.target).as.member.object) {
                        readonly VexExpr *mobj = (*(*s).as.assign.target).as.member.object;
                        VexStr fName = (*(*s).as.assign.target).as.member.field;
                        if ((*mobj).kind == VEX_EXPR_SELF && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            VexScope_clearSelfFieldDecon(sc, fName);
                        }
                        VexCheck_checkFinalMemberMutation(sc, (*s).as.assign.target, (*s).line, (*s).col);
                        readonly VexFile *ownerCls = nullptr;
                        if ((*mobj).kind == VEX_EXPR_SELF) {
                            ownerCls = (*sc).currentFile;
                        } else {
                            VexInferredType ot = VexCheck_inferType(sc, mobj);
                            if (ot.isKnown && !ot.isSlice && ot.name.len > 0u) {
                                ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, ot.name);
                            }
                        }
                        if (ownerCls && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                            readonly VexField *sfld = VexCheck_findField(sc, ownerCls, fName);
                            if (sfld && !VexCheck_isClassGenericParam(ownerCls, (*sfld).typeName)) {
                                VexCheck_checkIntLitRange(sc, (*sfld).typeName, (*sfld).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexCheck_checkFloatLitInf(sc, (*sfld).typeName, (*sfld).isSlice,
                                                          (*s).as.assign.value, (*s).line, (*s).col);
                                VexInferredType rhsTy = VexCheck_inferType(sc, (*s).as.assign.value);
                                if (!VexCheck_typesCompatible(sc, (*sfld).typeName, (*sfld).isSlice, rhsTy)) {
                                    bool isEnumErr = VexCheck_isEnumType(sc, (*sfld).typeName) ||
                                                     VexCheck_isEnumType(sc, rhsTy.name);
                                    if (isEnumErr) { vex_err_enum_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*sfld).typeName.data, (bytes)((i32) (*sfld).typeName.len)), (*sfld).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); } else { vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*sfld).typeName.data, (bytes)((i32) (*sfld).typeName.len)), (*sfld).isSlice ? "[]" : "", VexStr_fromParts(rhsTy.name.data, (bytes)((i32) rhsTy.name.len)), rhsTy.isSlice ? "[]" : ""); }
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                    if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                        (*s).as.assign.op == VEX_TOK_ASSIGN &&
                        !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                        vex_err_atomic_assigning_non_atomic_value_atomic_file_line_col((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                }
                break;

            case VEX_STMT_RETURN:
                if ((*sc).currentMethod && (*(*sc).currentMethod).isNotNull &&
                    (*s).as.ret.value && (*(*s).as.ret.value).kind == VEX_EXPR_NULL) {
                    vex_err_null_returning_null_notnull_method((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                    (*sc).hadError = true;
                }
                if ((*sc).currentMethod && !(*(*sc).currentMethod).isConstruct && !(*(*sc).currentMethod).isDeconstruct) {
                    VexStr rty = (*(*sc).currentMethod).returnType;
                    bool rsl = (*(*sc).currentMethod).returnIsSlice;
                    if (VexStr_equalsC(rty, "fn")) {
                        if ((*s).as.ret.value) {
                            vex_err_return_void_fn_method_cannot_return((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)));
                            (*sc).hadError = true;
                        }
                    } else if (rty.len > 0u) {
                        if (!(*s).as.ret.value) {
                            vex_err_return_method_must_return_value((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)), VexStr_fromParts(rty.data, (bytes)((i32) rty.len)), rsl ? "[]" : "");
                            (*sc).hadError = true;
                        } else if (!VexCheck_isClassGenericParam((*sc).currentFile, rty)) {
                            VexCheck_checkIntLitRange(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            VexCheck_checkFloatLitInf(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            VexInferredType vt = VexCheck_inferType(sc, (*s).as.ret.value);
                            if (vt.isKnown && !VexCheck_typesCompatible(sc, rty, rsl, vt) &&
                                !(!rsl && !vt.isSlice && VexCheck_isSubclassOf(sc, vt.name, rty))) {
                                vex_err_return_return_type_mismatch_expected_got((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*(*sc).currentMethod).name.data, (bytes)((i32) (*(*sc).currentMethod).name.len)), VexStr_fromParts(rty.data, (bytes)((i32) rty.len)), rsl ? "[]" : "", VexStr_fromParts(vt.name.data, (bytes)((i32) vt.name.len)), vt.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                        }
                    }
                }
                VexCheck_exprLiveness(sc, (*s).as.ret.value);
                break;

            case VEX_STMT_DECONSTRUCT: {
                if ((*sc).inHotcode) {
                    vex_err_hot_cannot_call_deconstruct_inside_hotcode((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_NULL) {
                    vex_err_null_cannot_deconstruct_null((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                } else if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*tgt).as.lit);
                    if (v) {
                        if (!(*v).isSlice && !VexCheck_isClassTypeName(sc, (*v).typeName) &&
                            !VexCheck_isPrimWrapperType(sc, (*v).typeName)) {
                            vex_err_life_deconstruct_obj_accepts_class_handles((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).typeName.data, (bytes)((i32) (*v).typeName.len)), (*v).isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        } else if ((*v).isNullKnown) {
                            vex_err_null_cannot_deconstruct_provably_null_handle((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
                            (*sc).hadError = true;
                        } else if ((*v).state == VEX_LIVE_DECONSTRUCTED) {
                            vex_err_double_free_was_already_deconstructed_line((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)), (u32)((*v).deconLine));
                            (*sc).hadError = true;
                        } else {
                            VexScope_markGroupDeconstructed(sc, (*v).liveGroupId, (*s).line);
                        }
                    } else {
                        vex_err_life_cannot_deconstruct_unknown_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)));
                        (*sc).hadError = true;
                    }
                } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                           (*tgt).as.member.object &&
                           (*(*tgt).as.member.object).kind == VEX_EXPR_SELF &&
                           (*sc).currentFile) {
                    readonly VexField *fld = VexCheck_findField(sc, (*sc).currentFile, (*tgt).as.member.field);
                    if (!fld) {
                        vex_err_life_unknown_field_self_deconstruct((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)));
                        (*sc).hadError = true;
                    } else if (!(*fld).isSlice &&
                               !VexCheck_isClassTypeName(sc, (*fld).typeName)) {
                        vex_err_life_deconstruct_self_accepts_class_handles((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), VexStr_fromParts((*fld).typeName.data, (bytes)((i32) (*fld).typeName.len)), (*fld).isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    } else {
                        u32 prevDecon = VexScope_findSelfFieldDecon(sc, (*tgt).as.member.field);
                        if (prevDecon > 0u) {
                            vex_err_double_free_self_was_already_deconstructed_line((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), (u32)(prevDecon));
                            (*sc).hadError = true;
                        } else {
                            VexScope_markSelfFieldDecon(sc, (*tgt).as.member.field, (*s).line);
                        }
                    }
                } else {
                    vex_err_life_deconstruct_requires_class_handle_block((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;
            }

            case VEX_STMT_IF: {
                VexCheck_exprLiveness(sc, (*s).as.ifStmt.cond);
                VexCheck_checkCondExpr(sc, (*s).as.ifStmt.cond, "if", (*s).line, (*s).col);
                if ((*s).as.ifStmt.cond && (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BOOL) {
                    vex_warn_w_dead_007_constant_condition_if_always((*sc).filename, (u32)((*s).line), (u32)((*s).col), (*(*s).as.ifStmt.cond).as.boolVal ? "true" : "false");
                }
                if ((*s).as.ifStmt.thenCount == 0u) {
                    vex_warn_w_empty_001_empty_if_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bytes snapN = (*sc).count;
                VexLiveState *before = nullptr;
                VexLiveState *afterThen = nullptr;
                bool *beforeNull = nullptr;
                bool *afterThenNull = nullptr;
                if (snapN > 0u) {
                    before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    afterThen = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    beforeNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    afterThenNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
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
                bool thenExits = VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount, true);
                for (bytes k = 0u; k < snapN; k++) {
                    afterThen[k] = (*sc).vars[k].state;
                    afterThenNull[k] = (*sc).vars[k].isNullKnown;
                    (*sc).vars[k].state = before[k];
                    (*sc).vars[k].isNullKnown = beforeNull[k];
                }
                if ((*s).as.ifStmt.elseCount > 0u && (*s).as.ifStmt.cond &&
                    (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BINARY &&
                    (*(*s).as.ifStmt.cond).as.binary.left &&
                    (*(*s).as.ifStmt.cond).as.binary.right) {
                    VexTokenKind cop = (*(*s).as.ifStmt.cond).as.binary.op;
                    readonly VexExpr *cl = (*(*s).as.ifStmt.cond).as.binary.left;
                    readonly VexExpr *cr = (*(*s).as.ifStmt.cond).as.binary.right;
                    readonly VexExpr *identNode = nullptr;
                    if ((*cl).kind == VEX_EXPR_IDENT && (*cr).kind == VEX_EXPR_NULL) {
                        identNode = cl;
                    } else if ((*cr).kind == VEX_EXPR_IDENT && (*cl).kind == VEX_EXPR_NULL) {
                        identNode = cr;
                    }
                    if (identNode && (cop == VEX_TOK_EQ || cop == VEX_TOK_NEQ)) {
                        VexLocalVar *nv = VexScope_find(sc, (*identNode).as.lit);
                        if (nv) {
                            (*nv).isNullKnown = (cop == VEX_TOK_NEQ);
                        }
                    }
                }
                VexCheck_stmts(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                bool elseExits = (*s).as.ifStmt.elseCount > 0u &&
                                 VexCheck_stmtsAlwaysExit(sc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount, true);
                for (bytes k = 0u; k < snapN; k++) {
                    if (thenExits && elseExits) {
                        (*sc).vars[k].state = before[k];
                        (*sc).vars[k].isNullKnown = beforeNull[k];
                    } else if (thenExits) {
                        (*sc).vars[k].state = (*sc).vars[k].state;
                        (*sc).vars[k].isNullKnown = (*sc).vars[k].isNullKnown;
                    } else if (elseExits) {
                        (*sc).vars[k].state = afterThen[k];
                        (*sc).vars[k].isNullKnown = afterThenNull[k];
                    } else {
                        if (afterThen[k] == VEX_LIVE_DECONSTRUCTED) {
                            (*sc).vars[k].state = VEX_LIVE_DECONSTRUCTED;
                        }
                        (*sc).vars[k].isNullKnown = afterThenNull[k] || (*sc).vars[k].isNullKnown;
                    }
                }
                if (thenExits && (*s).as.ifStmt.cond && (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BINARY &&
                    (*(*s).as.ifStmt.cond).as.binary.op == VEX_TOK_EQ &&
                    (*(*s).as.ifStmt.cond).as.binary.left &&
                    (*(*(*s).as.ifStmt.cond).as.binary.left).kind == VEX_EXPR_IDENT &&
                    (*(*s).as.ifStmt.cond).as.binary.right &&
                    (*(*(*s).as.ifStmt.cond).as.binary.right).kind == VEX_EXPR_NULL) {
                    VexLocalVar *nv = VexScope_find(sc, (*(*(*s).as.ifStmt.cond).as.binary.left).as.lit);
                    if (nv) {
                        (*nv).isNullKnown = false;
                    }
                }
                break;
            }

            case VEX_STMT_WHILE: {
                VexCheck_exprLiveness(sc, (*s).as.whileStmt.cond);
                VexCheck_checkCondExpr(sc, (*s).as.whileStmt.cond, "while", (*s).line, (*s).col);
                if ((*s).as.whileStmt.cond && (*(*s).as.whileStmt.cond).kind == VEX_EXPR_BOOL &&
                    !(*(*s).as.whileStmt.cond).as.boolVal) {
                    vex_warn_w_dead_007_constant_condition_while_always_false((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                if ((*s).as.whileStmt.bodyCount == 0u) {
                    vex_warn_w_empty_001_empty_while_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bool knownCond = false;
                bool hasKnown = VexCheck_evalConstBoolWithInits((*s).as.whileStmt.cond, nullptr, 0u, &knownCond);
                bool isAlwaysTrue = hasKnown && knownCond;
                bool isAlwaysFalse = hasKnown && !knownCond;
                bool isInvariant = (*s).as.whileStmt.cond && !isAlwaysFalse &&
                                   VexCheck_condDependsOnlyOnFinal(sc, (*s).as.whileStmt.cond,
                                                                   (*s).as.whileStmt.cond, nullptr,
                                                                   (*s).as.whileStmt.body,
                                                                   (*s).as.whileStmt.bodyCount);
                if ((isAlwaysTrue || isInvariant) &&
                    !VexCheck_loopHasReachableExit(sc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount,
                                                   (*s).as.whileStmt.cond, nullptr,
                                                   (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount, true)) {
                    vex_err_infinite_loop_diag((*sc).filename, (u32)((*s).line), (u32)((*s).col), isAlwaysTrue
                                ? "infinite loop has no reachable non-final exit"
                                : "loop condition is invariant (never mutated in loop) and has no reachable non-final exit");
                    (*sc).hadError = true;
                }
                VexCheck_checkLoopBody(sc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                VexCheck_exprLiveness(sc, (*s).as.whileStmt.cond);
                break;
            }

            case VEX_STMT_FOR_C: {
                if ((*s).as.forC.bodyCount == 0u) {
                    vex_warn_w_empty_001_empty_body((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                bytes loopSaved = (*sc).count;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (VexCheck_isReservedPrimitive((*s).as.forC.inits[k].varName)) {
                        vex_err_lex_004_loop_variable_shadows_reserved_primitive((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].varName.data, (bytes)((i32) (*s).as.forC.inits[k].varName.len)));
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.forC.inits[k].varName)) {
                        vex_err_scope_duplicate_loop_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].varName.data, (bytes)((i32) (*s).as.forC.inits[k].varName.len)));
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLiveness(sc, (*s).as.forC.inits[k].init);
                    if ((*s).as.forC.inits[k].init && (*s).as.forC.inits[k].typeName.len > 0u) {
                        VexCheck_checkIntLitRange(sc, (*s).as.forC.inits[k].typeName,
                                                  (*s).as.forC.inits[k].isSlice,
                                                  (*s).as.forC.inits[k].init, (*s).line, (*s).col);
                        VexInferredType itTy = VexCheck_inferType(sc, (*s).as.forC.inits[k].init);
                        if (!VexCheck_typesCompatible(sc, (*s).as.forC.inits[k].typeName,
                                                      (*s).as.forC.inits[k].isSlice, itTy)) {
                            vex_err_cast_explicit_cast_required((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forC.inits[k].typeName.data, (bytes)((i32) (*s).as.forC.inits[k].typeName.len)), (*s).as.forC.inits[k].isSlice ? "[]" : "", VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)), itTy.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                    VexStr initTy = (*s).as.forC.inits[k].typeName.len > 0u
                                        ? (*s).as.forC.inits[k].typeName
                                        : VexStr_fromC("i64");
                    VexScope_add(sc,
                                 (*s).as.forC.inits[k].varName,
                                 initTy,
                                 (*s).as.forC.inits[k].isSlice,
                                 (*s).as.forC.inits[k].isFinal,
                                 (*s).as.forC.inits[k].isAtomic,
                                 false, false, 0u, (*s).line);
                }
                VexCheck_exprLiveness(sc, (*s).as.forC.cond);
                VexCheck_checkCondExpr(sc, (*s).as.forC.cond, "for", (*s).line, (*s).col);
                if ((*s).as.forC.stepStmt) {
                    VexStmt *stepArr[1];
                    stepArr[0] = (*s).as.forC.stepStmt;
                    VexCheck_stmts(sc, stepArr, 1u);
                } else {
                    VexCheck_exprLiveness(sc, (*s).as.forC.step);
                    if ((*s).as.forC.step && !VexCheck_exprHasSideEffect((*s).as.forC.step)) {
                        vex_err_for_step_loop_step_expression_has_no((*sc).filename, (u32)((*(*s).as.forC.step).line), (u32)((*(*s).as.forC.step).col));
                        (*sc).hadError = true;
                    }
                }
                bool knownCond = false;
                bool hasKnown = (*s).as.forC.cond &&
                                VexCheck_evalConstBoolWithInits((*s).as.forC.cond,
                                                                (*s).as.forC.inits,
                                                                (*s).as.forC.initCount,
                                                                &knownCond);
                bool isAlwaysFalse = hasKnown && !knownCond;
                bool isEmptyOrTrue = !(*s).as.forC.cond ||
                                     ((*(*s).as.forC.cond).kind == VEX_EXPR_BOOL && (*(*s).as.forC.cond).as.boolVal);
                bool stepMutates = (*s).as.forC.stepStmt != nullptr;
                bool isInvariant = !stepMutates && (*s).as.forC.cond && !isAlwaysFalse &&
                                   VexCheck_condDependsOnlyOnFinal(sc, (*s).as.forC.cond,
                                                                   (*s).as.forC.cond, (*s).as.forC.step,
                                                                   (*s).as.forC.body, (*s).as.forC.bodyCount);
                if ((isEmptyOrTrue || isInvariant) &&
                    !VexCheck_loopHasReachableExit(sc, (*s).as.forC.body, (*s).as.forC.bodyCount,
                                                   (*s).as.forC.cond, (*s).as.forC.step,
                                                   (*s).as.forC.body, (*s).as.forC.bodyCount, true)) {
                    vex_err_infinite_loop_diag((*sc).filename, (u32)((*s).line), (u32)((*s).col), isEmptyOrTrue
                                ? "infinite loop has no reachable non-final exit"
                                : "loop condition is invariant (never mutated in loop) and has no reachable non-final exit");
                    (*sc).hadError = true;
                }
                VexCheck_checkLoopBody(sc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_FOR_IN: {
                bytes loopSaved = (*sc).count;
                if (VexCheck_isReservedPrimitive((*s).as.forIn.varName)) {
                    vex_err_lex_004_loop_variable_shadows_reserved_primitive((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.varName.data, (bytes)((i32) (*s).as.forIn.varName.len)));
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.forIn.iterable);
                VexInferredType itTy = VexCheck_inferType(sc, (*s).as.forIn.iterable);
                if (itTy.isKnown && !itTy.isSlice &&
                    !VexStr_equalsC(itTy.name, "Range") &&
                    !VexStr_equalsC(itTy.name, "any") &&
                    !VexCheck_isSubclassOf(sc, itTy.name, VexStr_fromC("Iterable"))) {
                    vex_err_type_iterable_must_slice_t_range((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)));
                    (*sc).hadError = true;
                } else if (itTy.isKnown && (*s).as.forIn.typeName.len > 0u &&
                           !VexStr_equalsC(itTy.name, "any") &&
                           !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, (*s).as.forIn.typeName)) &&
                           !((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, itTy.name))) {
                    if (itTy.isSlice) {
                        VexInferredType elemTy;
                        elemTy.name = itTy.name;
                        elemTy.isSlice = false;
                        elemTy.isLiteral = false;
                        elemTy.isKnown = true;
                        if (!VexCheck_typesCompatible(sc, (*s).as.forIn.typeName, (*s).as.forIn.isSlice, elemTy)) {
                            vex_err_cast_variable_type_does_not_match((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.typeName.data, (bytes)((i32) (*s).as.forIn.typeName.len)), (*s).as.forIn.isSlice ? "[]" : "", VexStr_fromParts(itTy.name.data, (bytes)((i32) itTy.name.len)));
                            (*sc).hadError = true;
                        }
                    } else if (VexStr_equalsC(itTy.name, "Range")) {
                        if ((*s).as.forIn.isSlice || !VexCheck_isIntType((*s).as.forIn.typeName)) {
                            vex_err_cast_over_range_requires_integer_variable((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*s).as.forIn.typeName.data, (bytes)((i32) (*s).as.forIn.typeName.len)), (*s).as.forIn.isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        }
                    }
                }
                VexStr loopTy = (*s).as.forIn.typeName;
                if (loopTy.len == 0u) {
                    if (itTy.isKnown && itTy.isSlice) {
                        loopTy = itTy.name;
                    } else if (itTy.isKnown && VexStr_equalsC(itTy.name, "Range")) {
                        loopTy = VexStr_fromC("i64");
                    }
                }
                VexScope_add(sc, (*s).as.forIn.varName, loopTy,
                             (*s).as.forIn.isSlice, (*s).as.forIn.isFinal,
                             (*s).as.forIn.isAtomic, false, false, 0u, (*s).line);
                VexCheck_checkLoopBody(sc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*sc).count = loopSaved;
                break;
            }

            case VEX_STMT_SWITCH: {
                VexCheck_exprLiveness(sc, (*s).as.switchStmt.expr);
                if ((*s).as.switchStmt.caseCount == 0u) {
                    vex_warn_switch_empty_switch_statement((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                }
                VexInferredType swTy = VexCheck_inferType(sc, (*s).as.switchStmt.expr);
                if (swTy.isKnown && (swTy.isSlice ||
                                     (!VexCheck_isIntType(swTy.name) &&
                                      !VexStr_equalsC(swTy.name, "int_lit") &&
                                      !VexStr_equalsC(swTy.name, "utf8") &&
                                      !VexStr_equalsC(swTy.name, "string") &&
                                      !VexStr_equalsC(swTy.name, "any") &&
                                      !VexCheck_isEnumType(sc, swTy.name) &&
                                      !VexCheck_isPrimWrapperType(sc, swTy.name)))) {
                    vex_err_switch_switch_expression_must_integer_utf8((*sc).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts(swTy.name.data, (bytes)((i32) swTy.name.len)), swTy.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                VexCheck_switchExhaustive(sc, s);
                bytes snapN = (*sc).count;
                VexLiveState *before = nullptr;
                VexLiveState *merged = nullptr;
                bool *beforeNull = nullptr;
                bool *mergedNull = nullptr;
                if (snapN > 0u) {
                    before = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    merged = (VexLiveState*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(VexLiveState));
                    beforeNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    mergedNull = (bool*) VexCompilerArena_alloc((*sc).arena, snapN * sizeof(bool));
                    for (bytes k = 0u; k < snapN; k++) {
                        before[k] = (*sc).vars[k].state;
                        merged[k] = (*sc).vars[k].state;
                        beforeNull[k] = (*sc).vars[k].isNullKnown;
                        mergedNull[k] = (*sc).vars[k].isNullKnown;
                    }
                }
                (*sc).switchDepth = (*sc).switchDepth + 1u;
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes k = 0u; k < snapN; k++) {
                        (*sc).vars[k].state = before[k];
                        (*sc).vars[k].isNullKnown = beforeNull[k];
                    }
                    for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                        VexCheck_exprLiveness(sc, (*s).as.switchStmt.cases[c].values[vi]);
                    }
                    VexCheck_stmts(sc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount);
                    bool caseExits = VexCheck_stmtsAlwaysExit(
                        sc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount, false);
                    if (!caseExits) {
                        for (bytes k = 0u; k < snapN; k++) {
                            if ((*sc).vars[k].state == VEX_LIVE_DECONSTRUCTED) {
                                merged[k] = VEX_LIVE_DECONSTRUCTED;
                            }
                            if ((*sc).vars[k].isNullKnown) {
                                mergedNull[k] = true;
                            }
                        }
                    }
                }
                (*sc).switchDepth = (*sc).switchDepth - 1u;
                for (bytes k = 0u; k < snapN; k++) {
                    (*sc).vars[k].state = merged[k];
                    (*sc).vars[k].isNullKnown = mergedNull[k];
                }
                break;
            }

            case VEX_STMT_BREAK:
                if ((*sc).loopDepth == 0u && (*sc).switchDepth == 0u) {
                    vex_err_ctrl_break_only_valid_inside_loop((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_CONTINUE:
                if ((*sc).loopDepth == 0u) {
                    vex_err_ctrl_continue_only_valid_inside_loop((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_EXPR:
                if ((*s).as.exprStmt.expr && !VexCheck_exprHasSideEffect((*s).as.exprStmt.expr)) {
                    readonly VexExpr *se = (*s).as.exprStmt.expr;
                    string hint = "";
                    if ((*se).kind == VEX_EXPR_BINARY) {
                        if ((*se).as.binary.op == VEX_TOK_GTE) {
                            hint = " (did you mean '>>='?)";
                        } else if ((*se).as.binary.op == VEX_TOK_LTE) {
                            hint = " (did you mean '<<='?)";
                        } else if ((*se).as.binary.op == VEX_TOK_EQ) {
                            hint = " (did you mean '='?)";
                        }
                    }
                    vex_err_op_no_effect_expression_statement_has_no_side((*sc).filename, (u32)((*s).line), (u32)((*s).col), hint);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.exprStmt.expr);
                break;

            case VEX_STMT_BLOCK:
                vex_warn_block_standalone_bare_block((*sc).filename, (u32)((*s).line), (u32)((*s).col));
                VexCheck_stmts(sc, (*s).as.block.stmts, (*s).as.block.count);
                break;
        }
    }
    for (bytes k = savedCount; k < (*sc).count; k++) {
        readonly VexLocalVar *uv = &(*sc).vars[k];
        if (!(*uv).wasRead && !(*uv).isParam && (*uv).name.len > 0u &&
            (*uv).name.data[0] != '_' && !VexStr_equalsC((*uv).name, "self")) {
            vex_warn_w_dead_001_unused_local_variable((*sc).filename, (u32)((*uv).declLine), VexStr_fromParts((*uv).name.data, (bytes)((i32) (*uv).name.len)));
        }
    }
    (*sc).scopeDepth = (*sc).scopeDepth - 1u;
    (*sc).count = savedCount;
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
static bool VexCheck_isNonAbiSafeType(VexStr ty)
{
    return VexStr_equalsC(ty, "sync") || VexStr_equalsC(ty, "Sync") ||
           VexStr_equalsC(ty, "lazy") || VexStr_equalsC(ty, "Lazy") ||
           VexStr_equalsC(ty, "reactive") || VexStr_equalsC(ty, "Reactive") ||
           VexStr_equalsC(ty, "future") || VexStr_equalsC(ty, "Future") ||
           VexStr_equalsC(ty, "maybe") || VexStr_equalsC(ty, "Maybe") ||
           VexStr_equalsC(ty, "probable") || VexStr_equalsC(ty, "Probable") ||
           VexStr_equalsC(ty, "virtual") || VexStr_equalsC(ty, "Virtual") ||
           VexStr_equalsC(ty, "mail") || VexStr_equalsC(ty, "Mail") ||
           VexStr_equalsC(ty, "parallel") || VexStr_equalsC(ty, "Parallel");
}

static bool VexCheck_endsWithC(VexStr s, const char *suffix)
{
    bytes slen = strlen(suffix);
    if (s.len < slen) {
        return false;
    }
    return memcmp(s.data + (s.len - slen), suffix, slen) == 0;
}

static bool VexCheck_isValidExternTarget(VexStr hdr)
{
    if (hdr.len == 0u) {
        return false;
    }
    return VexCheck_endsWithC(hdr, ".h") ||
           VexCheck_endsWithC(hdr, ".hpp") ||
           VexCheck_endsWithC(hdr, ".class") ||
           VexCheck_endsWithC(hdr, ".jar") ||
           VexCheck_endsWithC(hdr, ".so") ||
           VexCheck_endsWithC(hdr, ".dylib") ||
           VexCheck_endsWithC(hdr, ".dll") ||
           VexCheck_endsWithC(hdr, ".a") ||
           VexCheck_endsWithC(hdr, ".o") ||
           VexCheck_endsWithC(hdr, ".wasm");
}

static fn VexCheck_checkUnusedVars(VexScope *sc)
{
    readonly VexMethod *meth = (*sc).currentMethod;
    bool skipParams = meth && ((*meth).isOverride || (*meth).isAbstract || (*meth).isIntrinsic);
    for (bytes k = 0u; k < (*sc).count; k++) {
        readonly VexLocalVar *v = &(*sc).vars[k];
        if ((*v).wasRead || (*v).name.len == 0u || (*v).name.data[0] == '_' ||
            VexStr_equalsC((*v).name, "self")) {
            continue;
        }
        if ((*v).isParam) {
            if (skipParams) {
                continue;
            }
            if (meth && VexStr_equalsC((*meth).name, "main") && VexStr_equalsC((*v).name, "args")) {
                continue;
            }
            vex_warn_w_dead_002_unused_parameter((*sc).filename, (u32)((*v).declLine), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
        } else {
            vex_warn_w_dead_001_unused_local_variable((*sc).filename, (u32)((*v).declLine), VexStr_fromParts((*v).name.data, (bytes)((i32) (*v).name.len)));
        }
    }
}

static bool VexCheck_isBitwiseOp(VexTokenKind op)
{
    return op == VEX_TOK_AMP || op == VEX_TOK_PIPE || op == VEX_TOK_CARET;
}

static bool VexCheck_isCmpOrLogicOp(VexTokenKind op)
{
    return op == VEX_TOK_EQ || op == VEX_TOK_NEQ ||
           op == VEX_TOK_LT || op == VEX_TOK_LTE ||
           op == VEX_TOK_GT || op == VEX_TOK_GTE ||
           op == VEX_TOK_AND || op == VEX_TOK_OR;
}

static u32 VexCheck_numWidth(VexStr ty)
{
    if (VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "u8")) {
        return 8u;
    }
    if (VexStr_equalsC(ty, "i16") || VexStr_equalsC(ty, "u16") ||
        VexStr_equalsC(ty, "f16") || VexStr_equalsC(ty, "b16")) {
        return 16u;
    }
    if (VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "u32") || VexStr_equalsC(ty, "f32")) {
        return 32u;
    }
    if (VexStr_equalsC(ty, "i64") || VexStr_equalsC(ty, "u64") ||
        VexStr_equalsC(ty, "f64") || VexStr_equalsC(ty, "bytes")) {
        return 64u;
    }
    if (VexStr_equalsC(ty, "i128") || VexStr_equalsC(ty, "u128")) {
        return 128u;
    }
    return 0u;
}

typedef struct VexPlannedLocal {
    VexStr name;
    VexStr typeName;
    u32    line;
    u32    col;
    bool   isReactive;
    bool   reactiveMutated;
    bool   reactiveHooked;
    bool   isFuture;
    bool   futureChecked;
    bool   isVirtual;
    bool   isSync;
} VexPlannedLocal;

typedef struct VexPlannedCtx {
    readonly VexOverseer *ov;
    readonly VexFile     *file;
    bool                 *ok;
    bool                  inHotcode;
    bool                  inTaskLambda;
    u32                   loopDepth;
    VexPlannedLocal       locals[128];
    bytes                 localCount;
    bool                  usedField[256];
    bool                  usedMethod[256];
    bool                  usedImport[256];
} VexPlannedCtx;

static VexPlannedLocal *VexPlanned_findLocal(VexPlannedCtx *pc, VexStr name)
{
    for (bytes i = (*pc).localCount; i > 0u; i--) {
        if (VexStr_equals((*pc).locals[i - 1u].name, name)) {
            return &(*pc).locals[i - 1u];
        }
    }
    return nullptr;
}

static fn VexPlanned_markImportType(VexPlannedCtx *pc, VexStr ty)
{
    if (ty.len == 0u) {
        return;
    }
    for (bytes i = 0u; i < (*(*pc).file).importCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).imports[i].className, ty)) {
            (*pc).usedImport[i] = true;
        }
    }
}

static fn VexPlanned_markMemberName(VexPlannedCtx *pc, VexStr name)
{
    for (bytes i = 0u; i < (*(*pc).file).fieldCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).fields[i].name, name)) {
            (*pc).usedField[i] = true;
        }
    }
    for (bytes i = 0u; i < (*(*pc).file).methodCount && i < 256u; i++) {
        if (VexStr_equals((*(*pc).file).methods[i].name, name)) {
            (*pc).usedMethod[i] = true;
        }
    }
    VexPlanned_markImportType(pc, name);
}

static fn VexPlanned_walkStmts(VexPlannedCtx *pc, VexStmt *readonly *stmts, bytes count);

static fn VexPlanned_walkExpr(VexPlannedCtx *pc, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            VexPlanned_markMemberName(pc, (*e).as.lit);
            VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*e).as.lit);
            if (loc && (*loc).isSync && (*pc).inHotcode && (*pc).loopDepth > 0u) {
                vex_warn_w_thread_004_sync_in_hotcode_loop((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
            }
            if ((*pc).inTaskLambda) {
                for (bytes m = 0u; m < (*(*pc).file).modVarCount; m++) {
                    readonly VexModuleVar *mv = &(*(*pc).file).modVars[m];
                    if (VexStr_equals((*mv).name, (*e).as.lit) &&
                        !(*mv).isAtomic && !(*mv).isFinal &&
                        !VexStr_equalsC((*mv).typeName, "sync") &&
                        !VexStr_equalsC((*mv).typeName, "Sync")) {
                        vex_warn_w_thread_003_unprotected_module_var((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            VexPlanned_markMemberName(pc, (*e).as.member.field);
            VexPlanned_walkExpr(pc, (*e).as.member.object);
            break;
        }
        case VEX_EXPR_BINARY: {
            VexTokenKind op = (*e).as.binary.op;
            readonly VexExpr *lhs = (*e).as.binary.left;
            readonly VexExpr *rhs = (*e).as.binary.right;
            if ((VexCheck_isBitwiseOp(op) &&
                 ((lhs && (*lhs).kind == VEX_EXPR_BINARY && VexCheck_isCmpOrLogicOp((*lhs).as.binary.op)) ||
                  (rhs && (*rhs).kind == VEX_EXPR_BINARY && VexCheck_isCmpOrLogicOp((*rhs).as.binary.op)))) ||
                (VexCheck_isCmpOrLogicOp(op) &&
                 ((lhs && (*lhs).kind == VEX_EXPR_BINARY && VexCheck_isBitwiseOp((*lhs).as.binary.op)) ||
                  (rhs && (*rhs).kind == VEX_EXPR_BINARY && VexCheck_isBitwiseOp((*rhs).as.binary.op))))) {
                vex_warn_w_shadow_004_precedence_ambiguity((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
            }
            VexPlanned_walkExpr(pc, lhs);
            VexPlanned_walkExpr(pc, rhs);
            break;
        }
        case VEX_EXPR_UNARY:
            VexPlanned_walkExpr(pc, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexPlanned_walkExpr(pc, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_CAST: {
            VexStr dstTy = (*e).as.cast.typeName;
            VexPlanned_markImportType(pc, dstTy);
            readonly VexExpr *opnd = (*e).as.cast.operand;
            if (opnd && (*opnd).kind == VEX_EXPR_FLOAT &&
                (VexStr_equalsC(dstTy, "f16") || VexStr_equalsC(dstTy, "b16") || VexStr_equalsC(dstTy, "f32"))) {
                char buf[128];
                bytes blen = (*opnd).as.lit.len < 127u ? (*opnd).as.lit.len : 127u;
                memcpy(buf, (*opnd).as.lit.data, blen);
                buf[blen] = '\0';
                double fv = strtod(buf, nullptr);
                if (fv < 0.0) {
                    fv = -fv;
                }
                if ((VexStr_equalsC(dstTy, "f16") && fv > 65504.0) ||
                    (VexStr_equalsC(dstTy, "f32") && fv > 3.4028235e38)) {
                    vex_err_cast_wide_literal_range((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    *(*pc).ok = false;
                }
            } else if (opnd && (*opnd).kind == VEX_EXPR_IDENT) {
                VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*opnd).as.lit);
                if (loc) {
                    u32 sw = VexCheck_numWidth((*loc).typeName);
                    u32 dw = VexCheck_numWidth(dstTy);
                    if (sw > 0u && dw > 0u && dw < sw) {
                        vex_warn_w_num_002_narrowing_cast((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    }
                }
            }
            VexPlanned_walkExpr(pc, opnd);
            break;
        }
        case VEX_EXPR_CALL: {
            bool isTaskCall = false;
            if ((*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr cn = (*(*e).as.call.callee).as.lit;
                    if (VexStr_equalsC(cn, "probable") || VexStr_equalsC(cn, "Probable")) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            readonly VexExpr *arg = (*e).as.call.args[ai];
                            if (arg && (*arg).kind == VEX_EXPR_FLOAT) {
                                char buf[128];
                                bytes blen = (*arg).as.lit.len < 127u ? (*arg).as.lit.len : 127u;
                                memcpy(buf, (*arg).as.lit.data, blen);
                                buf[blen] = '\0';
                                double pv = strtod(buf, nullptr);
                                if (pv < 0.0 || pv > 1.0) {
                                    vex_err_prob_range_out_of_unit_interval((*(*pc).file).filename, (u32)((*arg).line), (u32)((*arg).col));
                                    *(*pc).ok = false;
                                }
                            }
                        }
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr on = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr mn = (*(*e).as.call.callee).as.member.field;
                    if (VexStr_equalsC(on, "Thread") || VexStr_equalsC(on, "Future") || VexStr_equalsC(on, "Parallel")) {
                        isTaskCall = true;
                    }
                    if ((VexStr_equalsC(on, "probable") || VexStr_equalsC(on, "Probable")) &&
                        (*e).as.call.argCount > 0u) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            readonly VexExpr *arg = (*e).as.call.args[ai];
                            if (arg && (*arg).kind == VEX_EXPR_FLOAT) {
                                char buf[128];
                                bytes blen = (*arg).as.lit.len < 127u ? (*arg).as.lit.len : 127u;
                                memcpy(buf, (*arg).as.lit.data, blen);
                                buf[blen] = '\0';
                                double pv = strtod(buf, nullptr);
                                if (pv < 0.0 || pv > 1.0) {
                                    vex_err_prob_range_out_of_unit_interval((*(*pc).file).filename, (u32)((*arg).line), (u32)((*arg).col));
                                    *(*pc).ok = false;
                                }
                            }
                        }
                    }
                    VexPlannedLocal *loc = VexPlanned_findLocal(pc, on);
                    if (loc) {
                        if ((*loc).isVirtual && (*pc).loopDepth > 0u &&
                            (VexStr_equalsC(mn, "read") || VexStr_equalsC(mn, "get") || VexStr_equalsC(mn, "download"))) {
                            vex_warn_w_mem_003_virtual_gpu_readback_loop((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        }
                        if ((*loc).isFuture) {
                            if (VexStr_equalsC(mn, "isReady") || VexStr_equalsC(mn, "isDone")) {
                                (*loc).futureChecked = true;
                            } else if ((VexStr_equalsC(mn, "get") || VexStr_equalsC(mn, "await") || VexStr_equalsC(mn, "wait")) &&
                                       !(*loc).futureChecked && ((*pc).inHotcode || (*pc).loopDepth > 0u)) {
                                vex_warn_w_mem_005_future_unchecked_read((*(*pc).file).filename, (u32)((*e).line), (u32)((*e).col));
                            }
                        }
                        if ((*loc).isReactive) {
                            if (VexStr_equalsC(mn, "subscribe") || VexStr_equalsC(mn, "onChange") ||
                                VexStr_equalsC(mn, "watch") || VexStr_equalsC(mn, "hook")) {
                                (*loc).reactiveHooked = true;
                            } else if (VexStr_equalsC(mn, "set") || VexStr_equalsC(mn, "update")) {
                                (*loc).reactiveMutated = true;
                            }
                        }
                    }
                }
            }
            VexPlanned_walkExpr(pc, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                bool prevTask = (*pc).inTaskLambda;
                if (isTaskCall && (*e).as.call.args[i] && (*(*e).as.call.args[i]).kind == VEX_EXPR_LAMBDA) {
                    (*pc).inTaskLambda = true;
                }
                VexPlanned_walkExpr(pc, (*e).as.call.args[i]);
                (*pc).inTaskLambda = prevTask;
            }
            break;
        }
        case VEX_EXPR_INDEX:
            VexPlanned_walkExpr(pc, (*e).as.index.object);
            VexPlanned_walkExpr(pc, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexPlanned_walkExpr(pc, (*e).as.slice.object);
            VexPlanned_walkExpr(pc, (*e).as.slice.start);
            VexPlanned_walkExpr(pc, (*e).as.slice.end);
            break;
        case VEX_EXPR_LAMBDA:
            VexPlanned_walkStmts(pc, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            break;
        default:
            break;
    }
}

static fn VexPlanned_walkStmts(VexPlannedCtx *pc, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                VexPlanned_markImportType(pc, (*s).as.varDecl.typeName);
                for (bytes g = 0u; g < (*s).as.varDecl.genericArgCount; g++) {
                    VexPlanned_markImportType(pc, (*s).as.varDecl.genericArgs[g]);
                }
                if ((*s).as.varDecl.hasIntention && (*s).as.varDecl.init &&
                    (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK &&
                    (*s).as.varDecl.varName.len == 0u) {
                    vex_warn_w_empty_002_blank_intention_reason((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                }
                if ((*pc).localCount < 128u) {
                    VexPlannedLocal *loc = &(*pc).locals[(*pc).localCount];
                    memset(loc, 0, sizeof(VexPlannedLocal));
                    (*loc).name = (*s).as.varDecl.varName;
                    (*loc).typeName = (*s).as.varDecl.typeName;
                    (*loc).line = (*s).line;
                    (*loc).col = (*s).col;
                    (*loc).isReactive = VexStr_equalsC((*loc).typeName, "reactive") || VexStr_equalsC((*loc).typeName, "Reactive");
                    (*loc).isFuture = VexStr_equalsC((*loc).typeName, "future") || VexStr_equalsC((*loc).typeName, "Future");
                    (*loc).isVirtual = VexStr_equalsC((*loc).typeName, "virtual") || VexStr_equalsC((*loc).typeName, "Virtual");
                    (*loc).isSync = VexStr_equalsC((*loc).typeName, "sync") || VexStr_equalsC((*loc).typeName, "Sync");
                    (*pc).localCount = (*pc).localCount + 1u;
                }
                VexPlanned_walkExpr(pc, (*s).as.varDecl.init);
                break;
            }
            case VEX_STMT_ASSIGN: {
                if ((*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_IDENT) {
                    VexPlannedLocal *loc = VexPlanned_findLocal(pc, (*(*s).as.assign.target).as.lit);
                    if (loc && (*loc).isReactive) {
                        (*loc).reactiveMutated = true;
                    }
                }
                VexPlanned_walkExpr(pc, (*s).as.assign.target);
                VexPlanned_walkExpr(pc, (*s).as.assign.value);
                break;
            }
            case VEX_STMT_IF:
                VexPlanned_walkExpr(pc, (*s).as.ifStmt.cond);
                VexPlanned_walkStmts(pc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexPlanned_walkStmts(pc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexPlanned_walkExpr(pc, (*s).as.whileStmt.cond);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexPlanned_walkExpr(pc, (*s).as.forC.inits[k].init);
                }
                VexPlanned_walkExpr(pc, (*s).as.forC.cond);
                VexPlanned_walkExpr(pc, (*s).as.forC.step);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_FOR_IN:
                VexPlanned_walkExpr(pc, (*s).as.forIn.iterable);
                (*pc).loopDepth = (*pc).loopDepth + 1u;
                VexPlanned_walkStmts(pc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                (*pc).loopDepth = (*pc).loopDepth - 1u;
                break;
            case VEX_STMT_SWITCH:
                VexPlanned_walkExpr(pc, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    VexPlanned_walkStmts(pc, (*s).as.switchStmt.cases[c].body, (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_RETURN:
                VexPlanned_walkExpr(pc, (*s).as.ret.value);
                break;
            case VEX_STMT_DECONSTRUCT:
                VexPlanned_walkExpr(pc, (*s).as.decon.target);
                break;
            case VEX_STMT_BLOCK:
                VexPlanned_walkStmts(pc, (*s).as.block.stmts, (*s).as.block.count);
                break;
            case VEX_STMT_EXPR: {
                readonly VexExpr *ex = (*s).as.exprStmt.expr;
                if (!ex) {
                    vex_warn_w_empty_006_redundant_semicolon((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    break;
                }
                if ((*ex).kind == VEX_EXPR_CALL && (*ex).as.call.callee &&
                    (*(*ex).as.call.callee).kind == VEX_EXPR_MEMBER) {
                    VexStr mname = (*(*ex).as.call.callee).as.member.field;
                    for (bytes mi = 0u; mi < (*(*pc).file).methodCount; mi++) {
                        readonly VexMethod *rm = &(*(*pc).file).methods[mi];
                        if (VexStr_equals((*rm).name, mname) &&
                            (*rm).returnType.len > 0u &&
                            !VexStr_equalsC((*rm).returnType, "fn") &&
                            !(*rm).isConstruct) {
                            vex_warn_w_dead_008_discarded_return_value((*(*pc).file).filename, (u32)((*s).line), (u32)((*s).col));
                            break;
                        }
                    }
                }
                VexPlanned_walkExpr(pc, ex);
                break;
            }
            default:
                break;
        }
    }
}

static fn VexCheck_runPlannedChecks(readonly VexOverseer *ov, readonly VexFile *f, bool *ok)
{
    if ((*f).isPrimitive && (*f).hasExplicitStruct && (*f).fieldCount == 0u) {
        vex_warn_w_empty_003_redundant_primitive_struct((*f).filename, 1u, 1u);
    }
    for (bytes eb = 0u; eb < (*f).externCount; eb++) {
        readonly VexExternBlock *blk = &(*f).externs[eb];
        if (VexCheck_endsWithC((*blk).header, ".class") || VexCheck_endsWithC((*blk).header, ".jar")) {
            for (bytes ef = 0u; ef < (*blk).fnCount; ef++) {
                VexStr fnName = (*blk).fns[ef].name;
                if (fnName.len > 0u && fnName.data[0] == '_') {
                    vex_err_extern_static_non_static_symbol((*f).filename, (u32)((*blk).fns[ef].line), 1u);
                    *ok = false;
                }
            }
        }
    }
    VexPlannedCtx pc;
    memset(&pc, 0, sizeof(VexPlannedCtx));
    pc.ov = ov;
    pc.file = f;
    pc.ok = ok;
    VexPlanned_markImportType(&pc, (*f).parentName);
    for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
        VexPlanned_markImportType(&pc, (*f).fields[fi].typeName);
        for (bytes g = 0u; g < (*f).fields[fi].genericArgCount; g++) {
            VexPlanned_markImportType(&pc, (*f).fields[fi].genericArgs[g]);
        }
    }
    for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
        readonly VexMethod *meth = &(*f).methods[mi];
        VexPlanned_markImportType(&pc, (*meth).returnType);
        pc.localCount = 0u;
        pc.inHotcode = (*f).isHotcode || (*meth).isHotcode;
        pc.inTaskLambda = false;
        pc.loopDepth = 0u;
        for (bytes pi = 0u; pi < (*meth).paramCount; pi++) {
            VexPlanned_markImportType(&pc, (*meth).params[pi].typeName);
            if (pc.localCount < 128u && (*meth).params[pi].name.len > 0u) {
                VexPlannedLocal *loc = &pc.locals[pc.localCount];
                memset(loc, 0, sizeof(VexPlannedLocal));
                (*loc).name = (*meth).params[pi].name;
                (*loc).typeName = (*meth).params[pi].typeName;
                (*loc).line = (*meth).params[pi].line;
                (*loc).col = 1u;
                (*loc).isReactive = VexStr_equalsC((*loc).typeName, "reactive") || VexStr_equalsC((*loc).typeName, "Reactive");
                (*loc).isFuture = VexStr_equalsC((*loc).typeName, "future") || VexStr_equalsC((*loc).typeName, "Future");
                (*loc).isVirtual = VexStr_equalsC((*loc).typeName, "virtual") || VexStr_equalsC((*loc).typeName, "Virtual");
                (*loc).isSync = VexStr_equalsC((*loc).typeName, "sync") || VexStr_equalsC((*loc).typeName, "Sync");
                pc.localCount = pc.localCount + 1u;
            }
        }
        VexPlanned_walkStmts(&pc, (*meth).body, (*meth).bodyCount);
        for (bytes li = 0u; li < pc.localCount; li++) {
            if (pc.locals[li].isReactive && pc.locals[li].reactiveMutated && !pc.locals[li].reactiveHooked) {
                vex_warn_w_mem_006_reactive_no_hooks((*f).filename, (u32)(pc.locals[li].line), (u32)(pc.locals[li].col));
            }
        }
    }
    if (!(*f).isPrimitive) {
        for (bytes fi = 0u; fi < (*f).fieldCount && fi < 256u; fi++) {
            if ((*f).fields[fi].isPrivate && !pc.usedField[fi]) {
                vex_warn_w_dead_003_unused_private_member((*f).filename, (u32)((*f).fields[fi].line), 1u);
            }
        }
        for (bytes mi = 0u; mi < (*f).methodCount && mi < 256u; mi++) {
            if ((*f).methods[mi].isPrivate && !(*f).methods[mi].isConstruct && !(*f).methods[mi].isIntrinsic && !pc.usedMethod[mi]) {
                vex_warn_w_dead_003_unused_private_member((*f).filename, (u32)((*f).methods[mi].line), 1u);
            }
        }
    }
    for (bytes ii = 0u; ii < (*f).importCount && ii < 256u; ii++) {
        if (!pc.usedImport[ii]) {
            vex_warn_w_dead_004_unused_import((*f).filename, (u32)((*f).imports[ii].line), 1u);
        }
    }
}

bool vex_check_program(readonly VexOverseer *ov, VexCompilerArena *arena,
                       readonly VexFile *files, bytes fileCount)
{
    bool ok = true;
    g_vexCheckHadWarning = false;
    vex_diag_set_warn_hook(VexCheck_onWarn);

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];

        for (bytes g = 0u; g < (*f).genericParamCount; g++) {
            VexStr gp = (*f).genericParams[g];
            if (VexCheck_findClass(files, fileCount, gp) != nullptr ||
                VexCheck_findEnum(files, fileCount, gp) != nullptr) {
                vex_warn_w_shadow_003_generic_type_parameter_shadows_class((*f).filename, VexStr_fromParts(gp.data, (bytes)((i32) gp.len)), VexStr_fromParts(gp.data, (bytes)((i32) gp.len)));
            }
        }

        for (bytes a = 0u; a < (*f).annotCount; a++) {
            VexAnnotUse au = (*f).annots[a];
            if (au.owner.len == 0u &&
                (VexStr_equalsC(au.name, "getter") || VexStr_equalsC(au.name, "override") ||
                 VexStr_equalsC(au.name, "intrinsic") || VexStr_equalsC(au.name, "discrete") ||
                 VexStr_equalsC(au.name, "handle") || VexStr_equalsC(au.name, "scalar"))) {
                vex_err_annot_target_not_allowed_class_declaration((*f).filename, (u32)(au.line), VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)));
                ok = false;
            }
        }

        for (bytes fk = 0u; fk < (*f).fieldCount; fk++) {
            readonly VexField *fld = &(*f).fields[fk];
            for (bytes a = 0u; a < (*fld).annotCount; a++) {
                VexAnnotUse au = (*fld).annots[a];
                if (au.owner.len == 0u &&
                    (VexStr_equalsC(au.name, "hotcode") || VexStr_equalsC(au.name, "hot") ||
                     VexStr_equalsC(au.name, "override") || VexStr_equalsC(au.name, "sealed") ||
                     VexStr_equalsC(au.name, "primitive") || VexStr_equalsC(au.name, "intrinsic") ||
                     VexStr_equalsC(au.name, "discrete") || VexStr_equalsC(au.name, "handle") ||
                     VexStr_equalsC(au.name, "scalar"))) {
                    vex_err_annot_target_not_allowed_struct_field((*f).filename, (u32)(au.line), VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)), VexStr_fromParts((*fld).name.data, (bytes)((i32) (*fld).name.len)));
                    ok = false;
                }
            }
        }

        for (bytes eb = 0u; eb < (*f).externCount; eb++) {
            readonly VexExternBlock *blk = &(*f).externs[eb];
            if (!VexCheck_isValidExternTarget((*blk).header)) {
                vex_err_extern_file_unsupported_invalid_extern_target_expected((*f).filename, (u32)((*blk).line), VexStr_fromParts((*blk).header.data, (bytes)((i32) (*blk).header.len)));
                ok = false;
            }
            for (bytes ef = 0u; ef < (*blk).fnCount; ef++) {
                readonly VexExternFn *efn = &(*blk).fns[ef];
                if (VexCheck_isNonAbiSafeType((*efn).returnType)) {
                    vex_err_extern_abi_non_abi_safe_type_cannot((*f).filename, (u32)((*efn).line), VexStr_fromParts((*efn).returnType.data, (bytes)((i32) (*efn).returnType.len)), (*efn).returnIsSlice ? "[]" : "", VexStr_fromParts((*efn).name.data, (bytes)((i32) (*efn).name.len)));
                    ok = false;
                }
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            for (bytes a = 0u; a < (*meth).annotCount; a++) {
                VexAnnotUse au = (*meth).annots[a];
                if (au.owner.len == 0u &&
                    (VexStr_equalsC(au.name, "sealed") || VexStr_equalsC(au.name, "scalar") ||
                     VexStr_equalsC(au.name, "handle"))) {
                    vex_err_annot_target_not_allowed_method((*f).filename, (u32)(au.line), VexStr_fromParts(au.name.data, (bytes)((i32) au.name.len)), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
            }
            if ((*meth).isGetter && !(*meth).isAbstract && (*meth).hasSelf &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                VexCheck_stmtsMutatesState(f, (*meth).body, (*meth).bodyCount)) {
                vex_err_getter_getter_must_not_mutate_object((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if ((*meth).isIntrinsic || (*meth).isAbstract) {
                continue;
            }

            VexScope sc;
            sc.overseer = ov;
            sc.outerScope = nullptr;
            sc.arena = arena;
            sc.files = files;
            sc.fileCount = fileCount;
            sc.currentFile = f;
            sc.currentMethod = meth;
            bool isDisc = (*f).isDiscrete || (*meth).isDiscrete;
            sc.inDiscrete = isDisc;
            sc.inHotcode = (*f).isHotcode || (*meth).isHotcode || isDisc;
            sc.inCallCallee = false;
            sc.vars = nullptr;
            sc.count = 0u;
            sc.cap = 0u;
            sc.filename = (*f).filename;
            sc.loopDepth = 0u;
            sc.switchDepth = 0u;
            sc.scopeDepth = 0u;
            sc.nextGroupId = 1u;
            sc.deconSelfFields = nullptr;
            sc.deconSelfLines = nullptr;
            sc.deconSelfCount = 0u;
            sc.hadError = false;

            if (isDisc) {
                if ((*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                    !VexCheck_isGpuLegalType(&sc, (*meth).returnType)) {
                    vex_err_discrete_discrete_method_cannot_return_non((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*meth).returnType.data, (bytes)((i32) (*meth).returnType.len)), (*meth).returnIsSlice ? "[]" : "");
                    ok = false;
                }
                for (bytes rga = 0u; rga < (*meth).returnGenericArgCount; rga++) {
                    VexStr gty = (*meth).returnGenericArgs[rga];
                    if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                        gty.len = gty.len - 2u;
                    }
                    if (!VexCheck_isGpuLegalType(&sc, gty)) {
                        vex_err_discrete_discrete_method_return_type_cannot((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*meth).returnGenericArgs[rga].data, (bytes)((i32) (*meth).returnGenericArgs[rga].len)));
                        ok = false;
                    }
                }
                for (bytes dp = 0u; dp < (*meth).paramCount; dp++) {
                    if ((*meth).params[dp].isVariadic) {
                        vex_err_discrete_discrete_method_cannot_have_variadic((*f).filename, (u32)((*meth).params[dp].line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                        ok = false;
                    } else if ((*meth).params[dp].isFnParam) {
                        vex_err_discrete_discrete_method_cannot_accept_function((*f).filename, (u32)((*meth).params[dp].line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*meth).params[dp].name.data, (bytes)((i32) (*meth).params[dp].name.len)));
                        ok = false;
                    } else {
                        VexStr pty = (*meth).params[dp].typeName.len > 0u
                                     ? (*meth).params[dp].typeName
                                     : ((*meth).params[dp].isSelf ? (*f).className : VexStr_fromC(""));
                        if (!VexCheck_isGpuLegalType(&sc, pty)) {
                            vex_err_discrete_discrete_method_parameter_has_non((*f).filename, (u32)((*meth).params[dp].line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*meth).params[dp].name.data, (bytes)((i32) (*meth).params[dp].name.len)), VexStr_fromParts(pty.data, (bytes)((i32) pty.len)), (*meth).params[dp].isSlice ? "[]" : "");
                            ok = false;
                        }
                        for (bytes pga = 0u; pga < (*meth).params[dp].genericArgCount; pga++) {
                            VexStr gty = (*meth).params[dp].genericArgs[pga];
                            if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                                gty.len = gty.len - 2u;
                            }
                            if (!VexCheck_isGpuLegalType(&sc, gty)) {
                                vex_err_discrete_discrete_method_parameter_cannot_use((*f).filename, (u32)((*meth).params[dp].line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)), VexStr_fromParts((*meth).params[dp].name.data, (bytes)((i32) (*meth).params[dp].name.len)), VexStr_fromParts((*meth).params[dp].genericArgs[pga].data, (bytes)((i32) (*meth).params[dp].genericArgs[pga].len)));
                                ok = false;
                            }
                        }
                    }
                }
            }

            for (bytes p = 0u; p < (*meth).paramCount; p++) {
                if ((*meth).params[p].name.len > 0u && VexScope_findInCurrentScope(&sc, (*meth).params[p].name)) {
                    vex_err_scope_duplicate_parameter((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                    ok = false;
                }
                if (!(*meth).params[p].isVariadic) {
                    if (!(*meth).params[p].isSelf && VexCheck_isReservedPrimitive((*meth).params[p].name)) {
                        vex_err_lex_004_param_shadows_reserved_primitive((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)));
                        ok = false;
                    }
                    if ((*meth).params[p].isHandle && !(*meth).params[p].isSelf) {
                        VexStr hty = (*meth).params[p].typeName;
                        bool hSlice = (*meth).params[p].isSlice;
                        bool allowedDecl = (!hSlice && VexStr_equalsC(hty, "any")) ||
                                           VexCheck_isHandleType(&sc, hty, hSlice);
                        if (!allowedDecl) {
                            vex_err_handle_handle_parameter_cannot_have_non((*f).filename, (u32)((*meth).params[p].line), VexStr_fromParts((*meth).params[p].name.data, (bytes)((i32) (*meth).params[p].name.len)), VexStr_fromParts(hty.data, (bytes)((i32) hty.len)), hSlice ? "[]" : "");
                            ok = false;
                        }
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
                    sc.vars[sc.count - 1u].isParam = true;
                    sc.vars[sc.count - 1u].isHandle = (*meth).params[p].isHandle;
                } else if ((*meth).params[p].name.len > 0u) {
                    VexStr vty = (*meth).params[p].typeName.len > 0u
                                 ? (*meth).params[p].typeName
                                 : VexStr_fromC("string");
                    VexScope_add(&sc,
                                 (*meth).params[p].name,
                                 vty, true,
                                 (*meth).params[p].isFinal,
                                 false, false, false, 0u,
                                 (*meth).params[p].line);
                    sc.vars[sc.count - 1u].isParam = true;
                }
            }
            if ((*meth).isConstruct) {
                for (bytes prev = 0u; prev < m; prev++) {
                    if ((*f).methods[prev].isConstruct &&
                        (*f).methods[prev].paramCount == (*meth).paramCount) {
                        vex_err_ctor_duplicate_constructor_arity_class((*f).filename, (u32)((*meth).line), (bytes)((*meth).paramCount), VexStr_fromParts((*f).className.data, (bytes)((i32) (*f).className.len)));
                        ok = false;
                        break;
                    }
                }
            }
            if (!(*meth).isIntrinsic && (*meth).bodyCount == 0u &&
                !((*meth).isConstruct && (*meth).isPrivate)) {
                vex_warn_empty_empty_method_body((*f).filename, (u32)((*meth).line));
            }
            VexCheck_stmts(&sc, (*meth).body, (*meth).bodyCount);
            VexCheck_checkUnusedVars(&sc);
            if (!(*meth).isIntrinsic && !(*meth).isConstruct &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                !VexCheck_stmtsAlwaysExit(&sc, (*meth).body, (*meth).bodyCount, false)) {
                vex_err_return_non_fn_method_must_return((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if (!(*meth).isIntrinsic && !(*meth).isConstruct && (*meth).name.len > 0u &&
                VexCheck_hasUnconditionalSelfRec(&sc, (*f).className, meth, (*meth).body, (*meth).bodyCount)) {
                vex_err_recursion_unconditional_self_recursion_without_base((*f).filename, (u32)((*meth).line), VexStr_fromParts((*meth).name.data, (bytes)((i32) (*meth).name.len)));
                ok = false;
            }
            if (sc.hadError) {
                ok = false;
            }
        }
        VexCheck_runPlannedChecks(ov, f, &ok);
    }

    if (g_vexCheckStrict && g_vexCheckHadWarning) {
        return false;
    }
    return ok;
}
