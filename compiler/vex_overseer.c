#include "vex_overseer.h"

#include <ctype.h>

static bool VexOverseer_isReservedPrimitive(VexStr name)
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

static bool VexOverseer_isIntType(VexStr ty)
{
    return VexStr_equalsC(ty, "i8") || VexStr_equalsC(ty, "i16") ||
           VexStr_equalsC(ty, "i32") || VexStr_equalsC(ty, "i64") ||
           VexStr_equalsC(ty, "i128") ||
           VexStr_equalsC(ty, "u8") || VexStr_equalsC(ty, "u16") ||
           VexStr_equalsC(ty, "u32") || VexStr_equalsC(ty, "u64") ||
           VexStr_equalsC(ty, "u128") || VexStr_equalsC(ty, "bytes");
}

static bool VexOverseer_isFloatType(VexStr ty)
{
    return VexStr_equalsC(ty, "b16") || VexStr_equalsC(ty, "f16") ||
           VexStr_equalsC(ty, "f32") || VexStr_equalsC(ty, "f64");
}

static bool VexOverseer_isScalarAtomicType(VexStr ty, bool isSlice)
{
    if (isSlice || ty.len == 0u) {
        return false;
    }
    return VexOverseer_isIntType(ty) || VexOverseer_isFloatType(ty) ||
           VexStr_equalsC(ty, "bool") || VexStr_equalsC(ty, "utf8");
}

static bool VexOverseer_isBuiltinAnnot(VexStr name)
{
    return VexStr_equalsC(name, "override") ||
           VexStr_equalsC(name, "intention") ||
           VexStr_equalsC(name, "overload") ||
           VexStr_equalsC(name, "notnull") ||
           VexStr_equalsC(name, "hotcode") ||
           VexStr_equalsC(name, "packed") ||
           VexStr_equalsC(name, "inline") ||
           VexStr_equalsC(name, "final") ||
           VexStr_equalsC(name, "intrinsic") ||
           VexStr_equalsC(name, "getter") ||
           VexStr_equalsC(name, "setter") ||
           VexStr_equalsC(name, "primitive") ||
           VexStr_equalsC(name, "sealed") ||
           VexStr_equalsC(name, "discrete") ||
           VexStr_equalsC(name, "handle") ||
           VexStr_equalsC(name, "pragma");
}

static bool VexOverseer_isPascalCaseIdent(VexStr s)
{
    if (s.len == 0u) {
        return false;
    }
    u8 first = (u8) s.data[0];
    if (first < (u8) 'A' || first > (u8) 'Z') {
        return false;
    }
    for (bytes i = 1u; i < s.len; i++) {
        u8 c = (u8) s.data[i];
        bool isAlphaNum = (c >= (u8) 'A' && c <= (u8) 'Z') ||
                          (c >= (u8) 'a' && c <= (u8) 'z') ||
                          (c >= (u8) '0' && c <= (u8) '9');
        if (!isAlphaNum) {
            return false;
        }
    }
    return true;
}

static bool VexOverseer_isHandleGenericArg(readonly VexOverseer *ov, readonly VexFile *ownerFile, VexStr arg)
{
    if (arg.len == 0u) {
        return false;
    }
    if (arg.len >= 2u && arg.data[arg.len - 2u] == '[' && arg.data[arg.len - 1u] == ']') {
        return false;
    }
    if (VexStr_equalsC(arg, "array") || VexStr_equalsC(arg, "Array")) {
        return true;
    }
    if (VexStr_equalsC(arg, "any") || VexStr_equalsC(arg, "string") ||
        VexStr_equalsC(arg, "void") || VexStr_equalsC(arg, "fn") ||
        VexOverseer_isReservedPrimitive(arg)) {
        return false;
    }
    if (ownerFile) {
        for (bytes g = 0u; g < (*ownerFile).genericParamCount; g++) {
            if (VexStr_equals((*ownerFile).genericParams[g], arg)) {
                return (*ownerFile).genericParamIsHandle != nullptr && (*ownerFile).genericParamIsHandle[g];
            }
        }
    }
    readonly VexFile *ac = vex_overseer_find_class(ov, arg);
    if (ac) {
        return !(*ac).isPrimitive || VexStr_equalsC((*ac).className, "Array");
    }
    return false;
}

static fn VexOverseer_checkGenericHandleBounds(readonly VexOverseer *ov, readonly VexFile *ownerFile,
                                               VexStr typeName, const VexStr *genericArgs,
                                               bytes genericArgCount, u32 line, bool *ok)
{
    if (genericArgCount == 0u || !genericArgs || typeName.len == 0u) {
        return;
    }
    readonly VexFile *gc = vex_overseer_find_class(ov, typeName);
    if (!gc || !(*gc).genericParamIsHandle) {
        return;
    }
    for (bytes ga = 0u; ga < genericArgCount; ga++) {
        bytes pidx = ga < (*gc).genericParamCount
                         ? ga
                         : ((*gc).hasVariadicGeneric && (*gc).genericParamCount > 0u
                                ? (*gc).genericParamCount - 1u
                                : (*gc).genericParamCount);
        if (pidx < (*gc).genericParamCount && (*gc).genericParamIsHandle[pidx]) {
            if (!VexOverseer_isHandleGenericArg(ov, ownerFile, genericArgs[ga])) {
                fprintf(stderr,
                        "%s:%u: generic error [HANDLE]: generic parameter '%.*s' of '%.*s' requires an owned #handle type (class or array<T>), not '%.*s'\n",
                        (*ownerFile).filename, line,
                        (i32) (*gc).genericParams[pidx].len, (*gc).genericParams[pidx].data,
                        (i32) (*gc).className.len, (*gc).className.data,
                        (i32) genericArgs[ga].len, genericArgs[ga].data);
                *ok = false;
            }
        }
    }
}

/**
 * Finds a class AST unit by exact class name.
 * @param ov   populated overseer state
 * @param name class name to look up
 * @return matching VexFile pointer or nullptr
 */
readonly VexFile *vex_overseer_find_class(readonly VexOverseer *ov, VexStr name)
{
    if (!ov) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        if (VexStr_equals((*ov).files[i].className, name) ||
            ((*ov).files[i].primitiveAlias.len > 0u &&
             VexStr_equals((*ov).files[i].primitiveAlias, name))) {
            return &(*ov).files[i];
        }
    }
    return nullptr;
}

/**
 * Finds an enum declaration by exact enum/class name.
 * @param ov   populated overseer state
 * @param name enum name to look up
 * @return matching VexEnumDecl pointer or nullptr
 */
readonly VexEnumDecl *vex_overseer_find_enum(readonly VexOverseer *ov, VexStr name)
{
    if (!ov) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*ov).fileCount; i++) {
        for (bytes e = 0u; e < (*ov).files[i].enumCount; e++) {
            if (VexStr_equals((*ov).files[i].enums[e].name, name)) {
                return &(*ov).files[i].enums[e];
            }
        }
    }
    return nullptr;
}

/**
 * Finds a struct field on a class or its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     field name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexField pointer or nullptr
 */
