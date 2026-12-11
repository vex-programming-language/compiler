#ifndef VEX_DOCTOR_H
#define VEX_DOCTOR_H

#include "mir/mir.h"

/**
 * Four-state handle liveness lattice matching VexDoctor/Lattice.lean.
 */
typedef enum VexLiveness {
    VEX_LIVENESS_UNINIT = 0,
    VEX_LIVENESS_ALIVE = 1,
    VEX_LIVENESS_DECONSTRUCTED = 2,
    VEX_LIVENESS_MAYBE_DEAD = 3
} VexLiveness;

/**
 * Three-state nullability lattice for #notnull and null-handle checks.
 */
typedef enum VexNullState {
    VEX_NULL_NON_NULL = 0,
    VEX_NULL_MAYBE_NULL = 1,
    VEX_NULL_DEFINITELY_NULL = 2
} VexNullState;

/**
 * Closed integer interval [lo, hi] used by Doctor's abstract interpreter.
 */
typedef struct VexInterval {
    bool hasRange;
    i64  lo;
    i64  hi;
} VexInterval;

/**
 * Runs Doctor CFG-based lifetime, may-alias, self.field, nullability, and
 * proof-obligation checks across all non-abstract, non-intrinsic methods using
 * Overseer metadata, populating outMir with per-check proof verdicts.
 * @param ov     populated Overseer state
 * @param outMir optional MIR program to receive per-check proof verdicts
 * @return true when all Doctor safety and proof checks pass with zero errors
 */
bool vex_doctor_check(readonly VexOverseer *ov, VexMirProgram *outMir);


typedef struct VexDocLoopCtx {
    u32  continueTarget;
    u32  breakTarget;
    bool isSwitch;
} VexDocLoopCtx;

typedef struct VexDocCfgBuilder {
    VexCompilerArena *arena;
    VexCfg            cfg;
    VexDocLoopCtx     targets[64];
    bytes             targetDepth;
} VexDocCfgBuilder;

#define VEX_DOC_MAX_RELS 32u
typedef enum VexRelKind {
    VEX_REL_LT_LEN = 0,
    VEX_REL_LE_LEN = 1,
    VEX_REL_LT_SLOT = 2,
    VEX_REL_LE_SLOT = 3,
    VEX_REL_EQ_LEN = 4
} VexRelKind;

typedef struct VexRelFact {
    u16        lhsSlot;
    u16        rhsSlot;
    i64        offset;
    VexRelKind kind;
} VexRelFact;

typedef struct VexDocSlot {
    VexStr name;
    VexStr typeName;
    bool   isSlice;
    bool   isString;
    bool   isFloat;
    bool   isSelfField;
    bool   isHandle;
    bool   isNotNull;
    bool   isFnVar;
    bool   isInt;
    bool   isUnsigned;
    bool   isLocalArray;
    bool   isMaybe;
    bool   isSync;
    bool   isOwnedAlloc;
    bool   isCloseable;
    bool   isParam;
    u32    declLine;
    u32    declCol;
    i64    typeLo;
    i64    typeHi;
} VexDocSlot;

typedef enum VexCloseState {
    VEX_CLOSE_UNINIT = 0,
    VEX_CLOSE_OPEN = 1,
    VEX_CLOSE_CLOSED = 2,
    VEX_CLOSE_MAYBE_CLOSED = 3
} VexCloseState;

typedef struct VexDocState {
    VexLiveness   *live;
    VexNullState  *nullSt;
    VexCloseState *closeSt;
    u32           *closeLine;
    u64           *aliasMask;
    u64           *borrowMask;
    u32           *deconLine;
    u8            *unreadStore;
    u8            *escaped;
    VexInterval   *ival;
    VexInterval   *sliceLen;
    u64            nonZeroMask;
    VexRelFact     rels[VEX_DOC_MAX_RELS];
    u32            relCount;
    bool           reachable;
} VexDocState;

