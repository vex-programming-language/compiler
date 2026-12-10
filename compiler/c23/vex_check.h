#ifndef VEX_CHECK_H
#define VEX_CHECK_H

#include "vex_overseer.h"

/**
 * Compile-time liveness state for a local variable binding.
 */
typedef enum VexLiveState {
    VEX_LIVE_ALIVE = 0,
    VEX_LIVE_DECONSTRUCTED = 1
} VexLiveState;

/**
 * Tracked local binding inside a method lifetime scope.
 */
typedef struct VexLocalVar {
    VexStr       name;
    VexStr       typeName;
    const VexStr *genericArgs;
    bytes        genericArgCount;
    bool         isSlice;
    VexLiveState state;
    bool         isFinal;
    bool         isAtomic;
    bool         isNullKnown;
    bool         isNotNull;
    bool         isHandle;
    bool         isFnVar;
    bool         fnVariadic;
    bool         isParam;
    bool         wasRead;
    VexStr       fnReturnType;
    VexStr      *fnParamTypes;
    bool        *fnParamSlices;
    bytes        fnParamCount;
    u32          liveGroupId;
    u32          scopeDepth;
    u32          declLine;
    u32          deconLine;
} VexLocalVar;

/**
 * Lexical scope stack used by the compile-time lifetime, qualifier, and control-flow checker.
 */
typedef struct VexScope {
    readonly VexOverseer     *overseer;
    readonly struct VexScope *outerScope;
    VexCompilerArena         *arena;
    readonly VexFile     *files;
    bytes                 fileCount;
    readonly VexFile     *currentFile;
    readonly VexMethod    *currentMethod;
    bool                  inHotcode;
    bool                  inDiscrete;
    bool                  inCallCallee;
    VexLocalVar          *vars;
    bytes                 count;
    bytes                 cap;
    string                filename;
    u32                   loopDepth;
    u32                   switchDepth;
    u32                   scopeDepth;
    u32                   nextGroupId;
    VexStr               *deconSelfFields;
    u32                  *deconSelfLines;
    bytes                 deconSelfCount;
    bool                  hadError;
} VexScope;

fn vex_check_set_strict(bool strict);

bool vex_check_program(readonly VexOverseer *ov, VexCompilerArena *arena,
                       readonly VexFile *files, bytes fileCount);

#endif