readonly VexField *vex_overseer_find_field(readonly VexOverseer *ov,
                                           readonly VexFile *cls,
                                           VexStr name,
                                           readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        for (bytes i = 0u; i < (*cur).fieldCount; i++) {
            if (VexStr_equals((*cur).fields[i].name, name)) {
                if (outOwner) {
                    *outOwner = cur;
                }
                return &(*cur).fields[i];
            }
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

/**
 * Finds a non-constructor method on a single class.
 * @param cls  class to search
 * @param name method name
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).methodCount; i++) {
        readonly VexMethod *m = &(*cls).methods[i];
        if (!(*m).isConstruct && !(*m).isDeconstruct && VexStr_equals((*m).name, name)) {
            return m;
        }
    }
    return nullptr;
}

/**
 * Finds a non-constructor method along a class and its ancestor chain.
 * @param ov       populated overseer state
 * @param cls      starting class
 * @param name     method name
 * @param outOwner optional output receiving the declaring class
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method_ancestors(readonly VexOverseer *ov,
                                                       readonly VexFile *cls,
                                                       VexStr name,
                                                       readonly VexFile **outOwner)
{
    if (outOwner) {
        *outOwner = nullptr;
    }
    readonly VexFile *cur = cls;
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        readonly VexMethod *m = vex_overseer_find_method(cur, name);
        if (m) {
            if (outOwner) {
                *outOwner = cur;
            }
            return m;
        }
        if ((*cur).parentName.len == 0u) {
            break;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return nullptr;
}

/**
 * Finds a module-level variable declared inside a class outside struct {}.
 * @param cls  class to search
 * @param name module variable name
 * @return matching VexModuleVar pointer or nullptr
 */
readonly VexModuleVar *vex_overseer_find_mod_var(readonly VexFile *cls, VexStr name)
{
    if (!cls) {
        return nullptr;
    }
    for (bytes i = 0u; i < (*cls).modVarCount; i++) {
        if (VexStr_equals((*cls).modVars[i].name, name)) {
            return &(*cls).modVars[i];
        }
    }
    return nullptr;
}

/**
 * Checks whether subName equals or inherits from baseName.
 * @param ov       populated overseer state
 * @param subName  candidate subclass name
 * @param baseName candidate base class name
 * @return true when subName is a subclass of baseName
 */
bool vex_overseer_is_subclass_of(readonly VexOverseer *ov, VexStr subName, VexStr baseName)
{
    if (!ov || subName.len == 0u || baseName.len == 0u) {
        return false;
    }
    if (VexStr_equals(subName, baseName)) {
        return true;
    }
    readonly VexFile *cur = vex_overseer_find_class(ov, subName);
    for (u32 depth = 0u; cur && depth < 16u; depth++) {
        if ((*cur).parentName.len == 0u) {
            break;
        }
        if (VexStr_equals((*cur).parentName, baseName)) {
            return true;
        }
        cur = vex_overseer_find_class(ov, (*cur).parentName);
    }
    return false;
}

/**
 * Records resolved metadata for an expression node.
 * @param ov   overseer state
 * @param meta metadata entry to store
 */
fn vex_overseer_record_expr(VexOverseer *ov, VexExprMeta meta)
{
    if (!ov || !(*ov).arena || !meta.expr) {
        return;
    }
    if ((*ov).exprMetaCount == (*ov).exprMetaCap) {
        bytes next = (*ov).exprMetaCap > 0u ? (*ov).exprMetaCap * 2u : 64u;
        (*ov).exprMeta = (VexExprMeta*) VexCompilerArena_grow(
            (*ov).arena,
            (*ov).exprMeta,
            (*ov).exprMetaCap * sizeof(VexExprMeta),
            next * sizeof(VexExprMeta));
        (*ov).exprMetaCap = next;
    }
    (*ov).exprMeta[(*ov).exprMetaCount] = meta;
    (*ov).exprMetaCount = (*ov).exprMetaCount + 1u;
}

/**
 * Looks up previously recorded metadata for an AST expression pointer.
 * @param ov   populated overseer state
 * @param expr AST expression pointer
 * @return matching VexExprMeta pointer or nullptr
 */
readonly VexExprMeta *vex_overseer_lookup_expr(readonly VexOverseer *ov, readonly VexExpr *expr)
{
    if (!ov || !expr) {
        return nullptr;
    }
    for (bytes i = (*ov).exprMetaCount; i > 0u; i--) {
        if ((*ov).exprMeta[i - 1u].expr == expr) {
            return &(*ov).exprMeta[i - 1u];
        }
    }
    return nullptr;
}

/**
 * Returns whether a method is reachable from program entrypoints.
 * @param ov      populated overseer state
 * @param fileIdx index into (*ov).files
 * @param methIdx index into (*ov).files[fileIdx].methods
 * @return true if the method is live
 */
bool vex_overseer_is_method_live(readonly VexOverseer *ov, bytes fileIdx, bytes methIdx)
{
    if (!ov || !(*ov).liveMethods || fileIdx >= (*ov).fileCount) {
        return true;
    }
    if (methIdx >= (*ov).files[fileIdx].methodCount || !(*ov).liveMethods[fileIdx]) {
        return true;
    }
    return (*ov).liveMethods[fileIdx][methIdx];
}

static bool VexOverseer_filenameMatchesClass(string path, VexStr className)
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

static bool VexOverseer_samePathCaseInsensitive(string a, string b)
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

static bool VexOverseer_packageValidFormat(VexStr pkg)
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

static bool VexOverseer_packageMatchesPath(string path, VexStr pkg)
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
    if (dirLen >= 10u && memcmp(path + dirLen - 10u, "corpus/err", 10u) == 0) {
        return true;
    }
    if (dirLen >= 14u && memcmp(path + dirLen - 14u, "corpus/feature", 14u) == 0) {
        return true;
    }
    if (dirLen >= 14u && memcmp(path + dirLen - 14u, "corpus/example", 14u) == 0) {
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

static fn VexOverseer_importDfs(readonly VexOverseer *ov, bytes idx, u8 *color, bool *ok)
{
    color[idx] = 1u;
    readonly VexFile *f = &(*ov).files[idx];
    for (bytes imp = 0u; imp < (*f).importCount; imp++) {
        VexStr target = (*f).imports[imp].className;
        for (bytes j = 0u; j < (*ov).fileCount; j++) {
            if (VexStr_equals((*ov).files[j].className, target)) {
                if (color[j] == 1u) {
                    fprintf(stderr,
                            "%s:%u: package error [IMPORT-CYCLE]: circular #import involving '%.*s'\n",
                            (*f).filename, (*f).imports[imp].line,
                            (i32) target.len, target.data);
                    *ok = false;
                } else if (color[j] == 0u) {
                    VexOverseer_importDfs(ov, j, color, ok);
                }
                break;
            }
        }
    }
    color[idx] = 2u;
}

static fn VexOverseer_checkAnnotUses(readonly VexOverseer *ov, readonly VexFile *f,
                                     readonly VexAnnotUse *annots, bytes annotCount, bool *ok)
{
    for (bytes a = 0u; a < annotCount; a++) {
        VexAnnotUse use = annots[a];
        if (use.owner.len > 0u) {
            readonly VexFile *owner = vex_overseer_find_class(ov, use.owner);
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
        if (VexOverseer_isBuiltinAnnot(use.name)) {
            if ((VexStr_equalsC(use.name, "primitive") || VexStr_equalsC(use.name, "intrinsic")) &&
                !((*f).packageName.len >= 5u && memcmp((*f).packageName.data, "core.", 5u) == 0)) {
                fprintf(stderr,
                        "%s:%u: annotation error [ANNOT-VIS]: internal annotation '#%.*s' is only permitted inside 'core.*' packages\n",
                        (*f).filename, use.line,
                        (i32) use.name.len, use.name.data);
                *ok = false;
            }
            continue;
        }
        u32 matches = 0u;
        for (bytes imp = 0u; imp < (*f).importCount; imp++) {
            readonly VexFile *ic = vex_overseer_find_class(ov, (*f).imports[imp].className);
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

static bool VexOverseer_methodSigsMatch(readonly VexMethod *sub, readonly VexMethod *base)
{
    if (!sub || !base) {
        return false;
    }
    if (!VexStr_equals((*sub).returnType, (*base).returnType) ||
        (*sub).returnIsSlice != (*base).returnIsSlice ||
        (*sub).paramCount != (*base).paramCount ||
        (*sub).isVariadic != (*base).isVariadic) {
        return false;
    }
    for (bytes p = 0u; p < (*sub).paramCount; p++) {
        if ((*sub).params[p].isSelf != (*base).params[p].isSelf) {
            return false;
        }
        if ((*sub).params[p].isSelf) {
            continue;
        }
        if (!VexStr_equals((*sub).params[p].typeName, (*base).params[p].typeName) ||
            (*sub).params[p].isSlice != (*base).params[p].isSlice) {
            return false;
        }
    }
    return true;
}

typedef struct VexOverseerReach {
    bool            **marked;
    bool            **scanned;
    readonly VexFile *files;
    bytes             fileCount;
    bool              changed;
} VexOverseerReach;

static bool VexOverseerReach_findFile(readonly VexOverseerReach *rt, VexStr name, bytes *outIdx)
{
    for (bytes i = 0u; i < (*rt).fileCount; i++) {
        if (VexStr_equals((*rt).files[i].className, name)) {
            *outIdx = i;
            return true;
        }
    }
    return false;
}

static fn VexOverseerReach_mark(VexOverseerReach *rt, bytes fi, bytes mi)
{
    if (fi < (*rt).fileCount && mi < (*rt).files[fi].methodCount && !(*rt).marked[fi][mi]) {
        (*rt).marked[fi][mi] = true;
        (*rt).changed = true;
    }
}

static fn VexOverseerReach_markByName(VexOverseerReach *rt, bytes fi, VexStr name)
{
    if (fi >= (*rt).fileCount) {
        return;
    }
    for (bytes m = 0u; m < (*rt).files[fi].methodCount; m++) {
        if (!(*rt).files[fi].methods[m].isConstruct &&
            !(*rt).files[fi].methods[m].isDeconstruct &&
            VexStr_equals((*rt).files[fi].methods[m].name, name)) {
            VexOverseerReach_mark(rt, fi, m);
        }
    }
    if ((*rt).files[fi].parentName.len > 0u) {
        bytes pfi = 0u;
        if (VexOverseerReach_findFile(rt, (*rt).files[fi].parentName, &pfi)) {
            VexOverseerReach_markByName(rt, pfi, name);
        }
    }
}

static fn VexOverseerReach_markConstructors(VexOverseerReach *rt, bytes fi)
{
    if (fi >= (*rt).fileCount) {
        return;
    }
    for (bytes m = 0u; m < (*rt).files[fi].methodCount; m++) {
        if ((*rt).files[fi].methods[m].isConstruct ||
            VexStr_equalsC((*rt).files[fi].methods[m].name, "close")) {
            VexOverseerReach_mark(rt, fi, m);
        }
    }
    if ((*rt).files[fi].parentName.len > 0u) {
        bytes pfi = 0u;
        if (VexOverseerReach_findFile(rt, (*rt).files[fi].parentName, &pfi)) {
            VexOverseerReach_markConstructors(rt, pfi);
        }
    }
}

static fn VexOverseerReach_markNameEverywhere(VexOverseerReach *rt, VexStr methName)
{
    for (bytes fi = 0u; fi < (*rt).fileCount; fi++) {
        readonly VexFile *f = &(*rt).files[fi];
        for (bytes m = 0u; m < (*f).methodCount; m++) {
            if (!(*f).methods[m].isConstruct &&
                !(*f).methods[m].isDeconstruct &&
                VexStr_equals((*f).methods[m].name, methName)) {
                VexOverseerReach_mark(rt, fi, m);
            }
        }
    }
}

static fn VexOverseerReach_scanStmts(VexOverseerReach *rt, bytes curFi,
                                     VexStmt *readonly *stmts, bytes count);

static fn VexOverseerReach_scanExpr(VexOverseerReach *rt, bytes curFi, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_FN_REF: {
            bytes tfi = 0u;
            if ((*e).as.fnRef.owner.len > 0u &&
                VexOverseerReach_findFile(rt, (*e).as.fnRef.owner, &tfi)) {
                VexOverseerReach_markByName(rt, tfi, (*e).as.fnRef.target);
            } else {
                VexOverseerReach_markNameEverywhere(rt, (*e).as.fnRef.target);
            }
            break;
        }
        case VEX_EXPR_LAMBDA:
            VexOverseerReach_scanStmts(rt, curFi, (*e).as.lambda.body, (*e).as.lambda.bodyCount);
            break;
        case VEX_EXPR_VIEW_LIT:
            for (bytes i = 0u; i < (*e).as.viewLit.itemCount; i++) {
                VexOverseerReach_scanExpr(rt, curFi, (*e).as.viewLit.items[i]);
            }
            break;
        case VEX_EXPR_IDENT:
            VexOverseerReach_markByName(rt, curFi, (*e).as.lit);
            break;
        case VEX_EXPR_CALL:
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexOverseerReach_scanExpr(rt, curFi, (*e).as.call.args[i]);
            }
            if ((*e).as.call.isConstructDelegate) {
                VexOverseerReach_markConstructors(rt, curFi);
                break;
            }
            if ((*e).as.call.callee) {
                readonly VexExpr *cal = (*e).as.call.callee;
                if ((*cal).kind == VEX_EXPR_IDENT) {
                    bytes tfi = 0u;
                    if (VexOverseerReach_findFile(rt, (*cal).as.lit, &tfi)) {
                        VexOverseerReach_markConstructors(rt, tfi);
                    }
                    VexOverseerReach_markByName(rt, curFi, (*cal).as.lit);
                } else if ((*cal).kind == VEX_EXPR_MEMBER && (*cal).as.member.object) {
                    readonly VexExpr *obj = (*cal).as.member.object;
                    VexStr fld = (*cal).as.member.field;
                    VexOverseerReach_scanExpr(rt, curFi, obj);
                    if ((*obj).kind == VEX_EXPR_SELF) {
                        VexOverseerReach_markByName(rt, curFi, fld);
                    } else if ((*obj).kind == VEX_EXPR_IDENT) {
                        if (VexStr_equalsC((*obj).as.lit, "Class") ||
                            VexStr_equalsC((*obj).as.lit, "Object")) {
                            if (VexStr_equalsC(fld, "equals") ||
                                VexStr_equalsC(fld, "hash") ||
                                VexStr_equalsC(fld, "toString")) {
                                VexOverseerReach_markNameEverywhere(rt, fld);
                            }
                        } else {
                            bytes tfi = 0u;
                            if (VexOverseerReach_findFile(rt, (*obj).as.lit, &tfi)) {
                                VexOverseerReach_markByName(rt, tfi, fld);
                            } else {
                                VexOverseerReach_markNameEverywhere(rt, fld);
                            }
                        }
                    } else {
                        VexOverseerReach_markNameEverywhere(rt, fld);
                    }
                } else {
                    VexOverseerReach_scanExpr(rt, curFi, cal);
                }
            }
            break;
        case VEX_EXPR_MEMBER: {
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.member.object);
            readonly VexExpr *obj = (*e).as.member.object;
            bytes tfi = 0u;
            if (obj && (*obj).kind == VEX_EXPR_IDENT &&
                VexOverseerReach_findFile(rt, (*obj).as.lit, &tfi)) {
                VexOverseerReach_markByName(rt, tfi, (*e).as.member.field);
            }
            break;
        }
        case VEX_EXPR_INDEX:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.index.object);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.object);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.start);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.slice.end);
            break;
        case VEX_EXPR_CAST:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.cast.operand);
            break;
        case VEX_EXPR_UNARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.unary.operand);
            break;
        case VEX_EXPR_POSTFIX:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.postfix.operand);
            break;
        case VEX_EXPR_BINARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.binary.left);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.binary.right);
            break;
        case VEX_EXPR_TERNARY:
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.cond);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.thenExpr);
            VexOverseerReach_scanExpr(rt, curFi, (*e).as.ternary.elseExpr);
            break;
        default:
            break;
    }
}

