#ifndef VEX_DOCTOR_H
#define VEX_DOCTOR_H

#include "vex_overseer.h"

/**
 * Control-flow graph edge classification used by Doctor.
 */
typedef enum VexEdgeKind {
    VEX_EDGE_FALLTHROUGH = 0,
    VEX_EDGE_CONTINUE,
    VEX_EDGE_LOOP_BREAK,
    VEX_EDGE_SWITCH_BREAK,
    VEX_EDGE_RETURN_CRASH
} VexEdgeKind;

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
 * Directed edge in a per-method control-flow graph.
 */
typedef struct VexCfgEdge {
    u32         targetBlock;
    VexEdgeKind kind;
} VexCfgEdge;

/**
 * Basic block in a per-method control-flow graph.
 */
typedef struct VexCfgBlock {
    u32               id;
    VexStmt *readonly *stmts;
    bytes             stmtCount;
    bytes             stmtCap;
    VexCfgEdge       *edges;
    bytes             edgeCount;
    bytes             edgeCap;
    readonly VexExpr *branchCond;
    readonly VexExpr *stepExpr;
    u32               trueTarget;
    u32               falseTarget;
    bool              hasBranchCond;
    bool              terminated;
} VexCfgBlock;

/**
 * Per-method control-flow graph owned by the compiler arena.
 */
typedef struct VexCfg {
    VexCfgBlock *blocks;
    bytes        blockCount;
    bytes        blockCap;
    u32          entryBlock;
    u32          exitBlock;
} VexCfg;

/**
 * Runs Doctor CFG-based lifetime, may-alias, self.field, and nullability checks
 * across all non-abstract, non-intrinsic methods using Overseer metadata.
 * @param ov populated Overseer state
 * @return true when all Doctor safety checks pass with zero errors
 */
bool vex_doctor_check(readonly VexOverseer *ov);

#endif