typedef struct VexDocMethodCtx {
    readonly VexOverseer *ov;
    VexCompilerArena     *arena;
    readonly VexFile     *file;
    readonly VexMethod   *method;
    VexMirProgram        *mir;
    VexMirMethod         *mirMethod;
    VexDocSlot           *slots;
    bytes                 slotCount;
    bytes                 slotCap;
    u64                   leakedWarnedMask;
    u64                   unclosedErrMask;
    u32                   curBlockId;
    bool                  isAssert;
    bool                  hadError;
} VexDocMethodCtx;

typedef struct VexDocDiscreteVar {
    VexStr name;
    VexStr typeName;
    bool   isFnVar;
} VexDocDiscreteVar;

typedef struct VexDocDiscreteCtx {
    readonly VexOverseer *ov;
    readonly VexFile     *file;
    readonly VexMethod   *method;
    bool                  inDiscrete;
    bool                  hadError;
    VexDocDiscreteVar     vars[256];
    bytes                 varCount;
} VexDocDiscreteCtx;



fn VexDoctor_addRel(VexDocState *st, u16 lhs, u16 rhs, i64 offset, VexRelKind kind);
bytes VexDoctor_addSlot(VexDocMethodCtx *mc, VexStr name, VexStr typeName,
                               bool isSlice, bool isSelfField, bool isNotNull, bool isFnVar);
u64 VexDoctor_bitFor(bytes slotIdx);
VexCfg VexDoctor_buildCfg(VexCompilerArena *arena, VexStmt *readonly *stmts, bytes count);
fn VexDoctor_checkExprUse(VexDocMethodCtx *mc, readonly VexDocState *st,
                                 readonly VexExpr *e, bool emitDiag);
fn VexDoctor_checkLeaksAtExit(VexDocMethodCtx *mc, readonly VexDocState *st);
fn VexDoctor_collectSlotsStmts(VexDocMethodCtx *mc, VexStmt *readonly *stmts, bytes count);
fn VexDoctor_copyState(VexDocState *dst, readonly VexDocState *src, bytes slotCount);
bool VexDoctor_evalExprNonZero(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                      readonly VexExpr *e);
VexInterval VexDoctor_evalInterval(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *e);
bool VexDoctor_extractLinear(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e, bytes *outSlot, i64 *outOffset);
bytes VexDoctor_findSlot(readonly VexDocMethodCtx *mc, VexStr name, bool isSelfField);
bool VexDoctor_hasRelLeLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset);
bool VexDoctor_hasRelLeSlot(readonly VexDocState *st, bytes lhsIdx, bytes rhsIdx, i64 offset);
bool VexDoctor_hasRelLtLen(readonly VexDocState *st, bytes lhsIdx, bytes arrIdx, i64 offset);
fn VexDoctor_initState(VexCompilerArena *arena, VexDocState *st, bytes slotCount);
u32 VexDoctor_intExprBitWidth(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
VexInterval VexDoctor_intervalExact(i64 v);
VexInterval VexDoctor_intervalRange(i64 lo, i64 hi);
VexInterval VexDoctor_intervalUnknown(void);
fn VexDoctor_invalidateSlot(VexDocState *st, bytes slotIdx);
bool VexDoctor_isFloatOrVecExpr(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
VexCloseState VexDoctor_joinClose(VexCloseState a, VexCloseState b);
VexLiveness VexDoctor_joinLiveness(VexLiveness a, VexLiveness b);
VexNullState VexDoctor_joinNull(VexNullState a, VexNullState b);
fn VexDoctor_refineNullBranch(readonly VexDocMethodCtx *mc, VexDocState *st,
                                     readonly VexExpr *cond, bool isTrueBranch);
bytes VexDoctor_resolveLenTarget(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
bytes VexDoctor_resolveSliceSlot(readonly VexDocMethodCtx *mc, readonly VexExpr *e);
bytes VexDoctor_strLitByteLen(VexStr raw);
fn VexDoctor_transferStmt(VexDocMethodCtx *mc, VexDocState *st,
                                 readonly VexStmt *s, bool emitDiag);

#endif