static fn VexOverseerReach_scanStmts(VexOverseerReach *rt, bytes curFi,
                                     VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.varDecl.init);
                break;
            case VEX_STMT_ASSIGN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.assign.target);
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.assign.value);
                break;
            case VEX_STMT_RETURN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.ret.value);
                break;
            case VEX_STMT_IF:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.ifStmt.cond);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.whileStmt.cond);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.inits[k].init);
                }
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.cond);
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forC.step);
                if ((*s).as.forC.stepStmt) {
                    VexStmt *stArr[1];
                    stArr[0] = (*s).as.forC.stepStmt;
                    VexOverseerReach_scanStmts(rt, curFi, stArr, 1u);
                }
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.forIn.iterable);
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            case VEX_STMT_SWITCH:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                        VexOverseerReach_scanExpr(rt, curFi, (*s).as.switchStmt.cases[c].values[vi]);
                    }
                    VexOverseerReach_scanStmts(rt, curFi, (*s).as.switchStmt.cases[c].body,
                                               (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_DECONSTRUCT:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.decon.target);
                VexOverseerReach_markNameEverywhere(rt, VexStr_fromC("close"));
                break;
            case VEX_STMT_EXPR:
                VexOverseerReach_scanExpr(rt, curFi, (*s).as.exprStmt.expr);
                break;
            case VEX_STMT_BLOCK:
                VexOverseerReach_scanStmts(rt, curFi, (*s).as.block.stmts, (*s).as.block.count);
                break;
            default:
                break;
        }
    }
}

