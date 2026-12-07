#ifndef VEX_CHECK_H
#define VEX_CHECK_H

#include "vex_ast.h"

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
    bool         isSlice;
    VexLiveState state;
    bool         isFinal;
    bool         isAtomic;
    bool         isNullKnown;
    bool         isNotNull;
    u32          liveGroupId;
    u32          declLine;
    u32          deconLine;
} VexLocalVar;

/**
 * Lexical scope stack used by the compile-time lifetime, qualifier, and control-flow checker.
 */
typedef struct VexScope {
    VexCompilerArena  *arena;
    readonly VexFile  *files;
    bytes              fileCount;
    readonly VexFile  *currentFile;
    readonly VexMethod *currentMethod;
    bool               inHotcode;
    VexLocalVar       *vars;
    bytes              count;
    bytes              cap;
    string             filename;
    u32                loopDepth;
    u32                nextGroupId;
    bool               hadError;
} VexScope;

bool vex_check_program(VexCompilerArena *arena, readonly VexFile *files, bytes fileCount);

#endif
