#ifndef VEX_OVERSEER_H
#define VEX_OVERSEER_H

#include "vex_ast.h"

/**
 * Resolved static type metadata for an AST expression or declaration.
 */
typedef struct VexResolvedType {
    VexStr name;
    bool   isSlice;
    bool   isKnown;
    bool   isLValue;
} VexResolvedType;

/**
 * Per-expression metadata entry populated by the Overseer pass.
 */
typedef struct VexExprMeta {
    readonly VexExpr   *expr;
    VexResolvedType     type;
    readonly VexFile   *ownerClass;
    readonly VexMethod *calleeMethod;
    readonly VexField  *resolvedField;
    bool                hasConstInt;
    i64                 constInt;
    bool                hasConstBool;
    bool                constBool;
} VexExprMeta;

/**
 * Whole-program metadata, symbol ownership, and reachability state produced by Overseer.
 */
typedef struct VexOverseer {
    VexCompilerArena *arena;
    readonly VexFile *files;
    bytes             fileCount;
    VexExprMeta      *exprMeta;
    bytes             exprMetaCount;
    bytes             exprMetaCap;
    bool            **liveMethods;
    bool              isLib;
    bool              hadError;
} VexOverseer;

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
                      readonly VexFile *files, bytes fileCount, bool isLib);

/**
 * Finds a class AST unit by exact class name.
 * @param ov   populated overseer state
 * @param name class name to look up
 * @return matching VexFile pointer or nullptr
 */
readonly VexFile *vex_overseer_find_class(readonly VexOverseer *ov, VexStr name);

/**
 * Finds an enum declaration by exact enum/class name.
 * @param ov   populated overseer state
 * @param name enum name to look up
 * @return matching VexEnumDecl pointer or nullptr
 */
readonly VexEnumDecl *vex_overseer_find_enum(readonly VexOverseer *ov, VexStr name);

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
                                           readonly VexFile **outOwner);

/**
 * Finds a non-constructor method on a single class.
 * @param cls  class to search
 * @param name method name
 * @return matching VexMethod pointer or nullptr
 */
readonly VexMethod *vex_overseer_find_method(readonly VexFile *cls, VexStr name);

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
                                                       readonly VexFile **outOwner);

/**
 * Finds a module-level variable declared inside a class outside struct {}.
 * @param cls  class to search
 * @param name module variable name
 * @return matching VexModuleVar pointer or nullptr
 */
readonly VexModuleVar *vex_overseer_find_mod_var(readonly VexFile *cls, VexStr name);

/**
 * Checks whether subName equals or inherits from baseName.
 * @param ov       populated overseer state
 * @param subName  candidate subclass name
 * @param baseName candidate base class name
 * @return true when subName is a subclass of baseName
 */
bool vex_overseer_is_subclass_of(readonly VexOverseer *ov, VexStr subName, VexStr baseName);

/**
 * Records resolved metadata for an expression node.
 * @param ov   overseer state
 * @param meta metadata entry to store
 */
fn vex_overseer_record_expr(VexOverseer *ov, VexExprMeta meta);

/**
 * Looks up previously recorded metadata for an AST expression pointer.
 * @param ov   populated overseer state
 * @param expr AST expression pointer
 * @return matching VexExprMeta pointer or nullptr
 */
readonly VexExprMeta *vex_overseer_lookup_expr(readonly VexOverseer *ov, readonly VexExpr *expr);

/**
 * Returns whether a method is reachable from program entrypoints.
 * @param ov      populated overseer state
 * @param fileIdx index into (*ov).files
 * @param methIdx index into (*ov).files[fileIdx].methods
 * @return true if the method is live
 */
bool vex_overseer_is_method_live(readonly VexOverseer *ov, bytes fileIdx, bytes methIdx);

#endif