static fn VexOverseer_computeReachability(VexOverseer *ov)
{
    bytes fileCount = (*ov).fileCount;
    if (fileCount == 0u) {
        return;
    }
    VexOverseerReach rt;
    rt.files = (*ov).files;
    rt.fileCount = fileCount;
    rt.changed = true;
    rt.marked = (bool**) VexCompilerArena_alloc((*ov).arena, fileCount * sizeof(bool*));
    rt.scanned = (bool**) VexCompilerArena_alloc((*ov).arena, fileCount * sizeof(bool*));
    for (bytes fi = 0u; fi < fileCount; fi++) {
        bytes mc = (*ov).files[fi].methodCount;
        if (mc > 0u) {
            rt.marked[fi] = (bool*) VexCompilerArena_alloc((*ov).arena, mc * sizeof(bool));
            rt.scanned[fi] = (bool*) VexCompilerArena_alloc((*ov).arena, mc * sizeof(bool));
            memset(rt.marked[fi], 0, mc * sizeof(bool));
            memset(rt.scanned[fi], 0, mc * sizeof(bool));
        } else {
            rt.marked[fi] = nullptr;
            rt.scanned[fi] = nullptr;
        }
    }

    bool hasEntryMain = false;
    if (!(*ov).isLib) {
        for (bytes m = 0u; m < (*ov).files[0].methodCount; m++) {
            if (!(*ov).files[0].methods[m].hasSelf &&
                VexStr_equalsC((*ov).files[0].methods[m].name, "main")) {
                hasEntryMain = true;
                break;
            }
        }
    }

    for (bytes fi = 0u; fi < fileCount; fi++) {
        for (bytes k = 0u; k < (*ov).files[fi].modVarCount; k++) {
            if (!(*ov).files[fi].modVars[k].isIntrinsic) {
                VexOverseerReach_scanExpr(&rt, fi, (*ov).files[fi].modVars[k].init);
            }
        }
    }

    if (hasEntryMain) {
        for (bytes m = 0u; m < (*ov).files[0].methodCount; m++) {
            if (!(*ov).files[0].methods[m].hasSelf &&
                VexStr_equalsC((*ov).files[0].methods[m].name, "main")) {
                VexOverseerReach_mark(&rt, 0u, m);
            }
        }
    } else {
        for (bytes fi = 0u; fi < fileCount; fi++) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (!(*ov).files[fi].methods[m].isPrivate &&
                    !(*ov).files[fi].methods[m].isIntrinsic &&
                    !(*ov).files[fi].methods[m].isAbstract) {
                    VexOverseerReach_mark(&rt, fi, m);
                }
            }
        }
    }

    for (bytes fi = 0u; fi < fileCount; fi++) {
        if ((*ov).files[fi].genericParamCount > 0u) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (!(*ov).files[fi].methods[m].isPrivate &&
                    !(*ov).files[fi].methods[m].isIntrinsic &&
                    !(*ov).files[fi].methods[m].isAbstract) {
                    VexOverseerReach_mark(&rt, fi, m);
                }
            }
        }
        if ((*ov).files[fi].parentName.len == 0u) {
            continue;
        }
        bytes pfi = 0u;
        if (!VexOverseerReach_findFile(&rt, (*ov).files[fi].parentName, &pfi)) {
            continue;
        }
        for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
            readonly VexMethod *cm = &(*ov).files[fi].methods[m];
            if ((*cm).isPrivate || (*cm).isConstruct || !(*cm).hasSelf) {
                continue;
            }
            for (bytes pm = 0u; pm < (*ov).files[pfi].methodCount; pm++) {
                if ((*ov).files[pfi].methods[pm].isAbstract &&
                    VexStr_equals((*ov).files[pfi].methods[pm].name, (*cm).name)) {
                    VexOverseerReach_mark(&rt, fi, m);
                    break;
                }
            }
        }
    }

    while (rt.changed) {
        rt.changed = false;
        for (bytes fi = 0u; fi < fileCount; fi++) {
            for (bytes m = 0u; m < (*ov).files[fi].methodCount; m++) {
                if (rt.marked[fi][m] && !rt.scanned[fi][m]) {
                    rt.scanned[fi][m] = true;
                    if (!(*ov).files[fi].methods[m].isIntrinsic &&
                        !(*ov).files[fi].methods[m].isAbstract) {
                        VexOverseerReach_scanStmts(
                            &rt, fi,
                            (*ov).files[fi].methods[m].body,
                            (*ov).files[fi].methods[m].bodyCount);
                    }
                }
            }
        }
    }

    (*ov).liveMethods = rt.marked;
}

