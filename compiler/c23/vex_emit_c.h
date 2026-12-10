#ifndef VEX_EMIT_C_H
#define VEX_EMIT_C_H

#include "vex_overseer.h"

/**
 * Local variable type entry tracked during C23 emission.
 */
typedef struct VexEmitLocal {
    VexStr  name;
    VexStr  typeName;
    VexStr  mangledType;
    VexStr  arrayLen;
    bool    isSlice;
    bool    isAtomic;
    bool    isFnVar;
    bool    fnVariadic;
    VexStr  fnVarParam0;
} VexEmitLocal;

/**
 * Concrete monomorphized instantiation of a generic class (e.g. Reactive<u32>).
 */
typedef struct VexGenericInst {
    VexStr  className;
    VexStr *typeArgs;
    bytes   typeArgCount;
    VexStr  mangledName;
} VexGenericInst;

/**
 * Per-file C23 code emitter state.
 */
typedef struct VexEmitCtx {
    readonly VexOverseer *overseer;
    VexCompilerArena     *arena;
    readonly VexFile     *files;
    bytes                 fileCount;
    readonly VexFile     *cur;
    FILE                 *out;
    VexEmitLocal         *locals;
    bytes                 localCount;
    bytes                 localCap;
    const VexGenericInst *insts;
    bytes                 instCount;
    const VexStr         *substParams;
    const VexStr         *substArgs;
    bytes                 substCount;
    bytes                 substArgCount;
    VexStr                activePackParamName;
    bytes                 activePackStartIdx;
    VexStr                activeMangledClass;
    VexStr                activeReturnType;
    bool                  activeReturnIsSlice;
    u32                   ctxDepth;
    u32                   ctxIds[32];
    u32                   loopCtxDepths[32];
    u32                   loopDepth;
    u32                   nextCtxId;
    bool                  inConstruct;
    bool                  inConstInit;
    bool                  isDebug;
    bool                  hadError;
} VexEmitCtx;

bool vex_emit_c_program(readonly VexOverseer *ov, VexCompilerArena *arena,
                        readonly VexFile *files, bytes fileCount,
                        string outDir, bool isDebug, bool isLib);

#endif
