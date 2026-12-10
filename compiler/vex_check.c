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

__attribute__((format(printf, 1, 2)))
static fn VexCheck_warnf(const char *fmt, ...)
{
    g_vexCheckHadWarning = true;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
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

static bool VexCheck_isHandleType(readonly VexScope *sc, VexStr typeName, bool isSlice)
{
    if (isSlice || typeName.len == 0u) {
        return false;
    }
    if (typeName.len >= 2u && typeName.data[typeName.len - 2u] == '[' && typeName.data[typeName.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(typeName, "null") || VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array")) {
        return true;
    }
    if (VexStr_equalsC(typeName, "any") || VexStr_equalsC(typeName, "string") ||
        VexCheck_isBuiltinTypeName(typeName)) {
        return false;
    }
    if (VexCheck_findEnum((*sc).files, (*sc).fileCount, typeName) != nullptr) {
        return false;
    }
    if ((*sc).currentFile) {
        for (bytes g = 0u; g < (*(*sc).currentFile).genericParamCount; g++) {
            if (VexStr_equals((*(*sc).currentFile).genericParams[g], typeName)) {
                return (*(*sc).currentFile).genericParamIsHandle != nullptr &&
                       (*(*sc).currentFile).genericParamIsHandle[g];
            }
        }
    }
    readonly VexFile *cls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (cls) {
        return !(*cls).isPrimitive || VexStr_equalsC((*cls).className, "Array");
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
                fprintf(stderr,
                        "%s:%u:%u: qualifier error [FINAL]: cannot mutate final field '%.*s' outside construct\n",
                        (*sc).filename, line, col,
                        (i32) fName.len, fName.data);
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
                fprintf(stderr,
                        "%s:%u:%u: qualifier error [FINAL]: cannot mutate final field '%.*s'\n",
                        (*sc).filename, line, col,
                        (i32) fName.len, fName.data);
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
                VexCheck_warnf(
                        "%s:%u:%u: warning [W-NUM-003]: integer literal %lld cannot be represented exactly in 'f32' (exceeds 2^24)\n",
                        (*sc).filename, line, col, (long long) intVal);
            } else if (VexStr_equalsC(dstTy, "f64") && (intVal > 9007199254740992LL || intVal < -9007199254740992LL)) {
                VexCheck_warnf(
                        "%s:%u:%u: warning [W-NUM-003]: integer literal %lld cannot be represented exactly in 'f64' (exceeds 2^53)\n",
                        (*sc).filename, line, col, (long long) intVal);
            } else if (VexStr_equalsC(dstTy, "f16") && (intVal > 2048LL || intVal < -2048LL)) {
                VexCheck_warnf(
                        "%s:%u:%u: warning [W-NUM-003]: integer literal %lld cannot be represented exactly in 'f16' (exceeds 2^11)\n",
                        (*sc).filename, line, col, (long long) intVal);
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
            fprintf(stderr,
                    "%s:%u:%u: numeric error [FLOAT-INF]: floating-point literal overflows f64 to infinity\n",
                    (*sc).filename, line, col);
            (*sc).hadError = true;
        } else if (hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            fprintf(stderr,
                    "%s:%u:%u: numeric error [FLOAT-INF]: floating-point literal overflows f32 to infinity\n",
                    (*sc).filename, line, col);
            (*sc).hadError = true;
        }
        return;
    }
    if (!isinf(v)) {
        if (VexStr_equalsC(dstTy, "f32") && !hasFSuffix && fabs(v) > 3.4028234663852886e+38) {
            fprintf(stderr,
                    "%s:%u:%u: numeric error [FLOAT-INF]: floating-point literal overflows f32 to infinity\n",
                    (*sc).filename, line, col);
            (*sc).hadError = true;
        } else if (VexStr_equalsC(dstTy, "f16") && fabs(v) > 65504.0) {
            fprintf(stderr,
                    "%s:%u:%u: numeric error [FLOAT-INF]: floating-point literal overflows f16 to infinity\n",
                    (*sc).filename, line, col);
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
            fprintf(stderr,
                    "%s:%u:%u: type error [CAST]: negative integer literal %lld cannot be assigned to unsigned '%.*s'\n",
                    (*sc).filename, line, col, (long long) val,
                    (i32) dstTy.len, dstTy.data);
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
        fprintf(stderr,
                "%s:%u:%u: type error [CAST]: integer literal %lld out of range for '%.*s'\n",
                (*sc).filename, line, col, (long long) val,
                (i32) dstTy.len, dstTy.data);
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
    fprintf(stderr,
            "%s:%u:%u: condition error [COND]: %s condition must be 'bool' or a class handle, got '%.*s%s'\n",
            (*sc).filename, line, col, stmtName,
            (i32) ct.name.len, ct.name.data, ct.isSlice ? "[]" : "");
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
        fprintf(stderr,
                "%s:%u:%u: generic error [GENERIC]: class '%.*s' expects %s%zu generic type argument(s), got %zu\n",
                (*sc).filename, line, col,
                (i32) (*cls).className.len, (*cls).className.data,
                (*cls).hasVariadicGeneric ? "at least " : "",
                (*cls).hasVariadicGeneric ? ((*cls).genericParamCount - 1u) : (*cls).genericParamCount,
                genericArgCount);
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
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC]: 'any' is an opaque pointer, not a concrete type, and cannot be used as a generic type argument in '%.*s<...>'\n",
                    (*sc).filename, line, col, (i32) typeName.len, typeName.data);
            (*sc).hadError = true;
            return;
        }
    }
    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, typeName);
    if (targetCls && (*targetCls).genericParamIsHandle) {
        for (bytes g = 0u; g < genericArgCount; g++) {
            bytes pidx = g < (*targetCls).genericParamCount
                             ? g
                             : ((*targetCls).hasVariadicGeneric && (*targetCls).genericParamCount > 0u
                                    ? (*targetCls).genericParamCount - 1u
                                    : (*targetCls).genericParamCount);
            if (pidx < (*targetCls).genericParamCount && (*targetCls).genericParamIsHandle[pidx]) {
                VexStr argBase = genericArgs[g];
                bool argIsSlice = false;
                if (argBase.len >= 2u && argBase.data[argBase.len - 2u] == '[' && argBase.data[argBase.len - 1u] == ']') {
                    argBase.len = argBase.len - 2u;
                    argIsSlice = true;
                }
                if (!VexCheck_isHandleType(sc, argBase, argIsSlice)) {
                    fprintf(stderr,
                            "%s:%u:%u: generic error [HANDLE]: generic parameter '%.*s' of '%.*s' requires an owned #handle type (class or array<T>), not '%.*s'\n",
                            (*sc).filename, line, col,
                            (i32) (*targetCls).genericParams[pidx].len, (*targetCls).genericParams[pidx].data,
                            (i32) (*targetCls).className.len, (*targetCls).className.data,
                            (i32) genericArgs[g].len, genericArgs[g].data);
                    (*sc).hadError = true;
                }
            }
        }
    }
    if (VexStr_equalsC(typeName, "atomic") || VexStr_equalsC(typeName, "Atomic")) {
        VexStr inner = genericArgs[0];
        bool ok = VexCheck_isScalarAtomicType(inner, false) ||
                  ((*sc).currentFile && VexCheck_isClassGenericParam((*sc).currentFile, inner));
        if (!ok) {
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC-BOUND]: 'atomic<%.*s>' requires a lock-free scalar numeric or bool type\n",
                    (*sc).filename, line, col, (i32) inner.len, inner.data);
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC-BOUND]: 'array<%.*s>' cannot hold '%.*s' elements\n",
                    (*sc).filename, line, col,
                    (i32) inner.len, inner.data, (i32) inner.len, inner.data);
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "virtual") || VexStr_equalsC(typeName, "Virtual")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC-BOUND]: 'virtual<%.*s>' cannot store '%.*s' in GPU VRAM\n",
                    (*sc).filename, line, col,
                    (i32) inner.len, inner.data, (i32) inner.len, inner.data);
            (*sc).hadError = true;
            return;
        }
        readonly VexFile *innerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, inner);
        if (innerCls && !(*innerCls).isPrimitive) {
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC-BOUND]: 'virtual<%.*s>' cannot store CPU heap object handle in GPU VRAM (use primitives, string, or array<T>)\n",
                    (*sc).filename, line, col, (i32) inner.len, inner.data);
            (*sc).hadError = true;
        }
        return;
    }
    if (VexStr_equalsC(typeName, "mail") || VexStr_equalsC(typeName, "Mail")) {
        VexStr inner = genericArgs[0];
        if (VexStr_equalsC(inner, "fn") || VexStr_equalsC(inner, "void")) {
            fprintf(stderr,
                    "%s:%u:%u: generic error [GENERIC-BOUND]: 'mail<%.*s>' cannot store '%.*s' in a triple-buffered mailbox\n",
                    (*sc).filename, line, col,
                    (i32) inner.len, inner.data, (i32) inner.len, inner.data);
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
        fprintf(stderr,
                "%s:%u:%u: cast error [CAST]: cannot cast '%.*s%s' to '%.*s%s'\n",
                (*sc).filename, line, col,
                (i32) src.name.len, src.name.data, src.isSlice ? "[]" : "",
                (i32) dstTy.len, dstTy.data, dstSlice ? "[]" : "");
        (*sc).hadError = true;
        return;
    }
    if (dstSlice && src.isSlice) {
        return;
    }
    bool dstStr = VexStr_equalsC(dstTy, "string");
    bool srcStr = VexStr_equalsC(src.name, "string");
    if (dstStr != srcStr) {
        fprintf(stderr,
                "%s:%u:%u: cast error [CAST]: cannot cast '%.*s' to '%.*s'\n",
                (*sc).filename, line, col,
                (i32) src.name.len, src.name.data,
                (i32) dstTy.len, dstTy.data);
        (*sc).hadError = true;
        return;
    }
    bool dstCls = VexCheck_isClassTypeName(sc, dstTy);
    bool srcCls = VexCheck_isClassTypeName(sc, src.name);
    if (dstCls || srcCls) {
        if (!dstCls || !srcCls ||
            (!VexCheck_isSubclassOf(sc, src.name, dstTy) && !VexCheck_isSubclassOf(sc, dstTy, src.name))) {
            fprintf(stderr,
                    "%s:%u:%u: cast error [CAST]: cannot cast '%.*s' to unrelated type '%.*s'\n",
                    (*sc).filename, line, col,
                    (i32) src.name.len, src.name.data,
                    (i32) dstTy.len, dstTy.data);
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
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: bitwise '~' requires integer operand, got '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) ot.name.len, ot.name.data, ot.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
    } else if (op == VEX_TOK_MINUS) {
        bool ok = !ot.isSlice && (VexCheck_isNumericType(ot.name) || VexCheck_isVecType(ot.name) ||
                                  VexCheck_isPrimWrapperType(sc, ot.name));
        if (!ok) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: unary '-' requires numeric operand, got '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) ot.name.len, ot.name.data, ot.isSlice ? "[]" : "");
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
            fprintf(stderr,
                    "%s:%u:%u: numeric error [DIV-ZERO]: division or modulo by constant zero\n",
                    (*sc).filename, (*e).line, (*e).col);
            (*sc).hadError = true;
        } else if (op == VEX_TOK_SLASH && VexCheck_evalConstFloatZero((*e).as.binary.right)) {
            if (VexCheck_evalConstFloatZero((*e).as.binary.left) ||
                (VexCheck_evalConstInt((*e).as.binary.left, &rhsInt) && rhsInt == 0)) {
                fprintf(stderr,
                        "%s:%u:%u: numeric error [FLOAT-NAN]: 0.0 / 0.0 produces NaN (NaNs are forbidden in Vex)\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            } else {
                fprintf(stderr,
                        "%s:%u:%u: numeric error [DIV-ZERO]: floating-point division by constant 0.0\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            }
        }
    }
    if (op == VEX_TOK_STAR_STAR) {
        i64 baseInt = 0;
        i64 expInt = 0;
        if (VexCheck_evalConstInt((*e).as.binary.left, &baseInt)) {
            if (baseInt < 0 && (*e).as.binary.right && (*(*e).as.binary.right).kind == VEX_EXPR_FLOAT) {
                fprintf(stderr,
                        "%s:%u:%u: numeric error [FLOAT-NAN]: negative base with fractional exponent produces NaN (NaNs are forbidden in Vex)\n",
                        (*sc).filename, (*e).line, (*e).col);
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
                    fprintf(stderr,
                            "%s:%u:%u: numeric error [OP-POW]: constant exponentiation %lld ** %lld overflows 64-bit integer range\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (long long) baseInt, (long long) expInt);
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
                fprintf(stderr,
                        "%s:%u:%u: shift error [SHIFT]: shift count %lld is out of range for %u-bit integer\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (long long) shAmt, width);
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
                fprintf(stderr,
                        "%s:%u:%u: numeric error [OVERFLOW]: constant integer arithmetic overflows 64-bit signed range\n",
                        (*sc).filename, (*e).line, (*e).col);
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
        VexCheck_warnf(
                "%s:%u:%u: warning [W-NUM-004]: tautological self-comparison '%.*s %s %.*s' (NaN is forbidden in Vex)\n",
                (*sc).filename, (*e).line, (*e).col,
                (i32) (*(*e).as.binary.left).as.lit.len, (*(*e).as.binary.left).as.lit.data,
                op == VEX_TOK_EQ ? "==" : "!=",
                (i32) (*(*e).as.binary.right).as.lit.len, (*(*e).as.binary.right).as.lit.data);
        warnedSelfCmp = true;
    }
    if (!warnedSelfCmp && (op == VEX_TOK_EQ || op == VEX_TOK_NEQ) &&
        ((lt.isKnown && !lt.isSlice && VexCheck_isFloatType(lt.name)) ||
         (rt.isKnown && !rt.isSlice && VexCheck_isFloatType(rt.name))) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.left) &&
        !VexCheck_evalConstFloatZero((*e).as.binary.right)) {
        VexCheck_warnf(
                "%s:%u:%u: warning [W-NUM-001]: direct '%s' comparison on floating-point values (prefer epsilon tolerance)\n",
                (*sc).filename, (*e).line, (*e).col,
                op == VEX_TOK_EQ ? "==" : "!=");
    }
    if ((op == VEX_TOK_LT || op == VEX_TOK_GTE) && lt.isKnown && !lt.isSlice &&
        (VexStr_equalsC(lt.name, "u8") || VexStr_equalsC(lt.name, "u16") ||
         VexStr_equalsC(lt.name, "u32") || VexStr_equalsC(lt.name, "u64") ||
         VexStr_equalsC(lt.name, "u128") || VexStr_equalsC(lt.name, "bytes"))) {
        i64 rv = 0;
        if (VexCheck_evalConstInt((*e).as.binary.right, &rv) && rv == 0) {
            VexCheck_warnf(
                    "%s:%u:%u: warning [W-NUM-005]: unsigned comparison with 0 is always %s\n",
                    (*sc).filename, (*e).line, (*e).col,
                    op == VEX_TOK_GTE ? "true" : "false");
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
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: bitwise/shift operator requires integer operands, got '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PERCENT) {
        bool lInt = !lt.isSlice && (VexCheck_isIntType(lt.name) || VexStr_equalsC(lt.name, "int_lit") || VexStr_equalsC(lt.name, "utf8") || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rInt = !rt.isSlice && (VexCheck_isIntType(rt.name) || VexStr_equalsC(rt.name, "int_lit") || VexStr_equalsC(rt.name, "utf8") || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lInt || !rInt) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: modulo '%%' requires integer operands, got '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_STAR_STAR) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP-POW]: exponentiation '**' requires numeric operands, got '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_PLUS || op == VEX_TOK_MINUS || op == VEX_TOK_STAR ||
        op == VEX_TOK_SLASH) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isVecType(lt.name) || VexCheck_isMatType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isVecType(rt.name) || VexCheck_isMatType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: arithmetic operator requires numeric operands, got '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
        }
        return;
    }

    if (op == VEX_TOK_LT || op == VEX_TOK_LTE || op == VEX_TOK_GT || op == VEX_TOK_GTE) {
        bool lNum = !lt.isSlice && (VexCheck_isNumericType(lt.name) || VexCheck_isPrimWrapperType(sc, lt.name));
        bool rNum = !rt.isSlice && (VexCheck_isNumericType(rt.name) || VexCheck_isPrimWrapperType(sc, rt.name));
        if (!lNum || !rNum) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: relational operator requires numeric operands, got '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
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
                fprintf(stderr,
                        "%s:%u:%u: enum error [ENUM]: cannot compare '%.*s%s' and '%.*s%s'\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                        (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            return;
        }
        if ((VexStr_equalsC(lt.name, "string") && !lt.isSlice) != (VexStr_equalsC(rt.name, "string") && !rt.isSlice)) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: cannot compare '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
            (*sc).hadError = true;
            return;
        }
        if ((VexStr_equalsC(lt.name, "bool") && !lt.isSlice) != (VexStr_equalsC(rt.name, "bool") && !rt.isSlice)) {
            fprintf(stderr,
                    "%s:%u:%u: operator error [OP]: cannot compare '%.*s%s' and '%.*s%s'\n",
                    (*sc).filename, (*e).line, (*e).col,
                    (i32) lt.name.len, lt.name.data, lt.isSlice ? "[]" : "",
                    (i32) rt.name.len, rt.name.data, rt.isSlice ? "[]" : "");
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
        fprintf(stderr,
                "%s:%u:%u: format error [FMT]: Console.printf requires a format string literal\n",
                (*sc).filename, (*e).line, (*e).col);
        (*sc).hadError = true;
        return;
    }
    readonly VexExpr *fmt = (*e).as.call.args[0];
    if (!fmt || (*fmt).kind != VEX_EXPR_STRING || (*fmt).as.lit.len < 2u) {
        fprintf(stderr,
                "%s:%u:%u: format error [FMT]: Console.printf format argument must be a string literal\n",
                (*sc).filename, (*e).line, (*e).col);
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
            fprintf(stderr,
                    "%s:%u:%u: format error [FMT]: incomplete '%%' specifier in Console.printf\n",
                    (*sc).filename, (*e).line, (*e).col);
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
            fprintf(stderr,
                    "%s:%u:%u: format error [FMT]: incomplete '%%' specifier in Console.printf\n",
                    (*sc).filename, (*e).line, (*e).col);
            (*sc).hadError = true;
            return;
        }
        char conv = s[i];
        if (conv == 'n') {
            fprintf(stderr,
                    "%s:%u:%u: format error [FMT]: '%%n' format specifier is forbidden in Console.printf\n",
                    (*sc).filename, (*e).line, (*e).col);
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
                        fprintf(stderr,
                                "%s:%u:%u: format error [FMT-TYPE]: specifier '%%%c' does not match argument %zu of type '%.*s%s'\n",
                                (*sc).filename, (*e).line, (*e).col, conv, expectedArgs,
                                (i32) at.name.len, at.name.data, at.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                }
            }
        } else {
            fprintf(stderr,
                    "%s:%u:%u: format error [FMT]: unknown format specifier '%%%c' in Console.printf\n",
                    (*sc).filename, (*e).line, (*e).col, conv);
            (*sc).hadError = true;
            return;
        }
    }
    if (expectedArgs != argc - 1u) {
        fprintf(stderr,
                "%s:%u:%u: format error [FMT]: Console.printf expects %zu argument(s), got %zu\n",
                (*sc).filename, (*e).line, (*e).col, expectedArgs, argc - 1u);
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
                fprintf(stderr,
                        "%s:%u:%u: literal error [FLOAT-LIT]: float literal '%.*s' requires explicit 'f' (f32) or 'd' (f64) suffix\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*e).as.lit.len, (*e).as.lit.data);
                (*sc).hadError = true;
            }
            VexCheck_checkFloatLitInf(sc, (VexStr){nullptr, 0u}, false, e, (*e).line, (*e).col);
            break;
        }

        case VEX_EXPR_SELF:
            if ((*sc).currentMethod && !(*(*sc).currentMethod).hasSelf && !(*(*sc).currentMethod).isConstruct) {
                fprintf(stderr,
                        "%s:%u:%u: scope error [SCOPE]: 'self' cannot be used inside static method '%.*s'\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*(*sc).currentMethod).name.len, (*(*sc).currentMethod).name.data);
                (*sc).hadError = true;
            }
            break;

        case VEX_EXPR_IDENT: {
            VexLocalVar *v = VexScope_find(sc, (*e).as.lit);
            if (v) {
                (*v).wasRead = true;
                if ((*v).state == VEX_LIVE_DECONSTRUCTED) {
                    fprintf(stderr,
                            "%s:%u:%u: lifetime error [UAF]: use of '%.*s' after deconstruct (deconstructed at line %u)\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*v).name.len, (*v).name.data, (*v).deconLine);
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
                    fprintf(stderr,
                            "%s:%u:%u: capture error [CAPTURE]: anonymous function cannot capture local variable '%.*s'; pass it as a parameter or use a class/module global\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*e).as.lit.len, (*e).as.lit.data);
                    (*sc).hadError = true;
                } else if (!VexCheck_isDeclaredIdent(sc, (*e).as.lit)) {
                    VexStr hint = VexCheck_closestLocal(sc, (*e).as.lit);
                    if (hint.len > 0u) {
                        fprintf(stderr,
                                "%s:%u:%u: scope error [SCOPE]: undeclared identifier '%.*s' (did you mean '%.*s'?)\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*e).as.lit.len, (*e).as.lit.data,
                                (i32) hint.len, hint.data);
                    } else {
                        fprintf(stderr,
                                "%s:%u:%u: scope error [SCOPE]: undeclared identifier '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*e).as.lit.len, (*e).as.lit.data);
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
                    fprintf(stderr,
                            "%s:%u:%u: lifetime error [UAF]: use of 'self.%.*s' after deconstruct (deconstructed at line %u)\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*e).as.member.field.len, (*e).as.member.field.data, deconLine);
                    (*sc).hadError = true;
                }
                if ((*(*sc).currentFile).hasStruct &&
                    !VexCheck_findField(sc, (*sc).currentFile, (*e).as.member.field) &&
                    !VexCheck_findMethod((*sc).currentFile, (*e).as.member.field)) {
                    VexStr hint = VexCheck_closestField((*sc).currentFile, (*e).as.member.field);
                    if (hint.len > 0u) {
                        fprintf(stderr,
                                "%s:%u:%u: field error [FIELD]: unknown field 'self.%.*s' on class '%.*s' (did you mean '%.*s'?)\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*e).as.member.field.len, (*e).as.member.field.data,
                                (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data,
                                (i32) hint.len, hint.data);
                    } else {
                        fprintf(stderr,
                                "%s:%u:%u: field error [FIELD]: unknown field 'self.%.*s' on class '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*e).as.member.field.len, (*e).as.member.field.data,
                                (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
                    }
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT) {
                VexLocalVar *v = VexScope_find(sc, (*(*e).as.member.object).as.lit);
                if (v) {
                    if ((*v).isNullKnown && !VexStr_equalsC((*e).as.member.field, "len")) {
                        fprintf(stderr,
                                "%s:%u:%u: nullability error [NULL]: dereference of provably null handle '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*v).name.len, (*v).name.data);
                        (*sc).hadError = true;
                    }
                    if (!(*v).isSlice && (*v).typeName.len > 0u) {
                        readonly VexFile *vcls = VexCheck_findClass((*sc).files, (*sc).fileCount, (*v).typeName);
                        if (vcls) {
                            readonly VexField *vf = VexCheck_findField(sc, vcls, (*e).as.member.field);
                            if (vf && vcls != (*sc).currentFile) {
                                if ((*vf).isPrivate) {
                                    fprintf(stderr,
                                            "%s:%u:%u: visibility error [VIS]: cannot access private field '%.*s.%.*s'\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*vcls).className.len, (*vcls).className.data,
                                            (i32) (*vf).name.len, (*vf).name.data);
                                    (*sc).hadError = true;
                                } else if ((*vf).isInternal && (*sc).currentFile &&
                                           !VexStr_equals((*(*sc).currentFile).packageName, (*vcls).packageName)) {
                                    fprintf(stderr,
                                            "%s:%u:%u: visibility error [VIS]: cannot access internal field '%.*s.%.*s' from another package\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*vcls).className.len, (*vcls).className.data,
                                            (i32) (*vf).name.len, (*vf).name.data);
                                    (*sc).hadError = true;
                                }
                            } else if (!vf && (*vcls).hasStruct && !(*vcls).isPrimitive &&
                                       !VexCheck_findMethod(vcls, (*e).as.member.field) &&
                                       !VexStr_equalsC((*e).as.member.field, "len")) {
                                VexStr hint = VexCheck_closestField(vcls, (*e).as.member.field);
                                if (hint.len > 0u) {
                                    fprintf(stderr,
                                            "%s:%u:%u: field error [FIELD]: unknown field '%.*s.%.*s' on class '%.*s' (did you mean '%.*s'?)\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*v).name.len, (*v).name.data,
                                            (i32) (*e).as.member.field.len, (*e).as.member.field.data,
                                            (i32) (*vcls).className.len, (*vcls).className.data,
                                            (i32) hint.len, hint.data);
                                } else {
                                    fprintf(stderr,
                                            "%s:%u:%u: field error [FIELD]: unknown field '%.*s.%.*s' on class '%.*s'\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*v).name.len, (*v).name.data,
                                            (i32) (*e).as.member.field.len, (*e).as.member.field.data,
                                            (i32) (*vcls).className.len, (*vcls).className.data);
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
                        fprintf(stderr,
                                "%s:%u:%u: syntax error [FN-REF]: static method reference '%.*s.%.*s' must use '::' (did you mean '%.*s::%.*s'?)\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) objName.len, objName.data,
                                (i32) fldName.len, fldName.data,
                                (i32) objName.len, objName.data,
                                (i32) fldName.len, fldName.data);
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
                fprintf(stderr,
                        "%s:%u:%u: allocation error [ARRAY]: raw '%.*s[n]' slice allocation is forbidden; '%.*s[]' is a non-owning view -- use 'array<%.*s> arr = Array(n);' instead\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*(*e).as.index.object).as.lit.len, (*(*e).as.index.object).as.lit.data,
                        (i32) (*(*e).as.index.object).as.lit.len, (*(*e).as.index.object).as.lit.data,
                        (i32) (*(*e).as.index.object).as.lit.len, (*(*e).as.index.object).as.lit.data);
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && isBlockAlloc) {
                fprintf(stderr,
                        "%s:%u:%u: hotcode error [HOT]: cannot allocate block '%.*s[]' inside #hotcode function\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) (*(*e).as.index.object).as.lit.len, (*(*e).as.index.object).as.lit.data);
                (*sc).hadError = true;
            }
            VexCheck_exprLiveness(sc, (*e).as.index.object);
            VexCheck_exprLiveness(sc, (*e).as.index.index);
            if (!isBlockAlloc) {
                VexInferredType ot = VexCheck_inferType(sc, (*e).as.index.object);
                if (ot.isKnown && !ot.isSlice &&
                    !VexStr_equalsC(ot.name, "string") && !VexCheck_isVecType(ot.name) &&
                    !VexCheck_isPrimWrapperType(sc, ot.name)) {
                    fprintf(stderr,
                            "%s:%u:%u: index error [INDEX]: cannot index into non-slice type '%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) ot.name.len, ot.name.data);
                    (*sc).hadError = true;
                }
            }
            VexInferredType it = VexCheck_inferType(sc, (*e).as.index.index);
            if (it.isKnown && (it.isSlice || (!VexCheck_isIntType(it.name) &&
                                              !VexStr_equalsC(it.name, "int_lit") &&
                                              !VexStr_equalsC(it.name, "utf8")))) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: index expression must be an integer type, got '%.*s%s'\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) it.name.len, it.name.data, it.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            i64 idxConst = 0;
            bool hasIdxConst = VexCheck_evalConstIntWithInits((*e).as.index.index, nullptr, 0u, &idxConst);
            if (hasIdxConst && idxConst < 0) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: %s cannot be negative (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col,
                        isBlockAlloc ? "block allocation length" : "index",
                        (long long) idxConst);
                (*sc).hadError = true;
            }
            if (!isBlockAlloc && (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_STRING) {
                bytes slen = VexCheck_strLitByteLen((*(*e).as.index.object).as.lit);
                if (slen == 0u || (hasIdxConst && idxConst >= 0 && (bytes) idxConst >= slen)) {
                    fprintf(stderr,
                            "%s:%u:%u: string error [STR-EMPTY]: index out of bounds for string literal of length %zu\n",
                            (*sc).filename, (*e).line, (*e).col, slen);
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
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: cannot slice non-slice type '%.*s'\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) ot.name.len, ot.name.data);
                (*sc).hadError = true;
            }
            if ((*sc).inHotcode && ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                fprintf(stderr,
                        "%s:%u:%u: hotcode error [HOT]: cannot allocate string sub-slice inside #hotcode function\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            }
            if ((*e).as.slice.start) {
                VexInferredType st = VexCheck_inferType(sc, (*e).as.slice.start);
                if (st.isKnown && (st.isSlice || (!VexCheck_isIntType(st.name) && !VexStr_equalsC(st.name, "int_lit")))) {
                    fprintf(stderr,
                            "%s:%u:%u: index error [INDEX]: slice start bound must be an integer type, got '%.*s%s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) st.name.len, st.name.data, st.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
            }
            if ((*e).as.slice.end) {
                VexInferredType et = VexCheck_inferType(sc, (*e).as.slice.end);
                if (et.isKnown && (et.isSlice || (!VexCheck_isIntType(et.name) && !VexStr_equalsC(et.name, "int_lit")))) {
                    fprintf(stderr,
                            "%s:%u:%u: index error [INDEX]: slice end bound must be an integer type, got '%.*s%s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) et.name.len, et.name.data, et.isSlice ? "[]" : "");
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
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice start bound cannot be negative (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) startConst);
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice end bound cannot be negative (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) endConst);
                (*sc).hadError = true;
            }
            if ((*e).as.slice.object && (*(*e).as.slice.object).kind == VEX_EXPR_STRING) {
                bytes slen = VexCheck_strLitByteLen((*(*e).as.slice.object).as.lit);
                if ((hasStartConst && startConst >= 0 && (bytes) startConst > slen) ||
                    (hasEndConst && endConst >= 0 && (bytes) endConst > slen)) {
                    fprintf(stderr,
                            "%s:%u:%u: string error [STR-EMPTY]: slice bounds exceed string literal length %zu\n",
                            (*sc).filename, (*e).line, (*e).col, slen);
                    (*sc).hadError = true;
                }
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice start bound (%lld) exceeds end bound (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) startConst, (long long) endConst);
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CAST:
            if ((*e).as.cast.isDiscard &&
                (!(*e).as.cast.operand || (*(*e).as.cast.operand).kind != VEX_EXPR_CALL)) {
                fprintf(stderr,
                        "%s:%u:%u: discard error [DISCARD]: (fn) can only discard a function call return value\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            }
            VexCheck_exprLivenessImpl(sc, (*e).as.cast.operand, false);
            if (!(*e).as.cast.isDiscard && !(*e).as.cast.isAtomicCast) {
                bool strippedAtomic = false;
                if ((*e).as.cast.operand && (*(*e).as.cast.operand).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *cv = VexScope_find(sc, (*(*e).as.cast.operand).as.lit);
                    if (cv && ((*cv).isAtomic || (!(*cv).isSlice && (VexStr_equalsC((*cv).typeName, "atomic") || VexStr_equalsC((*cv).typeName, "Atomic"))))) {
                        VexCheck_warnf(
                                "%s:%u:%u: warning [W-THREAD-001]: explicit cast strips atomicity from atomic variable '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*cv).name.len, (*cv).name.data);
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
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-NUM-006]: integer division cast to '%.*s' truncates before conversion; cast an operand to float first\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) (*e).as.cast.typeName.len, (*e).as.cast.typeName.data);
                        }
                    }
                }
                VexInferredType src = VexCheck_inferType(sc, (*e).as.cast.operand);
                if (!strippedAtomic && src.isKnown && !src.isLiteral &&
                    VexStr_equals((*e).as.cast.typeName, src.name) &&
                    (*e).as.cast.isSlice == src.isSlice) {
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-EMPTY-005]: redundant cast to '%.*s%s' (expression already has that type)\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*e).as.cast.typeName.len, (*e).as.cast.typeName.data,
                            (*e).as.cast.isSlice ? "[]" : "");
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
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-NUM-007]: casting pointer/handle '%.*s' to smaller %u-bit integer '%.*s' may truncate address\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) src.name.len, src.name.data, dstW,
                                    (i32) (*e).as.cast.typeName.len, (*e).as.cast.typeName.data);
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
                fprintf(stderr,
                        "%s:%u:%u: operator error [OP]: incompatible ternary branch types '%.*s%s' and '%.*s%s'\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) tt.name.len, tt.name.data, tt.isSlice ? "[]" : "",
                        (i32) et.name.len, et.name.data, et.isSlice ? "[]" : "");
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_FN_REF: {
            VexStr fnOwner = (*e).as.fnRef.owner;
            VexStr fnTarget = (*e).as.fnRef.target;
            VexLocalVar *instVar = VexScope_find(sc, fnOwner);
            if (instVar) {
                fprintf(stderr,
                        "%s:%u:%u: syntax error [FN-REF]: cannot use '::' on instance '%.*s' (did you mean '%.*s.%.*s'?)\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) fnOwner.len, fnOwner.data,
                        (i32) fnOwner.len, fnOwner.data,
                        (i32) fnTarget.len, fnTarget.data);
                (*sc).hadError = true;
                break;
            }
            readonly VexFile *ownerCls = VexCheck_findClass((*sc).files, (*sc).fileCount, fnOwner);
            if (ownerCls) {
                if (!VexCheck_findMethod(ownerCls, fnTarget) &&
                    !VexCheck_classHasExternFn(ownerCls, fnTarget) &&
                    !VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    fprintf(stderr,
                            "%s:%u:%u: method error [METHOD]: unknown method '%.*s::%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) fnOwner.len, fnOwner.data,
                            (i32) fnTarget.len, fnTarget.data);
                    (*sc).hadError = true;
                }
            } else if (VexCheck_isBuiltinIntrinsicClassName(fnOwner)) {
                if (!VexCheck_isBuiltinIntrinsicMethod(fnOwner, fnTarget)) {
                    fprintf(stderr,
                            "%s:%u:%u: method error [METHOD]: unknown method '%.*s::%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) fnOwner.len, fnOwner.data,
                            (i32) fnTarget.len, fnTarget.data);
                    (*sc).hadError = true;
                }
            } else {
                fprintf(stderr,
                        "%s:%u:%u: scope error [SCOPE]: unknown class '%.*s' in function reference\n",
                        (*sc).filename, (*e).line, (*e).col,
                        (i32) fnOwner.len, fnOwner.data);
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_LAMBDA: {
            if ((*e).as.lambda.bodyCount == 0u) {
                fprintf(stderr,
                        "%s:%u:%u: empty body error [EMPTY]: empty lambda body '{}' is forbidden\n",
                        (*sc).filename, (*e).line, (*e).col);
                (*sc).hadError = true;
            }
            if ((*sc).inDiscrete) {
                fprintf(stderr,
                        "%s:%u:%u: discrete error [DISCRETE]: closures/lambdas are forbidden inside #discrete function\n",
                        (*sc).filename, (*e).line, (*e).col);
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
                    fprintf(stderr,
                            "%s:%u: scope error [SCOPE]: duplicate lambda parameter '%.*s'\n",
                            (*sc).filename, (*e).as.lambda.params[p].line,
                            (i32) (*e).as.lambda.params[p].name.len, (*e).as.lambda.params[p].name.data);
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
                    fprintf(stderr,
                            "%s:%u:%u: qualifier error [FINAL]: cannot mutate final variable '%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*v).name.len, (*v).name.data);
                    (*sc).hadError = true;
                } else if (!v && (*sc).currentFile) {
                    readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                    if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                        fprintf(stderr,
                                "%s:%u:%u: qualifier error [FINAL]: cannot mutate final module variable '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*mv).name.len, (*mv).name.data);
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
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice start bound cannot be negative (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) startConst);
                (*sc).hadError = true;
            }
            if (hasEndConst && endConst < 0) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice end bound cannot be negative (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) endConst);
                (*sc).hadError = true;
            }
            if (hasStartConst && hasEndConst && startConst >= 0 && endConst >= 0 && startConst > endConst) {
                fprintf(stderr,
                        "%s:%u:%u: index error [INDEX]: slice start bound (%lld) exceeds end bound (%lld)\n",
                        (*sc).filename, (*e).line, (*e).col, (long long) startConst, (long long) endConst);
                (*sc).hadError = true;
            }
            break;
        }

        case VEX_EXPR_CALL: {
            if ((*e).as.call.isConstructDelegate &&
                (!(*sc).currentMethod || !(*(*sc).currentMethod).isConstruct)) {
                fprintf(stderr,
                        "%s:%u:%u: scope error [SCOPE]: 'construct(...)' delegation is only valid inside construct\n",
                        (*sc).filename, (*e).line, (*e).col);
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
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-MEM-002]: Lazy.revalidate() called inside a loop defeats lazy<T> memoization (prefer a plain T() thunk)\n",
                            (*sc).filename, (*e).line, (*e).col);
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
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-MEM-008]: string concatenation inside a loop allocates on every iteration (prefer StringBuilder)\n",
                            (*sc).filename, (*e).line, (*e).col);
                }
            }
            if ((*e).as.call.callee && (*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                VexStr calName = (*(*e).as.call.callee).as.lit;
                VexLocalVar *fnVar = VexScope_find(sc, calName);
                if (fnVar && (*fnVar).isFnVar) {
                    (*fnVar).wasRead = true;
                    if ((*sc).inDiscrete) {
                        fprintf(stderr,
                                "%s:%u:%u: discrete error [DISCRETE]: cannot call function pointer '%.*s' inside #discrete function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*fnVar).name.len, (*fnVar).name.data);
                        (*sc).hadError = true;
                    }
                    if ((*fnVar).isNullKnown) {
                        fprintf(stderr,
                                "%s:%u:%u: nullability error [NULL]: calling provably null function variable '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*fnVar).name.len, (*fnVar).name.data);
                        (*sc).hadError = true;
                    }
                    if (!(*fnVar).fnVariadic && (*e).as.call.argCount != (*fnVar).fnParamCount) {
                        fprintf(stderr,
                                "%s:%u:%u: arity error [ARITY]: '%.*s' expects %zu argument(s), got %zu\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*fnVar).name.len, (*fnVar).name.data,
                                (*fnVar).fnParamCount, (*e).as.call.argCount);
                        (*sc).hadError = true;
                    }
                    for (bytes a = 0u; a < (*e).as.call.argCount && a < (*fnVar).fnParamCount; a++) {
                        if ((*fnVar).fnVariadic && a + 1u == (*fnVar).fnParamCount) {
                            break;
                        }
                        VexInferredType at = VexCheck_inferType(sc, (*e).as.call.args[a]);
                        bool pSl = (*fnVar).fnParamSlices ? (*fnVar).fnParamSlices[a] : false;
                        if (at.isKnown && !VexCheck_typesCompatible(sc, (*fnVar).fnParamTypes[a], pSl, at)) {
                            fprintf(stderr,
                                    "%s:%u:%u: type error [ARG-TYPE]: argument %zu of '%.*s' expects '%.*s%s', got '%.*s%s'\n",
                                    (*sc).filename, (*e).line, (*e).col, a + 1u,
                                    (i32) (*fnVar).name.len, (*fnVar).name.data,
                                    (i32) (*fnVar).fnParamTypes[a].len, (*fnVar).fnParamTypes[a].data,
                                    pSl ? "[]" : "",
                                    (i32) at.name.len, at.name.data, at.isSlice ? "[]" : "");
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
                        VexCheck_warnf(
                                "%s:%u:%u: warning [W-MEM-007]: Array(0) allocates a zero-length array\n",
                                (*sc).filename, (*e).line, (*e).col);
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
                    fprintf(stderr,
                            "%s:%u:%u: constructor error [CTOR]: class '%.*s' does not allow any constructors\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) calName.len, calName.data);
                    (*sc).hadError = true;
                } else if (instCls && (*instCls).isAbstract) {
                    fprintf(stderr,
                            "%s:%u:%u: abstract error [ABSTRACT]: cannot instantiate abstract class '%.*s'\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*instCls).className.len, (*instCls).className.data);
                    (*sc).hadError = true;
                } else if (instCls && !(*instCls).hasStruct && !(*instCls).isPrimitive &&
                           !VexStr_equalsC(calName, "String") &&
                           !((*sc).currentFile && VexCheck_findMethod((*sc).currentFile, calName))) {
                    fprintf(stderr,
                            "%s:%u:%u: constructor error [CTOR]: class '%.*s' does not allow any constructors\n",
                            (*sc).filename, (*e).line, (*e).col,
                            (i32) (*instCls).className.len, (*instCls).className.data);
                    (*sc).hadError = true;
                } else if (instCls && ((*instCls).hasStruct || (*instCls).isPrimitive)) {
                    bool hasAnyCtor = false;
                    readonly VexMethod *ctor = VexCheck_findConstructOverload(instCls, (*e).as.call.argCount, &hasAnyCtor);
                    if (!ctor && (hasAnyCtor || (*e).as.call.argCount > 0u)) {
                        fprintf(stderr,
                                "%s:%u:%u: constructor error [CTOR-ARITY]: no matching construct(...) on '%.*s' for %zu argument(s)\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*instCls).className.len, (*instCls).className.data,
                                (*e).as.call.argCount);
                        (*sc).hadError = true;
                    } else if (ctor) {
                        if ((*sc).currentFile && instCls != (*sc).currentFile) {
                            if ((*ctor).isPrivate) {
                                fprintf(stderr,
                                        "%s:%u:%u: visibility error [VIS]: cannot call private constructor of '%.*s'\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*instCls).className.len, (*instCls).className.data);
                                (*sc).hadError = true;
                            } else if ((*ctor).isInternal &&
                                       !VexStr_equals((*(*sc).currentFile).packageName, (*instCls).packageName)) {
                                fprintf(stderr,
                                        "%s:%u:%u: visibility error [VIS]: cannot call internal constructor of '%.*s' from another package\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*instCls).className.len, (*instCls).className.data);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: nullability error [NULL]: passing null to #notnull parameter '%.*s'\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*ctor).params[a].name.len, (*ctor).params[a].name.data);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: handle error [HANDLE]: passing non-handle '%.*s%s' to #handle parameter '%.*s' (expected owned class handle or array<T>, not view or value)\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) hat.name.len, hat.name.data, hat.isSlice ? "[]" : "",
                                            (i32) (*ctor).params[a].name.len, (*ctor).params[a].name.data);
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
                                        fprintf(stderr,
                                                "%s:%u:%u: nullability error [NULL-PRIM]: cannot pass null to non-nullable primitive '%.*s' in constructor of '%.*s'\n",
                                                (*sc).filename, (*e).line, (*e).col,
                                                (i32) pty.len, pty.data,
                                                (i32) (*instCls).className.len, (*instCls).className.data);
                                    } else {
                                        fprintf(stderr,
                                                "%s:%u:%u: type error [ARG-TYPE]: constructor argument %zu of '%.*s' expects '%.*s%s', got '%.*s%s'\n",
                                                (*sc).filename, (*e).line, (*e).col,
                                                a + 1u,
                                                (i32) (*instCls).className.len, (*instCls).className.data,
                                                (i32) pty.len, pty.data,
                                                (*ctor).params[a].isSlice ? "[]" : "",
                                                (i32) at.name.len, at.name.data,
                                                at.isSlice ? "[]" : "");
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
                                fprintf(stderr,
                                        "%s:%u:%u: constructor error [CTOR-ORDER]: arguments to '%.*s(...)' are out of order\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*instCls).className.len, (*instCls).className.data);
                            }
                        }
                    }
                }
            }
            if ((*sc).inHotcode && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr cal = (*(*e).as.call.callee).as.lit;
                    if (VexStr_equalsC(cal, "String")) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot allocate String(...) inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col);
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(cal, "Array")) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot allocate Array(...) inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col);
                        (*sc).hadError = true;
                    }
                    readonly VexFile *targetCls = VexCheck_findClass((*sc).files, (*sc).fileCount, cal);
                    if (targetCls && (*targetCls).hasStruct && !(*targetCls).isPrimitive) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot allocate '%.*s' inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*targetCls).className.len, (*targetCls).className.data);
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
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot call Console.%.*s inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) fldLit.len, fldLit.data);
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "Array") &&
                               (VexStr_equalsC(fldLit, "copy") || VexStr_equalsC(fldLit, "filter"))) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot call allocating Array.%.*s inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) fldLit.len, fldLit.data);
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "UTF8") &&
                               (VexStr_equalsC(fldLit, "fromString") || VexStr_equalsC(fldLit, "toString"))) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot call allocating UTF8.%.*s inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) fldLit.len, fldLit.data);
                        (*sc).hadError = true;
                    } else if (VexStr_equalsC(objLit, "String") && VexStr_equalsC(fldLit, "parse")) {
                        fprintf(stderr,
                                "%s:%u:%u: hotcode error [HOT]: cannot call allocating String.parse inside #hotcode function\n",
                                (*sc).filename, (*e).line, (*e).col);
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
                            fprintf(stderr,
                                    "%s:%u:%u: discrete error [DISCRETE]: cannot call extern host function '%.*s' inside #discrete function\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) calLit.len, calLit.data);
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
                        fprintf(stderr,
                                "%s:%u:%u: overload error [OVERLOAD]: ambiguous call to '%.*s.%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*cls).className.len, (*cls).className.data,
                                (i32) mname.len, mname.data);
                        (*sc).hadError = true;
                    }
                    if (!m && (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                        !VexCheck_classHasExternFn(cls, mname) &&
                        !((*cls).enumCount > 0u && VexStr_equalsC(mname, "name")) &&
                        !(VexStr_equalsC((*cls).className, "Array") && VexStr_equalsC(mname, "copy")) &&
                        !(VexStr_equalsC((*cls).className, "Class") && VexStr_equalsC(mname, "equals"))) {
                        fprintf(stderr,
                                "%s:%u:%u: method error [METHOD]: unknown method '%.*s.%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*cls).className.len, (*cls).className.data,
                                (i32) mname.len, mname.data);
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
                                fprintf(stderr,
                                        "%s:%u:%u: discrete error [DISCRETE]: recursive call to '%.*s' is forbidden inside #discrete function\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*m).name.len, (*m).name.data);
                                (*sc).hadError = true;
                            } else if (!(*m).isDiscrete && !(*ownerCls).isDiscrete && !isGpuIntrinsic) {
                                fprintf(stderr,
                                        "%s:%u:%u: discrete error [DISCRETE]: cannot call non-#discrete method '%.*s.%.*s' inside #discrete function\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*cls).className.len, (*cls).className.data,
                                        (i32) (*m).name.len, (*m).name.data);
                                (*sc).hadError = true;
                            } else if ((*sc).currentMethod && !(*m).isIntrinsic && !(*m).isAbstract) {
                                readonly VexMethod *visited[64];
                                bytes visitCount = 1u;
                                visited[0] = m;
                                if (VexCheck_stmtsReachMethod((*sc).files, (*sc).fileCount, ownerCls,
                                                              (*m).body, (*m).bodyCount,
                                                              (*sc).currentMethod, visited, &visitCount)) {
                                    fprintf(stderr,
                                            "%s:%u:%u: discrete error [DISCRETE]: mutual recursion cycle involving '%.*s' is forbidden inside #discrete function\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*m).name.len, (*m).name.data);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: arity error [ARITY]: '%.*s.%.*s' expects %zu pack argument(s), got %zu\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*ownerCls).className.len, (*ownerCls).className.data,
                                            (i32) (*m).name.len, (*m).name.data,
                                            (*recvVar).genericArgCount, packPassed);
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
                                            fprintf(stderr,
                                                    "%s:%u:%u: type error [ARG-TYPE]: argument %zu of '%.*s.%.*s' expects '%.*s%s', got '%.*s%s'\n",
                                                    (*sc).filename, (*e).line, (*e).col, pk + 2u,
                                                    (i32) (*ownerCls).className.len, (*ownerCls).className.data,
                                                    (i32) (*m).name.len, (*m).name.data,
                                                    (i32) expTy.len, expTy.data, expSlice ? "[]" : "",
                                                    (i32) gotTy.name.len, gotTy.name.data, gotTy.isSlice ? "[]" : "");
                                            (*sc).hadError = true;
                                        }
                                    }
                                }
                            }
                        }
                        if ((*sc).inHotcode && !(*m).isHotcode && !(*m).isIntrinsic && !(*m).isAbstract &&
                            VexCheck_stmtsAllocate((*sc).files, (*sc).fileCount, ownerCls, (*m).body, (*m).bodyCount, 0u)) {
                            fprintf(stderr,
                                    "%s:%u:%u: hotcode error [HOT]: cannot call allocating method '%.*s.%.*s' inside #hotcode function\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) (*cls).className.len, (*cls).className.data,
                                    (i32) (*m).name.len, (*m).name.data);
                            (*sc).hadError = true;
                        }
                        if (ownerCls != (*sc).currentFile) {
                            if ((*m).isPrivate) {
                                fprintf(stderr,
                                        "%s:%u:%u: visibility error [VIS]: cannot call private method '%.*s.%.*s'\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*cls).className.len, (*cls).className.data,
                                        (i32) (*m).name.len, (*m).name.data);
                                (*sc).hadError = true;
                            } else if ((*m).isInternal && (*sc).currentFile &&
                                       !VexStr_equals((*(*sc).currentFile).packageName, (*ownerCls).packageName)) {
                                fprintf(stderr,
                                        "%s:%u:%u: visibility error [VIS]: cannot call internal method '%.*s.%.*s' from another package\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*cls).className.len, (*cls).className.data,
                                        (i32) (*m).name.len, (*m).name.data);
                                (*sc).hadError = true;
                            }
                        }
                        if (!(*m).isVariadic && (*e).as.call.argCount != (*m).paramCount) {
                            if ((*m).paramCount > 0u &&
                                (*m).params[(*m).paramCount - 1u].isSlice &&
                                (*e).as.call.argCount > (*m).paramCount) {
                                VexStr sliceTy = (*m).params[(*m).paramCount - 1u].typeName;
                                fprintf(stderr,
                                        "%s:%u:%u: variadic error [VARARGS-VIEW]: '%.*s.%.*s' expects a '%.*s[]' view parameter, not unbundled variadic arguments (wrap in '[...]')\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*cls).className.len, (*cls).className.data,
                                        (i32) (*m).name.len, (*m).name.data,
                                        (i32) sliceTy.len, sliceTy.data);
                            } else {
                                fprintf(stderr,
                                        "%s:%u:%u: arity error [ARITY]: '%.*s.%.*s' expects %zu argument(s), got %zu\n",
                                        (*sc).filename, (*e).line, (*e).col,
                                        (i32) (*cls).className.len, (*cls).className.data,
                                        (i32) (*m).name.len, (*m).name.data,
                                        (*m).paramCount, (*e).as.call.argCount);
                            }
                            (*sc).hadError = true;
                        } else if ((*m).isVariadic && (*m).paramCount > 0u &&
                                   (*e).as.call.argCount + 1u < (*m).paramCount) {
                            fprintf(stderr,
                                    "%s:%u:%u: arity error [ARITY]: '%.*s.%.*s' expects at least %zu argument(s), got %zu\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) (*cls).className.len, (*cls).className.data,
                                    (i32) (*m).name.len, (*m).name.data,
                                    (*m).paramCount - 1u, (*e).as.call.argCount);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: nullability error [NULL]: passing null to #notnull parameter '%.*s'\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) (*m).params[a].name.len, (*m).params[a].name.data);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: handle error [HANDLE]: passing non-handle '%.*s%s' to #handle parameter '%.*s' (expected owned class handle or array<T>, not view or value)\n",
                                            (*sc).filename, (*e).line, (*e).col,
                                            (i32) hat.name.len, hat.name.data, hat.isSlice ? "[]" : "",
                                            (i32) (*m).params[a].name.len, (*m).params[a].name.data);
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
                                        fprintf(stderr,
                                                "%s:%u:%u: variadic error [VARARGS-VIEW]: argument %zu of '%.*s.%.*s' expects a '%.*s[]' view, got single '%.*s' (wrap in '[...]')\n",
                                                (*sc).filename, (*e).line, (*e).col,
                                                a + 1u,
                                                (i32) (*cls).className.len, (*cls).className.data,
                                                (i32) (*m).name.len, (*m).name.data,
                                                (i32) pty.len, pty.data,
                                                (i32) at.name.len, at.name.data);
                                    } else {
                                        fprintf(stderr,
                                                "%s:%u:%u: type error [ARG-TYPE]: argument %zu of '%.*s.%.*s' expects '%.*s%s', got '%.*s%s'\n",
                                                (*sc).filename, (*e).line, (*e).col,
                                                a + 1u,
                                                (i32) (*cls).className.len, (*cls).className.data,
                                                (i32) (*m).name.len, (*m).name.data,
                                                (i32) pty.len, pty.data,
                                                (*m).params[a].isSlice ? "[]" : "",
                                                (i32) at.name.len, at.name.data,
                                                at.isSlice ? "[]" : "");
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
                    fprintf(stderr,
                            "%s:%u:%u: address error [ADDR]: Object.address(...) requires an addressable variable, field, element, or string\n",
                            (*sc).filename, (*e).line, (*e).col);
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
                        fprintf(stderr,
                                "%s:%u:%u: qualifier error [FINAL]: cannot mutate final variable '%.*s'\n",
                                (*sc).filename, (*e).line, (*e).col,
                                (i32) (*v).name.len, (*v).name.data);
                        (*sc).hadError = true;
                    } else if (!v && (*sc).currentFile) {
                        readonly VexModuleVar *mv = VexCheck_findModVar((*sc).currentFile, (*op).as.lit);
                        if (mv && ((*mv).isFinal || (!(*mv).isSlice && VexCheck_isFinalWrapperType(sc, (*mv).typeName)))) {
                            fprintf(stderr,
                                    "%s:%u:%u: qualifier error [FINAL]: cannot mutate final module variable '%.*s'\n",
                                    (*sc).filename, (*e).line, (*e).col,
                                    (i32) (*mv).name.len, (*mv).name.data);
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
                    fprintf(stderr,
                            "%s:%u:%u: hotcode error [HOT]: cannot concatenate strings with '+' inside #hotcode function\n",
                            (*sc).filename, (*e).line, (*e).col);
                    (*sc).hadError = true;
                }
            }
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
            VexCheck_checkBinaryOp(sc, e);
            break;

        case VEX_EXPR_STRING:
            if ((*sc).inDiscrete) {
                fprintf(stderr,
                        "%s:%u:%u: discrete error [DISCRETE]: string literals are forbidden inside #discrete function\n",
                        (*sc).filename, (*e).line, (*e).col);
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
                fprintf(stderr,
                        "%s:%u: switch error [DUP-CASE]: duplicate 'default' arm in switch\n",
                        (*sc).filename, (*s).as.switchStmt.cases[c].line);
                (*sc).hadError = true;
            }
            continue;
        }
        for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
            readonly VexExpr *v1 = (*s).as.switchStmt.cases[c].values[vi];
            if (v1 && !VexCheck_isConstCaseExpr(sc, v1)) {
                fprintf(stderr,
                        "%s:%u: switch error [SWITCH]: case label must be a compile-time constant\n",
                        (*sc).filename, (*s).as.switchStmt.cases[c].line);
                (*sc).hadError = true;
            } else if (v1 && isStrSw && (*v1).kind != VEX_EXPR_STRING) {
                fprintf(stderr,
                        "%s:%u: switch error [SWITCH]: case label in string switch must be a string literal\n",
                        (*sc).filename, (*s).as.switchStmt.cases[c].line);
                (*sc).hadError = true;
            } else if (v1 && swTy.isKnown && !swTy.isSlice && !VexStr_equalsC(swTy.name, "any")) {
                VexInferredType caseTy = VexCheck_inferType(sc, v1);
                if (caseTy.isKnown && !VexCheck_typesCompatible(sc, swTy.name, false, caseTy)) {
                    bool isEnumErr = ed != nullptr || VexCheck_isEnumType(sc, caseTy.name);
                    fprintf(stderr,
                            "%s:%u: %s [%s]: case label type '%.*s%s' does not match switch expression type '%.*s'\n",
                            (*sc).filename, (*s).as.switchStmt.cases[c].line,
                            isEnumErr ? "enum error" : "switch error",
                            isEnumErr ? "ENUM" : "SWITCH",
                            (i32) caseTy.name.len, caseTy.name.data,
                            caseTy.isSlice ? "[]" : "",
                            (i32) swTy.name.len, swTy.name.data);
                    (*sc).hadError = true;
                }
            }
            for (bytes vj = vi + 1u; vj < (*s).as.switchStmt.cases[c].valueCount; vj++) {
                readonly VexExpr *v2 = (*s).as.switchStmt.cases[c].values[vj];
                if (VexCheck_caseValuesEqual(v1, v2)) {
                    fprintf(stderr,
                            "%s:%u: switch error [DUP-CASE]: duplicate case label in switch\n",
                            (*sc).filename, (*s).as.switchStmt.cases[c].line);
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
                        fprintf(stderr,
                                "%s:%u: switch error [DUP-CASE]: duplicate case label in switch\n",
                                (*sc).filename, (*s).as.switchStmt.cases[k].line);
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
            VexCheck_warnf(
                    "%s:%u:%u: warning [W-DEAD-005]: unreachable statement\n",
                    (*sc).filename, (*s).line, (*s).col);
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
                        fprintf(stderr,
                                "%s:%u:%u: lexical error [LEX-004]: variable '%.*s' shadows reserved primitive type\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                        fprintf(stderr,
                                "%s:%u:%u: scope error [SCOPE]: duplicate local variable '%.*s' in the same scope\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                        (*sc).hadError = true;
                    } else {
                        VexLocalVar *outerFnV = VexScope_find(sc, (*s).as.varDecl.varName);
                        if (outerFnV) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-SHADOW-001]: local variable '%.*s' shadows outer local/parameter declared at line %u\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                    (*outerFnV).declLine);
                        } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-SHADOW-002]: local variable '%.*s' shadows struct field of '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                    (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
                        } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-SHADOW-002]: local variable '%.*s' shadows module variable of '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                    (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
                        }
                    }
                    if ((*s).as.varDecl.isAtomic) {
                        fprintf(stderr,
                                "%s:%u:%u: atomic error [ATOMIC]: atomic is not valid on function variable '%.*s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                        (*sc).hadError = true;
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_EMPTY_BLOCK &&
                        !(*s).as.varDecl.hasIntention) {
                        fprintf(stderr,
                                "%s:%u:%u: empty body error [EMPTY]: empty anonymous function '{}' requires #intention(\"...\")\n",
                                (*sc).filename, (*s).line, (*s).col);
                        (*sc).hadError = true;
                    }
                    if ((*s).as.varDecl.init &&
                        (*(*s).as.varDecl.init).kind == VEX_EXPR_LAMBDA) {
                        readonly VexExpr *lam = (*s).as.varDecl.init;
                        if (!(*s).as.varDecl.fnVariadic &&
                            (*lam).as.lambda.paramCount != (*s).as.varDecl.fnParamCount) {
                            fprintf(stderr,
                                    "%s:%u:%u: arity error [ARITY]: lambda has %zu parameter(s) but '%.*s' expects %zu\n",
                                    (*sc).filename, (*lam).line, (*lam).col,
                                    (*lam).as.lambda.paramCount,
                                    (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                    (*s).as.varDecl.fnParamCount);
                            (*sc).hadError = true;
                        }
                        for (bytes p = 0u; p < (*lam).as.lambda.paramCount; p++) {
                            if ((*lam).as.lambda.params[p].typeName.len == 0u) {
                                fprintf(stderr,
                                        "%s:%u:%u: type error [TYPE]: could not infer type for lambda parameter '%.*s'\n",
                                        (*sc).filename, (*lam).line, (*lam).col,
                                        (i32) (*lam).as.lambda.params[p].name.len,
                                        (*lam).as.lambda.params[p].name.data);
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
                    fprintf(stderr,
                            "%s:%u:%u: lexical error [LEX-004]: variable '%.*s' shadows reserved primitive type\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    (*sc).hadError = true;
                }
                if (VexScope_findInCurrentScope(sc, (*s).as.varDecl.varName)) {
                    fprintf(stderr,
                            "%s:%u:%u: scope error [SCOPE]: duplicate local variable '%.*s' in the same scope\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
                    (*sc).hadError = true;
                } else {
                    VexLocalVar *outerV = VexScope_find(sc, (*s).as.varDecl.varName);
                    if (outerV) {
                        VexCheck_warnf(
                                "%s:%u:%u: warning [W-SHADOW-001]: local variable '%.*s' shadows outer local/parameter declared at line %u\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                (*outerV).declLine);
                    } else if ((*sc).currentFile && VexCheck_findField(sc, (*sc).currentFile, (*s).as.varDecl.varName)) {
                        VexCheck_warnf(
                                "%s:%u:%u: warning [W-SHADOW-002]: local variable '%.*s' shadows struct field of '%.*s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
                    } else if ((*sc).currentFile && VexCheck_findModVar((*sc).currentFile, (*s).as.varDecl.varName)) {
                        VexCheck_warnf(
                                "%s:%u:%u: warning [W-SHADOW-002]: local variable '%.*s' shadows module variable of '%.*s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                (i32) (*(*sc).currentFile).className.len, (*(*sc).currentFile).className.data);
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
                        fprintf(stderr,
                                "%s:%u:%u: discrete error [DISCRETE]: #discrete function cannot declare local '%.*s' of non-GPU type '%.*s%s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                (i32) (*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                                (*s).as.varDecl.isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    }
                    for (bytes dga = 0u; dga < (*s).as.varDecl.genericArgCount; dga++) {
                        VexStr gty = (*s).as.varDecl.genericArgs[dga];
                        if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                            gty.len = gty.len - 2u;
                        }
                        if (!VexCheck_isGpuLegalType(sc, gty)) {
                            fprintf(stderr,
                                    "%s:%u:%u: discrete error [DISCRETE]: #discrete local '%.*s' cannot use non-GPU generic argument '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data,
                                    (i32) (*s).as.varDecl.genericArgs[dga].len, (*s).as.varDecl.genericArgs[dga].data);
                            (*sc).hadError = true;
                        }
                    }
                }
                if ((*s).as.varDecl.isAtomic &&
                    !VexCheck_isScalarAtomicType((*s).as.varDecl.typeName, (*s).as.varDecl.isSlice)) {
                    fprintf(stderr,
                            "%s:%u:%u: atomic error [ATOMIC]: atomic is only valid on scalar numeric/bool types, not '%.*s%s'\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                            (*s).as.varDecl.isSlice ? "[]" : "");
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.varDecl.init);
                if ((*s).as.varDecl.isAtomic && (*s).as.varDecl.init &&
                    !VexCheck_exprIsAtomic((*s).as.varDecl.init)) {
                    fprintf(stderr,
                            "%s:%u:%u: atomic error [ATOMIC]: initializing atomic '%.*s' from non-atomic value requires '(atomic)' cast\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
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
                        fprintf(stderr,
                                "%s:%u:%u: type error [%s]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                isEnumErr ? "ENUM" : "CAST",
                                (i32) (*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                                (*s).as.varDecl.isSlice ? "[]" : "",
                                (i32) rhsTy.name.len, rhsTy.name.data,
                                rhsTy.isSlice ? "[]" : "");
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
                                        fprintf(stderr,
                                                "%s:%u:%u: generic error [GENERIC]: cannot infer concrete type argument for '%.*s()' from '%.*s<any>'; specify explicit type argument (e.g. '%.*s<u32>()')\n",
                                                (*sc).filename, (*s).line, (*s).col,
                                                (i32) subName.len, subName.data,
                                                (i32) (*s).as.varDecl.typeName.len, (*s).as.varDecl.typeName.data,
                                                (i32) subName.len, subName.data);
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
                                        fprintf(stderr,
                                                "%s:%u:%u: generic error [GENERIC]: generic type argument mismatch: expected '%.*s', got '%.*s'\n",
                                                (*sc).filename, (*s).line, (*s).col,
                                                (i32) (*s).as.varDecl.genericArgs[g].len, (*s).as.varDecl.genericArgs[g].data,
                                                (i32) (*initCall).as.call.genericArgs[g].len, (*initCall).as.call.genericArgs[g].data);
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
                            fprintf(stderr,
                                    "%s:%u:%u: discrete error [DISCRETE]: parallel kernel '%.*s::%.*s' must be annotated with #discrete\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*pinit).as.fnRef.owner.len, (*pinit).as.fnRef.owner.data,
                                    (i32) (*pinit).as.fnRef.target.len, (*pinit).as.fnRef.target.data);
                            (*sc).hadError = true;
                        }
                    } else if ((*pinit).kind == VEX_EXPR_IDENT && (*sc).currentFile) {
                        readonly VexMethod *kMeth = VexCheck_findMethod((*sc).currentFile, (*pinit).as.lit);
                        if (kMeth && !(*(*sc).currentFile).isDiscrete && !(*kMeth).isDiscrete) {
                            fprintf(stderr,
                                    "%s:%u:%u: discrete error [DISCRETE]: parallel kernel '%.*s' must be annotated with #discrete\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*pinit).as.lit.len, (*pinit).as.lit.data);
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
                            fprintf(stderr,
                                    "%s:%u:%u: qualifier error [FINAL]: cannot reassign final variable '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
                            (*sc).hadError = true;
                        }
                        if ((*v).isAtomic && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            fprintf(stderr,
                                    "%s:%u:%u: atomic error [ATOMIC]: assigning non-atomic value to atomic '%.*s' requires '(atomic)' cast\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
                            (*sc).hadError = true;
                        }
                        if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                            i64 rhsInt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                fprintf(stderr,
                                        "%s:%u:%u: numeric error [DIV-ZERO]: compound division or modulo by constant zero\n",
                                        (*sc).filename, (*s).line, (*s).col);
                                (*sc).hadError = true;
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 shAmt = 0;
                            if (VexCheck_evalConstInt((*s).as.assign.value, &shAmt)) {
                                u32 width = VexCheck_intBitWidth((*v).typeName);
                                if (width == 0u) { width = 64u; }
                                if (shAmt < 0 || (u64) shAmt >= (u64) width) {
                                    fprintf(stderr,
                                            "%s:%u:%u: shift error [SHIFT]: shift count %lld is out of range for %u-bit integer\n",
                                            (*sc).filename, (*s).line, (*s).col, (long long) shAmt, width);
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if ((*s).as.assign.op != VEX_TOK_ASSIGN) {
                            (*v).wasRead = true;
                        }
                        if ((*sc).loopDepth > 0u && (*s).as.assign.op == VEX_TOK_PLUS_ASSIGN &&
                            !(*v).isSlice && VexStr_equalsC((*v).typeName, "string")) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-MEM-008]: string concatenation inside a loop allocates on every iteration (prefer StringBuilder)\n",
                                    (*sc).filename, (*s).line, (*s).col);
                        }
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*s).as.assign.value).as.lit, (*v).name)) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-EMPTY-004]: self-assignment '%.*s = %.*s' has no effect\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data,
                                    (i32) (*v).name.len, (*v).name.data);
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN || (*s).as.assign.op == VEX_TOK_MINUS_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_PIPE_ASSIGN || (*s).as.assign.op == VEX_TOK_CARET_ASSIGN ||
                                   (*s).as.assign.op == VEX_TOK_SHL_ASSIGN || (*s).as.assign.op == VEX_TOK_SHR_ASSIGN) {
                            i64 rhsZero = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsZero) && rhsZero == 0) {
                                VexCheck_warnf(
                                        "%s:%u:%u: warning [W-EMPTY-004]: compound assignment with 0 on '%.*s' has no effect\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) (*v).name.len, (*v).name.data);
                            }
                        } else if ((*s).as.assign.op == VEX_TOK_STAR_ASSIGN || (*s).as.assign.op == VEX_TOK_SLASH_ASSIGN) {
                            i64 rhsOne = 0;
                            if (VexCheck_evalConstIntUnwrap((*s).as.assign.value, &rhsOne) && rhsOne == 1) {
                                VexCheck_warnf(
                                        "%s:%u:%u: warning [W-EMPTY-004]: compound assignment with 1 on '%.*s' has no effect\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) (*v).name.len, (*v).name.data);
                            }
                        }
                        if (((*v).isAtomic || (!(*v).isSlice && (VexStr_equalsC((*v).typeName, "atomic") || VexStr_equalsC((*v).typeName, "Atomic")))) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN && (*s).as.assign.value &&
                            (*(*s).as.assign.value).kind == VEX_EXPR_BINARY &&
                            (*(*s).as.assign.value).as.binary.left &&
                            (*(*(*s).as.assign.value).as.binary.left).kind == VEX_EXPR_IDENT &&
                            VexStr_equals((*(*(*s).as.assign.value).as.binary.left).as.lit, (*v).name)) {
                            VexCheck_warnf(
                                    "%s:%u:%u: warning [W-THREAD-002]: non-atomic read-modify-write on atomic '%.*s'; use compound assignment (e.g. '+=')\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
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
                                fprintf(stderr,
                                        "%s:%u:%u: type error [%s]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        isEnumErr ? "ENUM" : "CAST",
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
                                fprintf(stderr,
                                        "%s:%u:%u: qualifier error [FINAL]: cannot reassign final module variable '%.*s'\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) (*mv).name.len, (*mv).name.data);
                                (*sc).hadError = true;
                            }
                            if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                                i64 rhsInt = 0;
                                if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                                    fprintf(stderr,
                                            "%s:%u:%u: numeric error [DIV-ZERO]: compound division or modulo by constant zero\n",
                                            (*sc).filename, (*s).line, (*s).col);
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
                                        fprintf(stderr,
                                                "%s:%u:%u: shift error [SHIFT]: shift count %lld is out of range for %u-bit integer\n",
                                                (*sc).filename, (*s).line, (*s).col, (long long) shAmt, width);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: type error [%s]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                            (*sc).filename, (*s).line, (*s).col,
                                            isEnumErr ? "ENUM" : "CAST",
                                            (i32) (*mv).typeName.len, (*mv).typeName.data,
                                            (*mv).isSlice ? "[]" : "",
                                            (i32) rhsTy.name.len, rhsTy.name.data,
                                            rhsTy.isSlice ? "[]" : "");
                                    (*sc).hadError = true;
                                }
                            }
                        }
                        if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                            (*s).as.assign.op == VEX_TOK_ASSIGN &&
                            !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                            fprintf(stderr,
                                    "%s:%u:%u: atomic error [ATOMIC]: assigning non-atomic value to atomic '%.*s' requires '(atomic)' cast\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*(*s).as.assign.target).as.lit.len, (*(*s).as.assign.target).as.lit.data);
                            (*sc).hadError = true;
                        }
                        VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
                    }
                } else {
                    if ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN) {
                        i64 rhsInt = 0;
                        if (VexCheck_evalConstInt((*s).as.assign.value, &rhsInt) && rhsInt == 0) {
                            fprintf(stderr,
                                    "%s:%u:%u: numeric error [DIV-ZERO]: compound division or modulo by constant zero\n",
                                    (*sc).filename, (*s).line, (*s).col);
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
                                fprintf(stderr,
                                        "%s:%u:%u: shift error [SHIFT]: shift count %lld is out of range for %u-bit integer\n",
                                        (*sc).filename, (*s).line, (*s).col, (long long) shAmt, width);
                                (*sc).hadError = true;
                            }
                        }
                    }
                    if ((*(*s).as.assign.target).kind == VEX_EXPR_SLICE) {
                        fprintf(stderr,
                                "%s:%u:%u: operator error [OP]: cannot assign to a slice range\n",
                                (*sc).filename, (*s).line, (*s).col);
                        (*sc).hadError = true;
                    } else if ((*(*s).as.assign.target).kind == VEX_EXPR_INDEX) {
                        VexInferredType ot = VexCheck_inferType(sc, (*(*s).as.assign.target).as.index.object);
                        if (ot.isKnown && !ot.isSlice && VexStr_equalsC(ot.name, "string")) {
                            fprintf(stderr,
                                    "%s:%u:%u: index error [INDEX]: cannot assign to immutable 'string' element\n",
                                    (*sc).filename, (*s).line, (*s).col);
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
                                    fprintf(stderr,
                                            "%s:%u:%u: type error [%s]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                            (*sc).filename, (*s).line, (*s).col,
                                            isEnumErr ? "ENUM" : "CAST",
                                            (i32) elemTy.name.len, elemTy.name.data,
                                            elemTy.isSlice ? "[]" : "",
                                            (i32) rhsTy.name.len, rhsTy.name.data,
                                            rhsTy.isSlice ? "[]" : "");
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
                                    fprintf(stderr,
                                            "%s:%u:%u: type error [%s]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                            (*sc).filename, (*s).line, (*s).col,
                                            isEnumErr ? "ENUM" : "CAST",
                                            (i32) (*sfld).typeName.len, (*sfld).typeName.data,
                                            (*sfld).isSlice ? "[]" : "",
                                            (i32) rhsTy.name.len, rhsTy.name.data,
                                            rhsTy.isSlice ? "[]" : "");
                                    (*sc).hadError = true;
                                }
                            }
                        }
                    }
                    if (VexCheck_isAtomicSlot(sc, (*s).as.assign.target) &&
                        (*s).as.assign.op == VEX_TOK_ASSIGN &&
                        !VexCheck_exprIsAtomic((*s).as.assign.value)) {
                        fprintf(stderr,
                                "%s:%u:%u: atomic error [ATOMIC]: assigning non-atomic value to atomic field requires '(atomic)' cast\n",
                                (*sc).filename, (*s).line, (*s).col);
                        (*sc).hadError = true;
                    }
                    VexCheck_exprLivenessImpl(sc, (*s).as.assign.target, true);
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
                if ((*sc).currentMethod && !(*(*sc).currentMethod).isConstruct && !(*(*sc).currentMethod).isDeconstruct) {
                    VexStr rty = (*(*sc).currentMethod).returnType;
                    bool rsl = (*(*sc).currentMethod).returnIsSlice;
                    if (VexStr_equalsC(rty, "fn")) {
                        if ((*s).as.ret.value) {
                            fprintf(stderr,
                                    "%s:%u:%u: type error [RETURN]: void (fn) method '%.*s' cannot return a value\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*(*sc).currentMethod).name.len, (*(*sc).currentMethod).name.data);
                            (*sc).hadError = true;
                        }
                    } else if (rty.len > 0u) {
                        if (!(*s).as.ret.value) {
                            fprintf(stderr,
                                    "%s:%u:%u: type error [RETURN]: method '%.*s' must return a '%.*s%s' value\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*(*sc).currentMethod).name.len, (*(*sc).currentMethod).name.data,
                                    (i32) rty.len, rty.data, rsl ? "[]" : "");
                            (*sc).hadError = true;
                        } else if (!VexCheck_isClassGenericParam((*sc).currentFile, rty)) {
                            VexCheck_checkIntLitRange(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            VexCheck_checkFloatLitInf(sc, rty, rsl, (*s).as.ret.value, (*s).line, (*s).col);
                            VexInferredType vt = VexCheck_inferType(sc, (*s).as.ret.value);
                            if (vt.isKnown && !VexCheck_typesCompatible(sc, rty, rsl, vt) &&
                                !(!rsl && !vt.isSlice && VexCheck_isSubclassOf(sc, vt.name, rty))) {
                                fprintf(stderr,
                                        "%s:%u:%u: type error [RETURN]: return type mismatch in '%.*s': expected '%.*s%s', got '%.*s%s'\n",
                                        (*sc).filename, (*s).line, (*s).col,
                                        (i32) (*(*sc).currentMethod).name.len, (*(*sc).currentMethod).name.data,
                                        (i32) rty.len, rty.data, rsl ? "[]" : "",
                                        (i32) vt.name.len, vt.name.data, vt.isSlice ? "[]" : "");
                                (*sc).hadError = true;
                            }
                        }
                    }
                }
                VexCheck_exprLiveness(sc, (*s).as.ret.value);
                break;

            case VEX_STMT_DECONSTRUCT: {
                if ((*sc).inHotcode) {
                    fprintf(stderr,
                            "%s:%u:%u: hotcode error [HOT]: cannot call deconstruct(...) inside #hotcode function\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
                }
                readonly VexExpr *tgt = (*s).as.decon.target;
                if (tgt && (*tgt).kind == VEX_EXPR_NULL) {
                    fprintf(stderr,
                            "%s:%u:%u: nullability error [NULL]: cannot deconstruct(null)\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
                } else if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                    VexLocalVar *v = VexScope_find(sc, (*tgt).as.lit);
                    if (v) {
                        if (!(*v).isSlice && !VexCheck_isClassTypeName(sc, (*v).typeName) &&
                            !VexCheck_isPrimWrapperType(sc, (*v).typeName)) {
                            fprintf(stderr,
                                    "%s:%u:%u: lifetime error [LIFE]: deconstruct(obj) accepts class handles or blocks only, not '%.*s%s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).typeName.len, (*v).typeName.data,
                                    (*v).isSlice ? "[]" : "");
                            (*sc).hadError = true;
                        } else if ((*v).isNullKnown) {
                            fprintf(stderr,
                                    "%s:%u:%u: nullability error [NULL]: cannot deconstruct provably null handle '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*v).name.len, (*v).name.data);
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
                               !VexCheck_isClassTypeName(sc, (*fld).typeName)) {
                        fprintf(stderr,
                                "%s:%u:%u: lifetime error [LIFE]: deconstruct(self.%.*s) accepts class handles or blocks only, not '%.*s%s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data,
                                (i32) (*fld).typeName.len, (*fld).typeName.data,
                                (*fld).isSlice ? "[]" : "");
                        (*sc).hadError = true;
                    } else {
                        u32 prevDecon = VexScope_findSelfFieldDecon(sc, (*tgt).as.member.field);
                        if (prevDecon > 0u) {
                            fprintf(stderr,
                                    "%s:%u:%u: lifetime error [DOUBLE-FREE]: 'self.%.*s' was already deconstructed at line %u\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*tgt).as.member.field.len, (*tgt).as.member.field.data, prevDecon);
                            (*sc).hadError = true;
                        } else {
                            VexScope_markSelfFieldDecon(sc, (*tgt).as.member.field, (*s).line);
                        }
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
                VexCheck_checkCondExpr(sc, (*s).as.ifStmt.cond, "if", (*s).line, (*s).col);
                if ((*s).as.ifStmt.cond && (*(*s).as.ifStmt.cond).kind == VEX_EXPR_BOOL) {
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-DEAD-007]: constant condition in 'if' is always %s\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (*(*s).as.ifStmt.cond).as.boolVal ? "true" : "false");
                }
                if ((*s).as.ifStmt.thenCount == 0u) {
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-EMPTY-001]: empty 'if' body\n",
                            (*sc).filename, (*s).line, (*s).col);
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
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-DEAD-007]: constant condition in 'while' is always false (loop body never executes)\n",
                            (*sc).filename, (*s).line, (*s).col);
                }
                if ((*s).as.whileStmt.bodyCount == 0u) {
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-EMPTY-001]: empty 'while' body\n",
                            (*sc).filename, (*s).line, (*s).col);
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
                    fprintf(stderr,
                            "%s:%u:%u: control-flow error [INFINITE-LOOP]: %s\n",
                            (*sc).filename, (*s).line, (*s).col,
                            isAlwaysTrue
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
                    VexCheck_warnf(
                            "%s:%u:%u: warning [W-EMPTY-001]: empty 'for' body\n",
                            (*sc).filename, (*s).line, (*s).col);
                }
                bytes loopSaved = (*sc).count;
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    if (VexCheck_isReservedPrimitive((*s).as.forC.inits[k].varName)) {
                        fprintf(stderr,
                                "%s:%u:%u: lexical error [LEX-004]: loop variable '%.*s' shadows reserved primitive type\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.forC.inits[k].varName.len, (*s).as.forC.inits[k].varName.data);
                        (*sc).hadError = true;
                    }
                    if (VexScope_findInCurrentScope(sc, (*s).as.forC.inits[k].varName)) {
                        fprintf(stderr,
                                "%s:%u:%u: scope error [SCOPE]: duplicate loop variable '%.*s'\n",
                                (*sc).filename, (*s).line, (*s).col,
                                (i32) (*s).as.forC.inits[k].varName.len, (*s).as.forC.inits[k].varName.data);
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
                            fprintf(stderr,
                                    "%s:%u:%u: type error [CAST]: explicit cast '(%.*s%s)' required from '%.*s%s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.forC.inits[k].typeName.len, (*s).as.forC.inits[k].typeName.data,
                                    (*s).as.forC.inits[k].isSlice ? "[]" : "",
                                    (i32) itTy.name.len, itTy.name.data,
                                    itTy.isSlice ? "[]" : "");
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
                        fprintf(stderr,
                                "%s:%u:%u: control-flow error [FOR-STEP]: for-loop step expression has no side effect\n",
                                (*sc).filename, (*(*s).as.forC.step).line, (*(*s).as.forC.step).col);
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
                    fprintf(stderr,
                            "%s:%u:%u: control-flow error [INFINITE-LOOP]: %s\n",
                            (*sc).filename, (*s).line, (*s).col,
                            isEmptyOrTrue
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
                    fprintf(stderr,
                            "%s:%u:%u: lexical error [LEX-004]: loop variable '%.*s' shadows reserved primitive type\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.forIn.iterable);
                VexInferredType itTy = VexCheck_inferType(sc, (*s).as.forIn.iterable);
                if (itTy.isKnown && !itTy.isSlice &&
                    !VexStr_equalsC(itTy.name, "Range") &&
                    !VexStr_equalsC(itTy.name, "any") &&
                    !VexCheck_isSubclassOf(sc, itTy.name, VexStr_fromC("Iterable"))) {
                    fprintf(stderr,
                            "%s:%u:%u: type error [TYPE]: for-in iterable must be a slice 'T[]', Range, or Iterable, got '%.*s'\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) itTy.name.len, itTy.name.data);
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
                            fprintf(stderr,
                                    "%s:%u:%u: type error [CAST]: for-in variable type '%.*s%s' does not match slice element type '%.*s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.forIn.typeName.len, (*s).as.forIn.typeName.data,
                                    (*s).as.forIn.isSlice ? "[]" : "",
                                    (i32) itTy.name.len, itTy.name.data);
                            (*sc).hadError = true;
                        }
                    } else if (VexStr_equalsC(itTy.name, "Range")) {
                        if ((*s).as.forIn.isSlice || !VexCheck_isIntType((*s).as.forIn.typeName)) {
                            fprintf(stderr,
                                    "%s:%u:%u: type error [CAST]: for-in over Range requires an integer variable, got '%.*s%s'\n",
                                    (*sc).filename, (*s).line, (*s).col,
                                    (i32) (*s).as.forIn.typeName.len, (*s).as.forIn.typeName.data,
                                    (*s).as.forIn.isSlice ? "[]" : "");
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
                    fprintf(stderr,
                            "%s:%u:%u: switch error [SWITCH]: empty switch statement is forbidden\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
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
                    fprintf(stderr,
                            "%s:%u:%u: switch error [SWITCH]: switch expression must be an integer, utf8, string, or enum, got '%.*s%s'\n",
                            (*sc).filename, (*s).line, (*s).col,
                            (i32) swTy.name.len, swTy.name.data, swTy.isSlice ? "[]" : "");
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
                    fprintf(stderr,
                            "%s:%u:%u: control-flow error [CTRL]: 'break' is only valid inside a loop or switch\n",
                            (*sc).filename, (*s).line, (*s).col);
                    (*sc).hadError = true;
                }
                break;

            case VEX_STMT_CONTINUE:
                if ((*sc).loopDepth == 0u) {
                    fprintf(stderr,
                            "%s:%u:%u: control-flow error [CTRL]: 'continue' is only valid inside a loop\n",
                            (*sc).filename, (*s).line, (*s).col);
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
                    fprintf(stderr,
                            "%s:%u:%u: operator error [OP-NO-EFFECT]: expression statement has no side effect%s\n",
                            (*sc).filename, (*s).line, (*s).col, hint);
                    (*sc).hadError = true;
                }
                VexCheck_exprLiveness(sc, (*s).as.exprStmt.expr);
                break;

            case VEX_STMT_BLOCK:
                fprintf(stderr,
                        "%s:%u:%u: block error [BLOCK]: standalone bare '{}' block is forbidden\n",
                        (*sc).filename, (*s).line, (*s).col);
                (*sc).hadError = true;
                break;
        }
    }
    for (bytes k = savedCount; k < (*sc).count; k++) {
        readonly VexLocalVar *uv = &(*sc).vars[k];
        if (!(*uv).wasRead && !(*uv).isParam && (*uv).name.len > 0u &&
            (*uv).name.data[0] != '_' && !VexStr_equalsC((*uv).name, "self")) {
            VexCheck_warnf(
                    "%s:%u: warning [W-DEAD-001]: unused local variable '%.*s'\n",
                    (*sc).filename, (*uv).declLine,
                    (i32) (*uv).name.len, (*uv).name.data);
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
            VexCheck_warnf(
                    "%s:%u: warning [W-DEAD-002]: unused parameter '%.*s'\n",
                    (*sc).filename, (*v).declLine,
                    (i32) (*v).name.len, (*v).name.data);
        } else {
            VexCheck_warnf(
                    "%s:%u: warning [W-DEAD-001]: unused local variable '%.*s'\n",
                    (*sc).filename, (*v).declLine,
                    (i32) (*v).name.len, (*v).name.data);
        }
    }
}

bool vex_check_program(readonly VexOverseer *ov, VexCompilerArena *arena,
                       readonly VexFile *files, bytes fileCount)
{
    bool ok = true;
    g_vexCheckHadWarning = false;

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];

        for (bytes g = 0u; g < (*f).genericParamCount; g++) {
            VexStr gp = (*f).genericParams[g];
            if (VexCheck_findClass(files, fileCount, gp) != nullptr ||
                VexCheck_findEnum(files, fileCount, gp) != nullptr) {
                VexCheck_warnf(
                        "%s: warning [W-SHADOW-003]: generic type parameter '%.*s' shadows class or enum '%.*s'\n",
                        (*f).filename,
                        (i32) gp.len, gp.data, (i32) gp.len, gp.data);
            }
        }

        for (bytes a = 0u; a < (*f).annotCount; a++) {
            VexAnnotUse au = (*f).annots[a];
            if (au.owner.len == 0u &&
                (VexStr_equalsC(au.name, "getter") || VexStr_equalsC(au.name, "override") ||
                 VexStr_equalsC(au.name, "intrinsic") || VexStr_equalsC(au.name, "discrete") ||
                 VexStr_equalsC(au.name, "handle"))) {
                fprintf(stderr,
                        "%s:%u: annotation error [ANNOT-TARGET]: '#%.*s' is not allowed on a class declaration\n",
                        (*f).filename, au.line, (i32) au.name.len, au.name.data);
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
                     VexStr_equalsC(au.name, "discrete") || VexStr_equalsC(au.name, "handle"))) {
                    fprintf(stderr,
                            "%s:%u: annotation error [ANNOT-TARGET]: '#%.*s' is not allowed on struct field '%.*s'\n",
                            (*f).filename, au.line,
                            (i32) au.name.len, au.name.data,
                            (i32) (*fld).name.len, (*fld).name.data);
                    ok = false;
                }
            }
        }

        for (bytes eb = 0u; eb < (*f).externCount; eb++) {
            readonly VexExternBlock *blk = &(*f).externs[eb];
            if (!VexCheck_isValidExternTarget((*blk).header)) {
                fprintf(stderr,
                        "%s:%u: extern error [EXTERN-FILE]: unsupported or invalid extern target '%.*s' (expected .h, .hpp, .class, .jar, .so, .dylib, .dll, .a, .o, or .wasm)\n",
                        (*f).filename, (*blk).line,
                        (i32) (*blk).header.len, (*blk).header.data);
                ok = false;
            }
            for (bytes ef = 0u; ef < (*blk).fnCount; ef++) {
                readonly VexExternFn *efn = &(*blk).fns[ef];
                if (VexCheck_isNonAbiSafeType((*efn).returnType)) {
                    fprintf(stderr,
                            "%s:%u: extern error [EXTERN-ABI]: non-ABI-safe type '%.*s%s' cannot cross extern boundary in '%.*s'\n",
                            (*f).filename, (*efn).line,
                            (i32) (*efn).returnType.len, (*efn).returnType.data,
                            (*efn).returnIsSlice ? "[]" : "",
                            (i32) (*efn).name.len, (*efn).name.data);
                    ok = false;
                }
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            for (bytes a = 0u; a < (*meth).annotCount; a++) {
                VexAnnotUse au = (*meth).annots[a];
                if (au.owner.len == 0u && VexStr_equalsC(au.name, "sealed")) {
                    fprintf(stderr,
                            "%s:%u: annotation error [ANNOT-TARGET]: '#%.*s' is not allowed on method '%.*s'\n",
                            (*f).filename, au.line,
                            (i32) au.name.len, au.name.data,
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
            }
            if ((*meth).isGetter && !(*meth).isAbstract && (*meth).hasSelf &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                VexCheck_stmtsMutatesState(f, (*meth).body, (*meth).bodyCount)) {
                fprintf(stderr, "%s:%u: annotation error [GETTER]: #getter '%.*s' must not mutate object or module state\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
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
                    fprintf(stderr,
                            "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' cannot return non-GPU type '%.*s%s'\n",
                            (*f).filename, (*meth).line,
                            (i32) (*meth).name.len, (*meth).name.data,
                            (i32) (*meth).returnType.len, (*meth).returnType.data,
                            (*meth).returnIsSlice ? "[]" : "");
                    ok = false;
                }
                for (bytes rga = 0u; rga < (*meth).returnGenericArgCount; rga++) {
                    VexStr gty = (*meth).returnGenericArgs[rga];
                    if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                        gty.len = gty.len - 2u;
                    }
                    if (!VexCheck_isGpuLegalType(&sc, gty)) {
                        fprintf(stderr,
                                "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' return type cannot use non-GPU generic argument '%.*s'\n",
                                (*f).filename, (*meth).line,
                                (i32) (*meth).name.len, (*meth).name.data,
                                (i32) (*meth).returnGenericArgs[rga].len, (*meth).returnGenericArgs[rga].data);
                        ok = false;
                    }
                }
                for (bytes dp = 0u; dp < (*meth).paramCount; dp++) {
                    if ((*meth).params[dp].isVariadic) {
                        fprintf(stderr,
                                "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' cannot have variadic parameters\n",
                                (*f).filename, (*meth).params[dp].line,
                                (i32) (*meth).name.len, (*meth).name.data);
                        ok = false;
                    } else if ((*meth).params[dp].isFnParam) {
                        fprintf(stderr,
                                "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' cannot accept function pointer parameter '%.*s'\n",
                                (*f).filename, (*meth).params[dp].line,
                                (i32) (*meth).name.len, (*meth).name.data,
                                (i32) (*meth).params[dp].name.len, (*meth).params[dp].name.data);
                        ok = false;
                    } else {
                        VexStr pty = (*meth).params[dp].typeName.len > 0u
                                     ? (*meth).params[dp].typeName
                                     : ((*meth).params[dp].isSelf ? (*f).className : VexStr_fromC(""));
                        if (!VexCheck_isGpuLegalType(&sc, pty)) {
                            fprintf(stderr,
                                    "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' parameter '%.*s' has non-GPU type '%.*s%s'\n",
                                    (*f).filename, (*meth).params[dp].line,
                                    (i32) (*meth).name.len, (*meth).name.data,
                                    (i32) (*meth).params[dp].name.len, (*meth).params[dp].name.data,
                                    (i32) pty.len, pty.data,
                                    (*meth).params[dp].isSlice ? "[]" : "");
                            ok = false;
                        }
                        for (bytes pga = 0u; pga < (*meth).params[dp].genericArgCount; pga++) {
                            VexStr gty = (*meth).params[dp].genericArgs[pga];
                            if (gty.len >= 2u && gty.data[gty.len - 2u] == '[' && gty.data[gty.len - 1u] == ']') {
                                gty.len = gty.len - 2u;
                            }
                            if (!VexCheck_isGpuLegalType(&sc, gty)) {
                                fprintf(stderr,
                                        "%s:%u: discrete error [DISCRETE]: #discrete method '%.*s' parameter '%.*s' cannot use non-GPU generic argument '%.*s'\n",
                                        (*f).filename, (*meth).params[dp].line,
                                        (i32) (*meth).name.len, (*meth).name.data,
                                        (i32) (*meth).params[dp].name.len, (*meth).params[dp].name.data,
                                        (i32) (*meth).params[dp].genericArgs[pga].len, (*meth).params[dp].genericArgs[pga].data);
                                ok = false;
                            }
                        }
                    }
                }
            }

            for (bytes p = 0u; p < (*meth).paramCount; p++) {
                if ((*meth).params[p].name.len > 0u && VexScope_findInCurrentScope(&sc, (*meth).params[p].name)) {
                    fprintf(stderr, "%s:%u: scope error [SCOPE]: duplicate parameter '%.*s' in '%.*s'\n",
                            (*f).filename, (*meth).params[p].line,
                            (i32) (*meth).params[p].name.len, (*meth).params[p].name.data,
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                if (!(*meth).params[p].isVariadic) {
                    if (!(*meth).params[p].isSelf && VexCheck_isReservedPrimitive((*meth).params[p].name)) {
                        fprintf(stderr, "%s:%u: lexical error [LEX-004]: param '%.*s' shadows reserved primitive\n",
                                (*f).filename, (*meth).params[p].line,
                                (i32) (*meth).params[p].name.len, (*meth).params[p].name.data);
                        ok = false;
                    }
                    if ((*meth).params[p].isHandle && !(*meth).params[p].isSelf) {
                        VexStr hty = (*meth).params[p].typeName;
                        bool hSlice = (*meth).params[p].isSlice;
                        bool allowedDecl = (!hSlice && VexStr_equalsC(hty, "any")) ||
                                           VexCheck_isHandleType(&sc, hty, hSlice);
                        if (!allowedDecl) {
                            fprintf(stderr,
                                    "%s:%u: handle error [HANDLE]: '#handle' parameter '%.*s' cannot have non-handle type '%.*s%s' (expected 'any', owned class, array<T>, or #handle generic)\n",
                                    (*f).filename, (*meth).params[p].line,
                                    (i32) (*meth).params[p].name.len, (*meth).params[p].name.data,
                                    (i32) hty.len, hty.data, hSlice ? "[]" : "");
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
                        fprintf(stderr,
                                "%s:%u: constructor error [CTOR]: duplicate constructor arity (%zu) in class '%.*s'\n",
                                (*f).filename, (*meth).line, (*meth).paramCount,
                                (i32) (*f).className.len, (*f).className.data);
                        ok = false;
                        break;
                    }
                }
            }
            if (!(*meth).isIntrinsic && (*meth).bodyCount == 0u &&
                !((*meth).isConstruct && (*meth).isPrivate)) {
                fprintf(stderr, "%s:%u: empty body error [EMPTY]: empty method body '{}' is forbidden\n",
                        (*f).filename, (*meth).line);
                ok = false;
            }
            VexCheck_stmts(&sc, (*meth).body, (*meth).bodyCount);
            VexCheck_checkUnusedVars(&sc);
            if (!(*meth).isIntrinsic && !(*meth).isConstruct &&
                (*meth).returnType.len > 0u && !VexStr_equalsC((*meth).returnType, "fn") &&
                !VexCheck_stmtsAlwaysExit(&sc, (*meth).body, (*meth).bodyCount, false)) {
                fprintf(stderr,
                        "%s:%u: control-flow error [RETURN]: non-fn method '%.*s' must return a value on all paths\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if (!(*meth).isIntrinsic && !(*meth).isConstruct && (*meth).name.len > 0u &&
                VexCheck_hasUnconditionalSelfRec(&sc, (*f).className, meth, (*meth).body, (*meth).bodyCount)) {
                fprintf(stderr,
                        "%s:%u: control-flow error [RECURSION]: unconditional self-recursion in '%.*s' without base-case return\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if (sc.hadError) {
                ok = false;
            }
        }
    }

    if (g_vexCheckStrict && g_vexCheckHadWarning) {
        return false;
    }
    return ok;
}