/**
 * Runs the Overseer metadata, structural validation, and reachability pass.
 * @param ov        overseer state to initialize and populate
 * @param arena     compiler arena for metadata allocations
 * @param files     parsed VexFile units
 * @param fileCount number of parsed units
 * @param isLib     true when building a static library (all non-private methods live)
 * @return true when structural metadata checks pass with zero errors
 */
bool vex_overseer_run(VexOverseer *ov, VexCompilerArena *arena,
                      readonly VexFile *files, bytes fileCount, bool isLib)
{
    memset(ov, 0, sizeof(VexOverseer));
    (*ov).arena = arena;
    (*ov).files = files;
    (*ov).fileCount = fileCount;
    (*ov).isLib = isLib;

    bool ok = true;

    if (fileCount > 0u) {
        u8 *impColor = (u8*) VexCompilerArena_alloc(arena, fileCount * sizeof(u8));
        memset(impColor, 0, fileCount * sizeof(u8));
        for (bytes i = 0u; i < fileCount; i++) {
            if (impColor[i] == 0u) {
                VexOverseer_importDfs(ov, i, impColor, &ok);
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        if (files[i].outerClassName.len > 0u) {
            continue;
        }
        for (bytes j = i + 1u; j < fileCount; j++) {
            if (files[j].outerClassName.len > 0u) {
                continue;
            }
            if (VexOverseer_samePathCaseInsensitive(files[i].filename, files[j].filename)) {
                fprintf(stderr, "%s: error [NAME]: case-insensitive duplicate file collision with '%s'\n",
                        files[j].filename, files[i].filename);
                ok = false;
            }
        }
    }

    for (bytes i = 0u; i < fileCount; i++) {
        readonly VexFile *f = &files[i];
        readonly VexFile *parent = nullptr;

        if ((*f).outerClassName.len == 0u &&
            !VexOverseer_filenameMatchesClass((*f).filename, (*f).className) &&
            !((*f).primitiveAlias.len > 0u &&
              VexOverseer_filenameMatchesClass((*f).filename, (*f).primitiveAlias))) {
            fprintf(stderr, "%s: error [NAME]: filename must match class '%.*s' case-sensitively\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }

        if (VexOverseer_isReservedPrimitive((*f).className)) {
            fprintf(stderr, "%s: lexical error [LEX-004]: class '%.*s' shadows reserved primitive type\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }
        if ((*f).className.len > 0u && !isupper((unsigned char) (*f).className.data[0])) {
            fprintf(stderr, "%s: naming error [NAME-CONV]: class name '%.*s' must be PascalCase (start with uppercase letter)\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }
        if ((*f).isPrimitive && (*f).primitiveAlias.len > 0u &&
            !islower((unsigned char) (*f).primitiveAlias.data[0])) {
            fprintf(stderr, "%s: naming error [NAME-CONV]: #primitive alias '%.*s' must be lowercase\n",
                    (*f).filename, (i32) (*f).primitiveAlias.len, (*f).primitiveAlias.data);
            ok = false;
        }
        for (bytes en = 0u; en < (*f).enumCount; en++) {
            VexStr ename = (*f).enums[en].name;
            if (ename.len > 0u && !isupper((unsigned char) ename.data[0])) {
                fprintf(stderr, "%s: naming error [NAME-CONV]: enum name '%.*s' must be PascalCase (start with uppercase letter)\n",
                        (*f).filename, (i32) ename.len, ename.data);
                ok = false;
            }
        }

        if (!VexOverseer_packageValidFormat((*f).packageName)) {
            fprintf(stderr, "%s: package error [PKG]: invalid #package format '%.*s'\n",
                    (*f).filename, (i32) (*f).packageName.len, (*f).packageName.data);
            ok = false;
        } else if (!VexOverseer_packageMatchesPath((*f).filename, (*f).packageName)) {
            fprintf(stderr, "%s: package error [PKG]: #package '%.*s' does not match directory path\n",
                    (*f).filename, (i32) (*f).packageName.len, (*f).packageName.data);
            ok = false;
        }

        for (bytes imp = 0u; imp < (*f).importCount; imp++) {
            readonly VexFile *ic = vex_overseer_find_class(ov, (*f).imports[imp].className);
            if (ic && ic != f) {
                if ((*ic).isPrivate) {
                    fprintf(stderr, "%s:%u: visibility error [VIS]: cannot import private class '%.*s'\n",
                            (*f).filename, (*f).imports[imp].line,
                            (i32) (*ic).className.len, (*ic).className.data);
                    ok = false;
                } else if ((*ic).isInternal && !VexStr_equals((*f).packageName, (*ic).packageName)) {
                    fprintf(stderr, "%s:%u: visibility error [VIS]: cannot import internal class '%.*s' from another package\n",
                            (*f).filename, (*f).imports[imp].line,
                            (i32) (*ic).className.len, (*ic).className.data);
                    ok = false;
                }
            }
            for (bytes j = imp + 1u; j < (*f).importCount; j++) {
                if (VexStr_equals((*f).imports[imp].path, (*f).imports[j].path)) {
                    fprintf(stderr, "%s:%u: package error [PKG]: duplicate #import '%.*s'\n",
                            (*f).filename, (*f).imports[j].line,
                            (i32) (*f).imports[j].path.len, (*f).imports[j].path.data);
                    ok = false;
                }
            }
        }

        VexOverseer_checkAnnotUses(ov, f, (*f).annots, (*f).annotCount, &ok);

        if ((*f).isAbstract && (*f).isFinal) {
            fprintf(stderr, "%s: error [ABSTRACT]: class '%.*s' cannot be both abstract and final\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }
        if ((*f).isPrimitive && (*f).isAbstract) {
            fprintf(stderr, "%s: primitive error [PRIMITIVE]: #primitive class '%.*s' cannot be abstract\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data);
            ok = false;
        }
        if ((*f).isPrimitive && (*f).parentName.len > 0u) {
            fprintf(stderr, "%s: primitive error [PRIMITIVE]: #primitive class '%.*s' cannot inherit from '%.*s'\n",
                    (*f).filename, (i32) (*f).className.len, (*f).className.data,
                    (i32) (*f).parentName.len, (*f).parentName.data);
            ok = false;
        }

        if ((*f).parentName.len > 0u) {
            parent = vex_overseer_find_class(ov, (*f).parentName);
            if (!parent) {
                fprintf(stderr, "%s: error: parent class '%.*s' not found in build units\n",
                        (*f).filename, (i32) (*f).parentName.len, (*f).parentName.data);
                ok = false;
            } else if ((*parent).isPrimitive) {
                fprintf(stderr, "%s: primitive error [PRIMITIVE]: cannot inherit from #primitive class '%.*s'\n",
                        (*f).filename, (i32) (*parent).className.len, (*parent).className.data);
                ok = false;
            } else if ((*parent).isFinal) {
                fprintf(stderr, "%s: error [FINAL]: cannot inherit from final class '%.*s'\n",
                        (*f).filename, (i32) (*parent).className.len, (*parent).className.data);
                ok = false;
            } else if (!(*parent).isAbstract) {
                fprintf(stderr, "%s: error [INHERIT]: cannot inherit from non-abstract class '%.*s'; declare it 'abstract class'\n",
                        (*f).filename, (i32) (*parent).className.len, (*parent).className.data);
                ok = false;
            } else {
                readonly VexFile *walk = parent;
                for (bytes hop = 0u; walk && hop <= fileCount; hop++) {
                    if (walk == f) {
                        fprintf(stderr, "%s: error [CYCLE]: circular inheritance cycle involving '%.*s'\n",
                                (*f).filename, (i32) (*f).className.len, (*f).className.data);
                        ok = false;
                        break;
                    }
                    if ((*walk).parentName.len == 0u) {
                        break;
                    }
                    walk = vex_overseer_find_class(ov, (*walk).parentName);
                }
                if (!(*f).isAbstract) {
                    readonly VexFile *anc = parent;
                    for (bytes hop = 0u; anc && hop <= fileCount; hop++) {
                        for (bytes am = 0u; am < (*anc).methodCount; am++) {
                            if ((*anc).methods[am].isAbstract &&
                                !vex_overseer_find_method(f, (*anc).methods[am].name)) {
                                fprintf(stderr,
                                        "%s: error [ABSTRACT]: concrete class '%.*s' must implement abstract method '%.*s' from '%.*s'\n",
                                        (*f).filename,
                                        (i32) (*f).className.len, (*f).className.data,
                                        (i32) (*anc).methods[am].name.len, (*anc).methods[am].name.data,
                                        (i32) (*anc).className.len, (*anc).className.data);
                                ok = false;
                            }
                        }
                        if ((*anc).parentName.len == 0u || anc == f) {
                            break;
                        }
                        anc = vex_overseer_find_class(ov, (*anc).parentName);
                    }
                }
            }
        }

        if ((*f).inheritsStruct && (*f).parentName.len == 0u) {
            fprintf(stderr, "%s: error: 'inherits' inside struct requires a parent class\n",
                    (*f).filename);
            ok = false;
        }

        for (bytes gp = 0u; gp < (*f).genericParamCount; gp++) {
            VexStr gpName = (*f).genericParams[gp];
            if (!VexOverseer_isPascalCaseIdent(gpName)) {
                fprintf(stderr,
                        "%s: generic error [GENERIC-NAME]: generic type parameter '%.*s' in '%.*s' must use PascalCase (start with an uppercase letter)\n",
                        (*f).filename,
                        (i32) gpName.len, gpName.data,
                        (i32) (*f).className.len, (*f).className.data);
                ok = false;
            }
            for (bytes gp2 = gp + 1u; gp2 < (*f).genericParamCount; gp2++) {
                if (VexStr_equals(gpName, (*f).genericParams[gp2])) {
                    fprintf(stderr,
                            "%s: generic error [GENERIC]: duplicate generic type parameter '%.*s' in '%.*s'\n",
                            (*f).filename,
                            (i32) gpName.len, gpName.data,
                            (i32) (*f).className.len, (*f).className.data);
                    ok = false;
                }
            }
            if ((*f).outerClassName.len > 0u) {
                readonly VexFile *outerCls = vex_overseer_find_class(ov, (*f).outerClassName);
                if (outerCls) {
                    for (bytes og = 0u; og < (*outerCls).genericParamCount; og++) {
                        if (VexStr_equals(gpName, (*outerCls).genericParams[og])) {
                            fprintf(stderr,
                                    "%s: generic error [GENERIC]: nested class '%.*s' generic parameter '%.*s' shadows outer class '%.*s' generic parameter\n",
                                    (*f).filename,
                                    (i32) (*f).className.len, (*f).className.data,
                                    (i32) gpName.len, gpName.data,
                                    (i32) (*outerCls).className.len, (*outerCls).className.data);
                            ok = false;
                        }
                    }
                }
            }
        }

        for (bytes ei = 0u; ei < (*f).enumCount; ei++) {
            readonly VexEnumDecl *ed = &(*f).enums[ei];
            for (bytes v1 = 0u; v1 < (*ed).variantCount; v1++) {
                for (bytes v2 = v1 + 1u; v2 < (*ed).variantCount; v2++) {
                    if (VexStr_equals((*ed).variants[v1], (*ed).variants[v2])) {
                        fprintf(stderr, "%s:%u: enum error [ENUM]: duplicate enum variant '%.*s' in '%.*s'\n",
                                (*f).filename, (*ed).line,
                                (i32) (*ed).variants[v2].len, (*ed).variants[v2].data,
                                (i32) (*ed).name.len, (*ed).name.data);
                        ok = false;
                    }
                }
            }
        }

        for (bytes mi = 0u; mi < (*f).modVarCount; mi++) {
            readonly VexModuleVar *mv = &(*f).modVars[mi];
            if ((*mv).isAtomic && !VexOverseer_isScalarAtomicType((*mv).typeName, (*mv).isSlice)) {
                fprintf(stderr, "%s:%u: atomic error [ATOMIC]: atomic is only valid on scalar numeric/bool types, not '%.*s%s'\n",
                        (*f).filename, (*mv).line,
                        (i32) (*mv).typeName.len, (*mv).typeName.data,
                        (*mv).isSlice ? "[]" : "");
                ok = false;
            }
            if ((*mv).genericArgCount > 0u) {
                for (bytes ga = 0u; ga < (*mv).genericArgCount; ga++) {
                    if (VexStr_equalsC((*mv).genericArgs[ga], "any") || VexStr_equalsC((*mv).genericArgs[ga], "any[]")) {
                        fprintf(stderr, "%s:%u: generic error [GENERIC]: 'any' is an opaque pointer, not a concrete type, and cannot be used as a generic type argument in '%.*s<...>'\n",
                                (*f).filename, (*mv).line,
                                (i32) (*mv).typeName.len, (*mv).typeName.data);
                        ok = false;
                    }
                }
                readonly VexFile *gc = vex_overseer_find_class(ov, (*mv).typeName);
                bool arityBad = gc && ((*gc).hasVariadicGeneric
                                           ? ((*mv).genericArgCount + 1u < (*gc).genericParamCount)
                                           : ((*gc).genericParamCount != (*mv).genericArgCount));
                if (arityBad) {
                    fprintf(stderr, "%s:%u: generic error [GENERIC]: class '%.*s' expects %zu generic type argument(s), got %zu\n",
                            (*f).filename, (*mv).line,
                            (i32) (*gc).className.len, (*gc).className.data,
                            (*gc).genericParamCount, (*mv).genericArgCount);
                    ok = false;
                }
                VexOverseer_checkGenericHandleBounds(ov, f, (*mv).typeName, (*mv).genericArgs,
                                                     (*mv).genericArgCount, (*mv).line, &ok);
            }
        }

        for (bytes fi = 0u; fi < (*f).fieldCount; fi++) {
            if ((*f).isPrimitive && !(*f).fields[fi].isSlice &&
                VexStr_equals((*f).fields[fi].typeName, (*f).className)) {
                fprintf(stderr, "%s:%u: primitive error [PRIMITIVE]: #primitive class '%.*s' cannot contain direct recursive self-field '%.*s'\n",
                        (*f).filename, (*f).fields[fi].line,
                        (i32) (*f).className.len, (*f).className.data,
                        (i32) (*f).fields[fi].name.len, (*f).fields[fi].name.data);
                ok = false;
            }
            if (VexOverseer_isReservedPrimitive((*f).fields[fi].name)) {
                fprintf(stderr, "%s:%u: lexical error [LEX-004]: field '%.*s' shadows reserved primitive\n",
                        (*f).filename, (*f).fields[fi].line,
                        (i32) (*f).fields[fi].name.len, (*f).fields[fi].name.data);
                ok = false;
            }
            if ((*f).fields[fi].isAtomic &&
                !VexOverseer_isScalarAtomicType((*f).fields[fi].typeName, (*f).fields[fi].isSlice)) {
                fprintf(stderr, "%s:%u: atomic error [ATOMIC]: atomic field '%.*s' requires scalar numeric/bool type, not '%.*s%s'\n",
                        (*f).filename, (*f).fields[fi].line,
                        (i32) (*f).fields[fi].name.len, (*f).fields[fi].name.data,
                        (i32) (*f).fields[fi].typeName.len, (*f).fields[fi].typeName.data,
                        (*f).fields[fi].isSlice ? "[]" : "");
                ok = false;
            }
            if ((*f).fields[fi].genericArgCount > 0u) {
                for (bytes ga = 0u; ga < (*f).fields[fi].genericArgCount; ga++) {
                    if (VexStr_equalsC((*f).fields[fi].genericArgs[ga], "any") || VexStr_equalsC((*f).fields[fi].genericArgs[ga], "any[]")) {
                        fprintf(stderr, "%s:%u: generic error [GENERIC]: 'any' is an opaque pointer, not a concrete type, and cannot be used as a generic type argument in '%.*s<...>'\n",
                                (*f).filename, (*f).fields[fi].line,
                                (i32) (*f).fields[fi].typeName.len, (*f).fields[fi].typeName.data);
                        ok = false;
                    }
                }
                readonly VexFile *gc = vex_overseer_find_class(ov, (*f).fields[fi].typeName);
                bool arityBad = gc && ((*gc).hasVariadicGeneric
                                           ? ((*f).fields[fi].genericArgCount + 1u < (*gc).genericParamCount)
                                           : ((*gc).genericParamCount != (*f).fields[fi].genericArgCount));
                if (arityBad) {
                    fprintf(stderr, "%s:%u: generic error [GENERIC]: class '%.*s' expects %zu generic type argument(s), got %zu\n",
                            (*f).filename, (*f).fields[fi].line,
                            (i32) (*gc).className.len, (*gc).className.data,
                            (*gc).genericParamCount, (*f).fields[fi].genericArgCount);
                    ok = false;
                }
                VexOverseer_checkGenericHandleBounds(ov, f, (*f).fields[fi].typeName,
                                                     (*f).fields[fi].genericArgs,
                                                     (*f).fields[fi].genericArgCount,
                                                     (*f).fields[fi].line, &ok);
            }
            for (bytes fj = fi + 1u; fj < (*f).fieldCount; fj++) {
                if (VexStr_equals((*f).fields[fi].name, (*f).fields[fj].name)) {
                    fprintf(stderr, "%s:%u: scope error [SCOPE]: duplicate struct field '%.*s' in '%.*s'\n",
                            (*f).filename, (*f).fields[fj].line,
                            (i32) (*f).fields[fj].name.len, (*f).fields[fj].name.data,
                            (i32) (*f).className.len, (*f).className.data);
                    ok = false;
                }
            }
        }

        for (bytes m = 0u; m < (*f).methodCount; m++) {
            readonly VexMethod *meth = &(*f).methods[m];
            VexOverseer_checkAnnotUses(ov, f, (*meth).annots, (*meth).annotCount, &ok);
            if ((*meth).isIntrinsic && ((*meth).isAbstract || (*meth).isGetter || (*meth).isSetter)) {
                fprintf(stderr, "%s:%u: annotation error [INTRINSIC]: #intrinsic cannot be combined with abstract, #getter, or #setter on '%.*s'\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if ((*meth).isPrimitive && (!(*meth).isIntrinsic || !(*meth).isPrivate)) {
                fprintf(stderr, "%s:%u: annotation error [PRIMITIVE]: #primitive method '%.*s' must also be #intrinsic and private\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if ((*meth).isGetter && (*meth).isSetter) {
                fprintf(stderr, "%s:%u: annotation error [GETTER]: method '%.*s' cannot be both #getter and #setter\n",
                        (*f).filename, (*meth).line,
                        (i32) (*meth).name.len, (*meth).name.data);
                ok = false;
            }
            if ((*meth).isGetter) {
                if ((*meth).isAbstract || !(*meth).hasSelf || (*meth).returnType.len == 0u ||
                    VexStr_equalsC((*meth).returnType, "fn")) {
                    fprintf(stderr, "%s:%u: annotation error [GETTER]: #getter '%.*s' must be a non-abstract instance method returning a value\n",
                            (*f).filename, (*meth).line,
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
            }
            if ((*meth).isSetter) {
                if ((*meth).isAbstract || !(*meth).hasSelf || (*meth).paramCount < 2u) {
                    fprintf(stderr, "%s:%u: annotation error [SETTER]: #setter '%.*s' must be a non-abstract instance method with at least one value parameter\n",
                            (*f).filename, (*meth).line,
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
            }
            for (bytes vp = 0u; vp < (*meth).paramCount; vp++) {
                if ((*meth).params[vp].isVariadic && vp + 1u < (*meth).paramCount) {
                    fprintf(stderr,
                            "%s:%u: varargs error [VARARGS]: variadic parameter must be the last parameter in '%.*s'\n",
                            (*f).filename, (*meth).params[vp].line,
                            (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                }
                if ((*meth).params[vp].genericArgCount > 0u) {
                    for (bytes ga = 0u; ga < (*meth).params[vp].genericArgCount; ga++) {
                        if (VexStr_equalsC((*meth).params[vp].genericArgs[ga], "any") || VexStr_equalsC((*meth).params[vp].genericArgs[ga], "any[]")) {
                            fprintf(stderr, "%s:%u: generic error [GENERIC]: 'any' is an opaque pointer, not a concrete type, and cannot be used as a generic type argument in '%.*s<...>'\n",
                                    (*f).filename, (*meth).params[vp].line,
                                    (i32) (*meth).params[vp].typeName.len, (*meth).params[vp].typeName.data);
                            ok = false;
                        }
                    }
                    readonly VexFile *gc = vex_overseer_find_class(ov, (*meth).params[vp].typeName);
                    bool arityBad = gc && ((*gc).hasVariadicGeneric
                                               ? ((*meth).params[vp].genericArgCount + 1u < (*gc).genericParamCount)
                                               : ((*gc).genericParamCount != (*meth).params[vp].genericArgCount));
                    if (arityBad) {
                        fprintf(stderr, "%s:%u: generic error [GENERIC]: class '%.*s' expects %zu generic type argument(s), got %zu\n",
                                (*f).filename, (*meth).params[vp].line,
                                (i32) (*gc).className.len, (*gc).className.data,
                                (*gc).genericParamCount, (*meth).params[vp].genericArgCount);
                        ok = false;
                    }
                    VexOverseer_checkGenericHandleBounds(ov, f, (*meth).params[vp].typeName,
                                                         (*meth).params[vp].genericArgs,
                                                         (*meth).params[vp].genericArgCount,
                                                         (*meth).params[vp].line, &ok);
                }
                if ((*meth).params[vp].isAtomic &&
                    !VexOverseer_isScalarAtomicType((*meth).params[vp].typeName, (*meth).params[vp].isSlice)) {
                    fprintf(stderr, "%s:%u: atomic error [ATOMIC]: atomic parameter '%.*s' requires scalar numeric/bool type\n",
                            (*f).filename, (*meth).params[vp].line,
                            (i32) (*meth).params[vp].name.len, (*meth).params[vp].name.data);
                    ok = false;
                }
            }
            for (bytes ga = 0u; ga < (*meth).returnGenericArgCount; ga++) {
                if (VexStr_equalsC((*meth).returnGenericArgs[ga], "any") || VexStr_equalsC((*meth).returnGenericArgs[ga], "any[]")) {
                    fprintf(stderr, "%s:%u: generic error [GENERIC]: 'any' is an opaque pointer, not a concrete type, and cannot be used as a generic type argument in '%.*s<...>'\n",
                            (*f).filename, (*meth).line,
                            (i32) (*meth).returnType.len, (*meth).returnType.data);
                    ok = false;
                }
            }
            if ((*meth).returnGenericArgCount > 0u) {
                VexOverseer_checkGenericHandleBounds(ov, f, (*meth).returnType,
                                                     (*meth).returnGenericArgs,
                                                     (*meth).returnGenericArgCount,
                                                     (*meth).line, &ok);
            }
            if (!(*meth).isConstruct && !(*meth).isDeconstruct && (*meth).name.len > 0u) {
                for (bytes k = m + 1u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if (!(*other).isConstruct && !(*other).isDeconstruct &&
                        VexStr_equals((*other).name, (*meth).name) &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        bool sameSig = true;
                        for (bytes p = 0u; p < (*meth).paramCount; p++) {
                            if (!VexStr_equals((*meth).params[p].typeName, (*other).params[p].typeName) ||
                                (*meth).params[p].isSlice != (*other).params[p].isSlice) {
                                sameSig = false;
                                break;
                            }
                        }
                        if (sameSig) {
                            fprintf(stderr,
                                    "%s:%u: overload error [OVERLOAD]: duplicate method '%.*s.%.*s' with identical parameter signature\n",
                                    (*f).filename, (*other).line,
                                    (i32) (*f).className.len, (*f).className.data,
                                    (i32) (*other).name.len, (*other).name.data);
                            ok = false;
                        }
                    }
                }
            }
            if (!(*meth).isIntrinsic && !(*meth).isAbstract && (*meth).isOverride) {
                if (!parent) {
                    fprintf(stderr, "%s:%u: override error [OVERRIDE]: #override on '%.*s' without a parent class\n",
                            (*f).filename, (*meth).line, (i32) (*meth).name.len, (*meth).name.data);
                    ok = false;
                } else {
                    readonly VexMethod *pm = vex_overseer_find_method_ancestors(ov, parent, (*meth).name, nullptr);
                    if (!pm) {
                        fprintf(stderr, "%s:%u: override error [OVERRIDE]: #override '%.*s' not found in parent class '%.*s'\n",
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
                    } else if (!VexOverseer_methodSigsMatch(meth, pm)) {
                        fprintf(stderr, "%s:%u: override error [OVERRIDE]: #override '%.*s' signature does not match parent method\n",
                                (*f).filename, (*meth).line,
                                (i32) (*meth).name.len, (*meth).name.data);
                        ok = false;
                    }
                }
            }
            if ((*meth).isConstruct) {
                if (!(*f).hasStruct) {
                    fprintf(stderr, "%s:%u: constructor error [CTOR]: construct(...) requires a struct {} block in '%.*s'\n",
                            (*f).filename, (*meth).line,
                            (i32) (*f).className.len, (*f).className.data);
                    ok = false;
                }
                for (bytes k = m + 1u; k < (*f).methodCount; k++) {
                    readonly VexMethod *other = &(*f).methods[k];
                    if ((*other).isConstruct &&
                        (*other).paramCount == (*meth).paramCount &&
                        (*other).isVariadic == (*meth).isVariadic) {
                        fprintf(stderr, "%s:%u: constructor error [CTOR]: duplicate construct(...) with %zu parameter(s)\n",
                                (*f).filename, (*other).line, (*meth).paramCount);
                        ok = false;
                    }
                }
            }
        }

        bool isSingleValuePrim = (*f).isPrimitive && (*f).primitiveFieldCount == 1u &&
                                 (*f).fieldCount > 0u && !(*f).fields[0].isSlice &&
                                 !(*f).hasVariadicGeneric;
        if (isSingleValuePrim) {
            bool hasPrimCall = false;
            for (bytes m = 0u; m < (*f).methodCount; m++) {
                readonly VexMethod *meth = &(*f).methods[m];
                if (VexStr_equalsC((*meth).name, "call") &&
                    (*meth).isPrimitive && (*meth).isIntrinsic && (*meth).isPrivate &&
                    (*meth).hasSelf && (*meth).paramCount == 1u) {
                    hasPrimCall = true;
                    break;
                }
            }
            if (!hasPrimCall) {
                fprintf(stderr, "%s: primitive error [PRIMITIVE]: single-value #primitive class '%.*s' must declare '#primitive #intrinsic private T call(self);'\n",
                        (*f).filename,
                        (i32) (*f).className.len, (*f).className.data);
                ok = false;
            }
        }
    }

    VexOverseer_computeReachability(ov);
    (*ov).hadError = !ok;
    return ok;
}
