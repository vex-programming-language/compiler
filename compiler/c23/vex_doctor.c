#include "vex_doctor.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

typedef struct VexDocSlot {
    VexStr name;
    VexStr typeName;
    bool   isSlice;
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
    bool   isParam;
    u32    declLine;
    u32    declCol;
    i64    typeLo;
    i64    typeHi;
} VexDocSlot;

typedef struct VexDocState {
    VexLiveness  *live;
    VexNullState *nullSt;
    u64          *aliasMask;
    u64          *borrowMask;
    u32          *deconLine;
    u8           *unreadStore;
    u8           *escaped;
    VexInterval  *ival;
    VexInterval  *sliceLen;
    bool          reachable;
} VexDocState;

typedef struct VexDocMethodCtx {
    readonly VexOverseer *ov;
    VexCompilerArena     *arena;
    readonly VexFile     *file;
    readonly VexMethod   *method;
    VexDocSlot           *slots;
    bytes                 slotCount;
    bytes                 slotCap;
    u64                   leakedWarnedMask;
    bool                  hadError;
} VexDocMethodCtx;

static VexLiveness VexDoctor_joinLiveness(VexLiveness a, VexLiveness b)
{
    if (a == VEX_LIVENESS_UNINIT) {
        return b;
    }
    if (b == VEX_LIVENESS_UNINIT) {
        return a;
    }
    if (a == VEX_LIVENESS_ALIVE && b == VEX_LIVENESS_ALIVE) {
        return VEX_LIVENESS_ALIVE;
    }
    if (a == VEX_LIVENESS_DECONSTRUCTED && b == VEX_LIVENESS_DECONSTRUCTED) {
        return VEX_LIVENESS_DECONSTRUCTED;
    }
    return VEX_LIVENESS_MAYBE_DEAD;
}

static VexNullState VexDoctor_joinNull(VexNullState a, VexNullState b)
{
    if (a == VEX_NULL_NON_NULL && b == VEX_NULL_NON_NULL) {
        return VEX_NULL_NON_NULL;
    }
    if (a == VEX_NULL_DEFINITELY_NULL && b == VEX_NULL_DEFINITELY_NULL) {
        return VEX_NULL_DEFINITELY_NULL;
    }
    return VEX_NULL_MAYBE_NULL;
}

static bool VexDoctor_isClassHandleType(readonly VexOverseer *ov, VexStr typeName, bool isSlice)
{
    if (isSlice) {
        return true;
    }
    if (typeName.len == 0u ||
        VexStr_equalsC(typeName, "string") ||
        VexStr_equalsC(typeName, "Class") ||
        VexStr_equalsC(typeName, "fn")) {
        return false;
    }
    readonly VexFile *cls = vex_overseer_find_class(ov, typeName);
    if (!cls || (*cls).isPrimitive) {
        return false;
    }
    return (*cls).hasStruct || (*cls).isAbstract;
}

static u32 VexDoctor_newBlock(VexDocCfgBuilder *b)
{
    if ((*b).cfg.blockCount >= (*b).cfg.blockCap) {
        bytes nextCap = (*b).cfg.blockCap == 0u ? 16u : (*b).cfg.blockCap * 2u;
        VexCfgBlock *nb = (VexCfgBlock*) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexCfgBlock));
        if ((*b).cfg.blockCount > 0u) {
            memcpy(nb, (*b).cfg.blocks, (*b).cfg.blockCount * sizeof(VexCfgBlock));
        }
        (*b).cfg.blocks = nb;
        (*b).cfg.blockCap = nextCap;
    }
    u32 id = (u32) (*b).cfg.blockCount;
    VexCfgBlock *blk = &(*b).cfg.blocks[id];
    memset(blk, 0, sizeof(VexCfgBlock));
    (*blk).id = id;
    (*b).cfg.blockCount = (*b).cfg.blockCount + 1u;
    return id;
}

static fn VexDoctor_addStmt(VexDocCfgBuilder *b, u32 blockId, readonly VexStmt *s)
{
    VexCfgBlock *blk = &(*b).cfg.blocks[blockId];
    if ((*blk).terminated) {
        return;
    }
    if ((*blk).stmtCount >= (*blk).stmtCap) {
        bytes nextCap = (*blk).stmtCap == 0u ? 8u : (*blk).stmtCap * 2u;
        VexStmt *readonly *ns = (VexStmt *readonly *) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexStmt*));
        if ((*blk).stmtCount > 0u) {
            memcpy((any) ns, (readonly any) (*blk).stmts, (*blk).stmtCount * sizeof(VexStmt*));
        }
        (*blk).stmts = ns;
        (*blk).stmtCap = nextCap;
    }
    ((readonly VexStmt **) (*blk).stmts)[(*blk).stmtCount] = s;
    (*blk).stmtCount = (*blk).stmtCount + 1u;
}

static fn VexDoctor_addEdge(VexDocCfgBuilder *b, u32 fromId, u32 toId, VexEdgeKind kind)
{
    VexCfgBlock *blk = &(*b).cfg.blocks[fromId];
    for (bytes i = 0u; i < (*blk).edgeCount; i++) {
        if ((*blk).edges[i].targetBlock == toId && (*blk).edges[i].kind == kind) {
            return;
        }
    }
    if ((*blk).edgeCount >= (*blk).edgeCap) {
        bytes nextCap = (*blk).edgeCap == 0u ? 4u : (*blk).edgeCap * 2u;
        VexCfgEdge *ne = (VexCfgEdge*) VexCompilerArena_alloc(
            (*b).arena, nextCap * sizeof(VexCfgEdge));
        if ((*blk).edgeCount > 0u) {
            memcpy(ne, (*blk).edges, (*blk).edgeCount * sizeof(VexCfgEdge));
        }
        (*blk).edges = ne;
        (*blk).edgeCap = nextCap;
    }
    (*blk).edges[(*blk).edgeCount].targetBlock = toId;
    (*blk).edges[(*blk).edgeCount].kind = kind;
    (*blk).edgeCount = (*blk).edgeCount + 1u;
}

static fn VexDoctor_pushTarget(VexDocCfgBuilder *b, u32 contTarget, u32 brkTarget, bool isSwitch)
{
    if ((*b).targetDepth < 64u) {
        (*b).targets[(*b).targetDepth].continueTarget = contTarget;
        (*b).targets[(*b).targetDepth].breakTarget = brkTarget;
        (*b).targets[(*b).targetDepth].isSwitch = isSwitch;
        (*b).targetDepth = (*b).targetDepth + 1u;
    }
}

static fn VexDoctor_popTarget(VexDocCfgBuilder *b)
{
    if ((*b).targetDepth > 0u) {
        (*b).targetDepth = (*b).targetDepth - 1u;
    }
}

static bool VexDoctor_isSystemCrashExpr(readonly VexExpr *e)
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

static u32 VexDoctor_buildStmts(VexDocCfgBuilder *b, u32 curBlock,
                                VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s || (*b).cfg.blocks[curBlock].terminated) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_IF: {
                u32 thenBlk = VexDoctor_newBlock(b);
                u32 elseBlk = (*s).as.ifStmt.elseCount > 0u ? VexDoctor_newBlock(b) : 0u;
                u32 mergeBlk = VexDoctor_newBlock(b);
                u32 falseTarget = (*s).as.ifStmt.elseCount > 0u ? elseBlk : mergeBlk;

                (*b).cfg.blocks[curBlock].branchCond = (*s).as.ifStmt.cond;
                (*b).cfg.blocks[curBlock].trueTarget = thenBlk;
                (*b).cfg.blocks[curBlock].falseTarget = falseTarget;
                (*b).cfg.blocks[curBlock].hasBranchCond = true;

                VexDoctor_addEdge(b, curBlock, thenBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, curBlock, falseTarget, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                u32 thenEnd = VexDoctor_buildStmts(b, thenBlk,
                                                   (*s).as.ifStmt.thenStmts,
                                                   (*s).as.ifStmt.thenCount);
                if (!(*b).cfg.blocks[thenEnd].terminated) {
                    VexDoctor_addEdge(b, thenEnd, mergeBlk, VEX_EDGE_FALLTHROUGH);
                }

                if ((*s).as.ifStmt.elseCount > 0u) {
                    u32 elseEnd = VexDoctor_buildStmts(b, elseBlk,
                                                       (*s).as.ifStmt.elseStmts,
                                                       (*s).as.ifStmt.elseCount);
                    if (!(*b).cfg.blocks[elseEnd].terminated) {
                        VexDoctor_addEdge(b, elseEnd, mergeBlk, VEX_EDGE_FALLTHROUGH);
                    }
                }
                curBlock = mergeBlk;
                break;
            }

            case VEX_STMT_WHILE: {
                u32 hdrBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, hdrBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                (*b).cfg.blocks[hdrBlk].branchCond = (*s).as.whileStmt.cond;
                (*b).cfg.blocks[hdrBlk].trueTarget = bodyBlk;
                (*b).cfg.blocks[hdrBlk].falseTarget = exitBlk;
                (*b).cfg.blocks[hdrBlk].hasBranchCond = true;
                VexDoctor_addEdge(b, hdrBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, hdrBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[hdrBlk].terminated = true;

                VexDoctor_pushTarget(b, hdrBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.whileStmt.body,
                                                   (*s).as.whileStmt.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, hdrBlk, VEX_EDGE_CONTINUE);
                }
                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_FOR_C: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 condBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 stepBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, condBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                if ((*s).as.forC.cond) {
                    (*b).cfg.blocks[condBlk].branchCond = (*s).as.forC.cond;
                    (*b).cfg.blocks[condBlk].trueTarget = bodyBlk;
                    (*b).cfg.blocks[condBlk].falseTarget = exitBlk;
                    (*b).cfg.blocks[condBlk].hasBranchCond = true;
                }
                VexDoctor_addEdge(b, condBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, condBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[condBlk].terminated = true;

                VexDoctor_pushTarget(b, stepBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.forC.body,
                                                   (*s).as.forC.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, stepBlk, VEX_EDGE_FALLTHROUGH);
                }

                if ((*s).as.forC.stepStmt) {
                    VexDoctor_addStmt(b, stepBlk, (*s).as.forC.stepStmt);
                } else if ((*s).as.forC.step) {
                    (*b).cfg.blocks[stepBlk].stepExpr = (*s).as.forC.step;
                }
                VexDoctor_addEdge(b, stepBlk, condBlk, VEX_EDGE_CONTINUE);
                (*b).cfg.blocks[stepBlk].terminated = true;

                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_FOR_IN: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 hdrBlk = VexDoctor_newBlock(b);
                u32 bodyBlk = VexDoctor_newBlock(b);
                u32 exitBlk = VexDoctor_newBlock(b);

                VexDoctor_addEdge(b, curBlock, hdrBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[curBlock].terminated = true;

                VexDoctor_addEdge(b, hdrBlk, bodyBlk, VEX_EDGE_FALLTHROUGH);
                VexDoctor_addEdge(b, hdrBlk, exitBlk, VEX_EDGE_FALLTHROUGH);
                (*b).cfg.blocks[hdrBlk].terminated = true;

                VexDoctor_pushTarget(b, hdrBlk, exitBlk, false);
                u32 bodyEnd = VexDoctor_buildStmts(b, bodyBlk,
                                                   (*s).as.forIn.body,
                                                   (*s).as.forIn.bodyCount);
                VexDoctor_popTarget(b);
                if (!(*b).cfg.blocks[bodyEnd].terminated) {
                    VexDoctor_addEdge(b, bodyEnd, hdrBlk, VEX_EDGE_CONTINUE);
                }
                curBlock = exitBlk;
                break;
            }

            case VEX_STMT_SWITCH: {
                VexDoctor_addStmt(b, curBlock, s);
                u32 mergeBlk = VexDoctor_newBlock(b);
                bool hasDefault = false;

                u32 outerCont = 0u;
                for (bytes t = (*b).targetDepth; t > 0u; t--) {
                    if (!(*b).targets[t - 1u].isSwitch) {
                        outerCont = (*b).targets[t - 1u].continueTarget;
                        break;
                    }
                }

                VexDoctor_pushTarget(b, outerCont, mergeBlk, true);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    if ((*s).as.switchStmt.cases[c].isDefault) {
                        hasDefault = true;
                    }
                    u32 caseBlk = VexDoctor_newBlock(b);
                    VexDoctor_addEdge(b, curBlock, caseBlk, VEX_EDGE_FALLTHROUGH);
                    u32 caseEnd = VexDoctor_buildStmts(b, caseBlk,
                                                       (*s).as.switchStmt.cases[c].body,
                                                       (*s).as.switchStmt.cases[c].bodyCount);
                    if (!(*b).cfg.blocks[caseEnd].terminated) {
                        VexDoctor_addEdge(b, caseEnd, mergeBlk, VEX_EDGE_SWITCH_BREAK);
                    }
                }
                VexDoctor_popTarget(b);

                if (!hasDefault) {
                    VexDoctor_addEdge(b, curBlock, mergeBlk, VEX_EDGE_FALLTHROUGH);
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                curBlock = mergeBlk;
                break;
            }

            case VEX_STMT_BREAK: {
                if ((*b).targetDepth > 0u) {
                    VexDocLoopCtx top = (*b).targets[(*b).targetDepth - 1u];
                    VexEdgeKind ek = top.isSwitch ? VEX_EDGE_SWITCH_BREAK : VEX_EDGE_LOOP_BREAK;
                    VexDoctor_addEdge(b, curBlock, top.breakTarget, ek);
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_CONTINUE: {
                for (bytes t = (*b).targetDepth; t > 0u; t--) {
                    if (!(*b).targets[t - 1u].isSwitch) {
                        VexDoctor_addEdge(b, curBlock, (*b).targets[t - 1u].continueTarget, VEX_EDGE_CONTINUE);
                        break;
                    }
                }
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_RETURN: {
                VexDoctor_addStmt(b, curBlock, s);
                VexDoctor_addEdge(b, curBlock, (*b).cfg.exitBlock, VEX_EDGE_RETURN_CRASH);
                (*b).cfg.blocks[curBlock].terminated = true;
                break;
            }

            case VEX_STMT_EXPR: {
                VexDoctor_addStmt(b, curBlock, s);
                if (VexDoctor_isSystemCrashExpr((*s).as.exprStmt.expr)) {
                    VexDoctor_addEdge(b, curBlock, (*b).cfg.exitBlock, VEX_EDGE_RETURN_CRASH);
                    (*b).cfg.blocks[curBlock].terminated = true;
                }
                break;
            }

            default:
                VexDoctor_addStmt(b, curBlock, s);
                break;
        }
    }
    return curBlock;
}

static VexCfg VexDoctor_buildCfg(VexCompilerArena *arena, VexStmt *readonly *stmts, bytes count)
{
    VexDocCfgBuilder b;
    memset(&b, 0, sizeof(VexDocCfgBuilder));
    b.arena = arena;
    b.cfg.entryBlock = VexDoctor_newBlock(&b);
    b.cfg.exitBlock = VexDoctor_newBlock(&b);
    b.cfg.blocks[b.cfg.exitBlock].terminated = true;

    u32 endBlk = VexDoctor_buildStmts(&b, b.cfg.entryBlock, stmts, count);
    if (!b.cfg.blocks[endBlk].terminated) {
        VexDoctor_addEdge(&b, endBlk, b.cfg.exitBlock, VEX_EDGE_FALLTHROUGH);
    }
    return b.cfg;
}

static bytes VexDoctor_findSlot(readonly VexDocMethodCtx *mc, VexStr name, bool isSelfField)
{
    for (bytes i = 0u; i < (*mc).slotCount; i++) {
        if ((*mc).slots[i].isSelfField == isSelfField && VexStr_equals((*mc).slots[i].name, name)) {
            return i;
        }
    }
    return (bytes) -1;
}

static bytes VexDoctor_addSlot(VexDocMethodCtx *mc, VexStr name, VexStr typeName,
                               bool isSlice, bool isSelfField, bool isNotNull, bool isFnVar)
{
    bytes existing = VexDoctor_findSlot(mc, name, isSelfField);
    if (existing != (bytes) -1) {
        return existing;
    }
    if ((*mc).slotCount >= (*mc).slotCap) {
        bytes nextCap = (*mc).slotCap == 0u ? 16u : (*mc).slotCap * 2u;
        VexDocSlot *ns = (VexDocSlot*) VexCompilerArena_alloc((*mc).arena, nextCap * sizeof(VexDocSlot));
        if ((*mc).slotCount > 0u) {
            memcpy(ns, (*mc).slots, (*mc).slotCount * sizeof(VexDocSlot));
        }
        (*mc).slots = ns;
        (*mc).slotCap = nextCap;
    }
    bytes idx = (*mc).slotCount;
    VexDocSlot *sl = &(*mc).slots[idx];
    memset(sl, 0, sizeof(VexDocSlot));
    (*sl).name = name;
    (*sl).typeName = typeName;
    (*sl).isSlice = isSlice;
    (*sl).isSelfField = isSelfField;
    (*sl).isHandle = VexDoctor_isClassHandleType((*mc).ov, typeName, isSlice);
    (*sl).isNotNull = isNotNull;
    (*sl).isFnVar = isFnVar;
    (*sl).isLocalArray = !isSlice && !isSelfField &&
                         (VexStr_equalsC(typeName, "array") || VexStr_equalsC(typeName, "Array"));
    (*sl).isMaybe = !isSlice &&
                    (VexStr_equalsC(typeName, "maybe") || VexStr_equalsC(typeName, "Maybe"));
    (*sl).isSync = !isSlice &&
                   (VexStr_equalsC(typeName, "sync") || VexStr_equalsC(typeName, "Sync"));
    (*sl).isOwnedAlloc = !isSlice && !isSelfField &&
                         ((*sl).isLocalArray ||
                          VexStr_equalsC(typeName, "virtual") ||
                          VexStr_equalsC(typeName, "Virtual"));
    if (!isSlice) {
        if (VexStr_equalsC(typeName, "i8")) {
            (*sl).isInt = true; (*sl).typeLo = -128LL; (*sl).typeHi = 127LL;
        } else if (VexStr_equalsC(typeName, "i16")) {
            (*sl).isInt = true; (*sl).typeLo = -32768LL; (*sl).typeHi = 32767LL;
        } else if (VexStr_equalsC(typeName, "i32")) {
            (*sl).isInt = true; (*sl).typeLo = -2147483648LL; (*sl).typeHi = 2147483647LL;
        } else if (VexStr_equalsC(typeName, "i64")) {
            (*sl).isInt = true; (*sl).typeLo = LLONG_MIN; (*sl).typeHi = LLONG_MAX;
        } else if (VexStr_equalsC(typeName, "u8")) {
            (*sl).isInt = true; (*sl).isUnsigned = true; (*sl).typeLo = 0LL; (*sl).typeHi = 255LL;
        } else if (VexStr_equalsC(typeName, "u16")) {
            (*sl).isInt = true; (*sl).isUnsigned = true; (*sl).typeLo = 0LL; (*sl).typeHi = 65535LL;
        } else if (VexStr_equalsC(typeName, "u32")) {
            (*sl).isInt = true; (*sl).isUnsigned = true; (*sl).typeLo = 0LL; (*sl).typeHi = 4294967295LL;
        } else if (VexStr_equalsC(typeName, "u64") || VexStr_equalsC(typeName, "bytes")) {
            (*sl).isInt = true; (*sl).isUnsigned = true; (*sl).typeLo = 0LL; (*sl).typeHi = LLONG_MAX;
        }
    }
    (*mc).slotCount = (*mc).slotCount + 1u;
    return idx;
}

static fn VexDoctor_collectSlotsExpr(VexDocMethodCtx *mc, readonly VexExpr *e)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_MEMBER:
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF && (*mc).file) {
                readonly VexField *fld = vex_overseer_find_field(
                    (*mc).ov, (*mc).file, (*e).as.member.field, nullptr);
                if (fld) {
                    VexDoctor_addSlot(mc, (*fld).name, (*fld).typeName,
                                      (*fld).isSlice, true, false, false);
                }
            }
            VexDoctor_collectSlotsExpr(mc, (*e).as.member.object);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_collectSlotsExpr(mc, (*e).as.binary.left);
            VexDoctor_collectSlotsExpr(mc, (*e).as.binary.right);
            break;
        case VEX_EXPR_UNARY:
        case VEX_EXPR_CAST:
            VexDoctor_collectSlotsExpr(mc, (*e).kind == VEX_EXPR_UNARY
                                           ? (*e).as.unary.operand
                                           : (*e).as.cast.operand);
            break;
        case VEX_EXPR_CALL:
            VexDoctor_collectSlotsExpr(mc, (*e).as.call.callee);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_collectSlotsExpr(mc, (*e).as.call.args[i]);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_collectSlotsExpr(mc, (*e).as.index.object);
            VexDoctor_collectSlotsExpr(mc, (*e).as.index.index);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.object);
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.start);
            VexDoctor_collectSlotsExpr(mc, (*e).as.slice.end);
            break;
        default:
            break;
    }
}

static fn VexDoctor_collectSlotsStmts(VexDocMethodCtx *mc, VexStmt *readonly *stmts, bytes count)
{
    for (bytes i = 0u; i < count; i++) {
        readonly VexStmt *s = stmts[i];
        if (!s) {
            continue;
        }
        switch ((*s).kind) {
            case VEX_STMT_VAR_DECL: {
                VexStr ty = (*s).as.varDecl.isFnVar ? VexStr_fromC("fn") : (*s).as.varDecl.typeName;
                VexDoctor_addSlot(mc, (*s).as.varDecl.varName, ty,
                                  (*s).as.varDecl.isSlice, false,
                                  false, (*s).as.varDecl.isFnVar);
                VexDoctor_collectSlotsExpr(mc, (*s).as.varDecl.init);
                break;
            }
            case VEX_STMT_ASSIGN:
                VexDoctor_collectSlotsExpr(mc, (*s).as.assign.target);
                VexDoctor_collectSlotsExpr(mc, (*s).as.assign.value);
                break;
            case VEX_STMT_IF:
                VexDoctor_collectSlotsExpr(mc, (*s).as.ifStmt.cond);
                VexDoctor_collectSlotsStmts(mc, (*s).as.ifStmt.thenStmts, (*s).as.ifStmt.thenCount);
                VexDoctor_collectSlotsStmts(mc, (*s).as.ifStmt.elseStmts, (*s).as.ifStmt.elseCount);
                break;
            case VEX_STMT_WHILE:
                VexDoctor_collectSlotsExpr(mc, (*s).as.whileStmt.cond);
                VexDoctor_collectSlotsStmts(mc, (*s).as.whileStmt.body, (*s).as.whileStmt.bodyCount);
                break;
            case VEX_STMT_FOR_C:
                for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                    VexDoctor_addSlot(mc, (*s).as.forC.inits[k].varName,
                                      (*s).as.forC.inits[k].typeName,
                                      (*s).as.forC.inits[k].isSlice,
                                      false, false, false);
                    VexDoctor_collectSlotsExpr(mc, (*s).as.forC.inits[k].init);
                }
                VexDoctor_collectSlotsExpr(mc, (*s).as.forC.cond);
                VexDoctor_collectSlotsExpr(mc, (*s).as.forC.step);
                VexDoctor_collectSlotsStmts(mc, (*s).as.forC.body, (*s).as.forC.bodyCount);
                break;
            case VEX_STMT_FOR_IN:
                VexDoctor_addSlot(mc, (*s).as.forIn.varName, (*s).as.forIn.typeName,
                                  (*s).as.forIn.isSlice, false, false, false);
                VexDoctor_collectSlotsExpr(mc, (*s).as.forIn.iterable);
                VexDoctor_collectSlotsStmts(mc, (*s).as.forIn.body, (*s).as.forIn.bodyCount);
                break;
            case VEX_STMT_SWITCH:
                VexDoctor_collectSlotsExpr(mc, (*s).as.switchStmt.expr);
                for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                    for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                        VexDoctor_collectSlotsExpr(mc, (*s).as.switchStmt.cases[c].values[vi]);
                    }
                    VexDoctor_collectSlotsStmts(mc, (*s).as.switchStmt.cases[c].body,
                                                (*s).as.switchStmt.cases[c].bodyCount);
                }
                break;
            case VEX_STMT_RETURN:
                VexDoctor_collectSlotsExpr(mc, (*s).as.ret.value);
                break;
            case VEX_STMT_DECONSTRUCT:
                VexDoctor_collectSlotsExpr(mc, (*s).as.decon.target);
                break;
            case VEX_STMT_EXPR:
                VexDoctor_collectSlotsExpr(mc, (*s).as.exprStmt.expr);
                break;
            default:
                break;
        }
    }
}

static u64 VexDoctor_bitFor(bytes slotIdx)
{
    if (slotIdx < 64u) {
        return 1ULL << slotIdx;
    }
    return 0ULL;
}

static VexInterval VexDoctor_intervalUnknown(void)
{
    VexInterval r;
    r.hasRange = false;
    r.lo = 0LL;
    r.hi = 0LL;
    return r;
}

static VexInterval VexDoctor_intervalExact(i64 v)
{
    VexInterval r;
    r.hasRange = true;
    r.lo = v;
    r.hi = v;
    return r;
}

static VexInterval VexDoctor_intervalRange(i64 lo, i64 hi)
{
    VexInterval r;
    r.hasRange = true;
    r.lo = lo;
    r.hi = hi;
    return r;
}

static VexInterval VexDoctor_evalInterval(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                          readonly VexExpr *e)
{
    if (!e) {
        return VexDoctor_intervalUnknown();
    }
    switch ((*e).kind) {
        case VEX_EXPR_INT: {
            char buf[64];
            bytes n = (*e).as.lit.len < 63u ? (*e).as.lit.len : 63u;
            memcpy(buf, (*e).as.lit.data, n);
            buf[n] = '\0';
            char *endp = nullptr;
            long long v = strtoll(buf, &endp, 0);
            if (endp && *endp == '\0') {
                return VexDoctor_intervalExact((i64) v);
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isInt) {
                return (*st).ival[idx];
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_MEMBER: {
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_IDENT &&
                VexStr_equalsC((*e).as.member.field, "len")) {
                bytes idx = VexDoctor_findSlot(mc, (*(*e).as.member.object).as.lit, false);
                if (idx != (bytes) -1 && (*mc).slots[idx].isSlice) {
                    return (*st).sliceLen[idx];
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_UNARY: {
            if ((*e).as.unary.op == VEX_TOK_MINUS) {
                VexInterval sub = VexDoctor_evalInterval(mc, st, (*e).as.unary.operand);
                if (sub.hasRange && sub.lo > LLONG_MIN && sub.hi > LLONG_MIN) {
                    return VexDoctor_intervalRange(-sub.hi, -sub.lo);
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_BINARY: {
            VexInterval a = VexDoctor_evalInterval(mc, st, (*e).as.binary.left);
            VexInterval b = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
            if (!a.hasRange || !b.hasRange) {
                return VexDoctor_intervalUnknown();
            }
            if ((*e).as.binary.op == VEX_TOK_PLUS) {
                if (a.lo > LLONG_MIN / 2 && a.hi < LLONG_MAX / 2 &&
                    b.lo > LLONG_MIN / 2 && b.hi < LLONG_MAX / 2) {
                    return VexDoctor_intervalRange(a.lo + b.lo, a.hi + b.hi);
                }
            } else if ((*e).as.binary.op == VEX_TOK_MINUS) {
                if (a.lo > LLONG_MIN / 2 && a.hi < LLONG_MAX / 2 &&
                    b.lo > LLONG_MIN / 2 && b.hi < LLONG_MAX / 2) {
                    return VexDoctor_intervalRange(a.lo - b.hi, a.hi - b.lo);
                }
            } else if ((*e).as.binary.op == VEX_TOK_STAR) {
                if (a.lo >= -1000000000LL && a.hi <= 1000000000LL &&
                    b.lo >= -1000000000LL && b.hi <= 1000000000LL) {
                    i64 p1 = a.lo * b.lo;
                    i64 p2 = a.lo * b.hi;
                    i64 p3 = a.hi * b.lo;
                    i64 p4 = a.hi * b.hi;
                    i64 mn = p1;
                    i64 mx = p1;
                    if (p2 < mn) { mn = p2; }
                    if (p3 < mn) { mn = p3; }
                    if (p4 < mn) { mn = p4; }
                    if (p2 > mx) { mx = p2; }
                    if (p3 > mx) { mx = p3; }
                    if (p4 > mx) { mx = p4; }
                    return VexDoctor_intervalRange(mn, mx);
                }
            } else if ((*e).as.binary.op == VEX_TOK_SLASH && b.lo == b.hi && b.lo != 0LL) {
                if (!(a.lo == LLONG_MIN && b.lo == -1LL)) {
                    i64 q1 = a.lo / b.lo;
                    i64 q2 = a.hi / b.lo;
                    return q1 <= q2 ? VexDoctor_intervalRange(q1, q2) : VexDoctor_intervalRange(q2, q1);
                }
            }
            return VexDoctor_intervalUnknown();
        }
        case VEX_EXPR_CAST:
            return VexDoctor_evalInterval(mc, st, (*e).as.cast.operand);
        default:
            return VexDoctor_intervalUnknown();
    }
}

static u64 VexDoctor_exprBorrowMask(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                    readonly VexExpr *e)
{
    if (!e) {
        return 0ULL;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            if ((*mc).slots[idx].isLocalArray && !(*mc).slots[idx].isParam) {
                return VexDoctor_bitFor(idx);
            }
            return (*st).borrowMask[idx];
        }
        return 0ULL;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return VexDoctor_exprBorrowMask(mc, st, (*e).as.slice.object);
    }
    if ((*e).kind == VEX_EXPR_CALL && (*e).as.call.callee &&
        (*(*e).as.call.callee).kind == VEX_EXPR_MEMBER) {
        VexStr mname = (*(*e).as.call.callee).as.member.field;
        if (VexStr_equalsC(mname, "view") || VexStr_equalsC(mname, "slice") ||
            VexStr_equalsC(mname, "asSlice") || VexStr_equalsC(mname, "borrow")) {
            return VexDoctor_exprBorrowMask(mc, st, (*(*e).as.call.callee).as.member.object);
        }
    }
    return 0ULL;
}

static bool VexDoctor_exprHasLocalView(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                       readonly VexExpr *e)
{
    if (!e) {
        return false;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            if (((*mc).slots[idx].isSlice && !(*mc).slots[idx].isParam) ||
                (*st).borrowMask[idx] != 0ULL) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_SLICE) {
        return true;
    }
    if ((*e).kind == VEX_EXPR_MEMBER) {
        return VexDoctor_exprHasLocalView(mc, st, (*e).as.member.object);
    }
    if ((*e).kind == VEX_EXPR_CALL) {
        if (VexDoctor_exprBorrowMask(mc, st, e) != 0ULL) {
            return true;
        }
        for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
            if (VexDoctor_exprHasLocalView(mc, st, (*e).as.call.args[i])) {
                return true;
            }
        }
        return false;
    }
    if ((*e).kind == VEX_EXPR_BINARY) {
        return VexDoctor_exprHasLocalView(mc, st, (*e).as.binary.left) ||
               VexDoctor_exprHasLocalView(mc, st, (*e).as.binary.right);
    }
    if ((*e).kind == VEX_EXPR_LAMBDA) {
        for (bytes i = 0u; i < (*e).as.lambda.bodyCount; i++) {
            readonly VexStmt *bs = (*e).as.lambda.body[i];
            if (!bs) {
                continue;
            }
            if ((*bs).kind == VEX_STMT_EXPR && VexDoctor_exprHasLocalView(mc, st, (*bs).as.exprStmt.expr)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_RETURN && VexDoctor_exprHasLocalView(mc, st, (*bs).as.ret.value)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_ASSIGN && VexDoctor_exprHasLocalView(mc, st, (*bs).as.assign.value)) {
                return true;
            }
            if ((*bs).kind == VEX_STMT_VAR_DECL && VexDoctor_exprHasLocalView(mc, st, (*bs).as.varDecl.init)) {
                return true;
            }
        }
        return false;
    }
    return false;
}

static fn VexDoctor_checkSyncReentrant(VexDocMethodCtx *mc, readonly VexExpr *e, u64 *seenMask)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isSync) {
                u64 bit = VexDoctor_bitFor(idx);
                if (bit != 0ULL) {
                    if ((*seenMask & bit) != 0ULL) {
                        vex_err_sync_deadlock_reentrant_access((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        (*mc).hadError = true;
                    } else {
                        *seenMask = *seenMask | bit;
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexDoctor_checkSyncReentrant(mc, (*e).as.member.object, seenMask);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_checkSyncReentrant(mc, (*e).as.binary.left, seenMask);
            VexDoctor_checkSyncReentrant(mc, (*e).as.binary.right, seenMask);
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_checkSyncReentrant(mc, (*e).as.unary.operand, seenMask);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_checkSyncReentrant(mc, (*e).as.postfix.operand, seenMask);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_checkSyncReentrant(mc, (*e).as.cast.operand, seenMask);
            break;
        case VEX_EXPR_CALL:
            VexDoctor_checkSyncReentrant(mc, (*e).as.call.callee, seenMask);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_checkSyncReentrant(mc, (*e).as.call.args[i], seenMask);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_checkSyncReentrant(mc, (*e).as.index.object, seenMask);
            VexDoctor_checkSyncReentrant(mc, (*e).as.index.index, seenMask);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.object, seenMask);
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.start, seenMask);
            VexDoctor_checkSyncReentrant(mc, (*e).as.slice.end, seenMask);
            break;
        default:
            break;
    }
}

static fn VexDoctor_markExprReads(readonly VexDocMethodCtx *mc, VexDocState *st,
                                  readonly VexExpr *e, bool markEscape)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1) {
                (*st).unreadStore[idx] = 0u;
                if (markEscape) {
                    (*st).escaped[idx] = 1u;
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER:
            VexDoctor_markExprReads(mc, st, (*e).as.member.object, markEscape);
            break;
        case VEX_EXPR_BINARY:
            VexDoctor_markExprReads(mc, st, (*e).as.binary.left, markEscape);
            VexDoctor_markExprReads(mc, st, (*e).as.binary.right, markEscape);
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_markExprReads(mc, st, (*e).as.unary.operand, markEscape);
            break;
        case VEX_EXPR_POSTFIX:
            VexDoctor_markExprReads(mc, st, (*e).as.postfix.operand, markEscape);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_markExprReads(mc, st, (*e).as.cast.operand, markEscape);
            break;
        case VEX_EXPR_CALL:
            VexDoctor_markExprReads(mc, st, (*e).as.call.callee, false);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_markExprReads(mc, st, (*e).as.call.args[i], true);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_markExprReads(mc, st, (*e).as.index.object, markEscape);
            VexDoctor_markExprReads(mc, st, (*e).as.index.index, false);
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_markExprReads(mc, st, (*e).as.slice.object, markEscape);
            VexDoctor_markExprReads(mc, st, (*e).as.slice.start, false);
            VexDoctor_markExprReads(mc, st, (*e).as.slice.end, false);
            break;
        default:
            break;
    }
}

static fn VexDoctor_checkLeaksAtExit(VexDocMethodCtx *mc, readonly VexDocState *st)
{
    for (bytes i = 0u; i < (*mc).slotCount; i++) {
        readonly VexDocSlot *sl = &(*mc).slots[i];
        if (!(*sl).isOwnedAlloc || (*sl).isParam || (*sl).isSelfField) {
            continue;
        }
        if ((*st).live[i] == VEX_LIVENESS_ALIVE && (*st).escaped[i] == 0u) {
            u64 bit = VexDoctor_bitFor(i);
            if (bit == 0ULL || ((*mc).leakedWarnedMask & bit) == 0ULL) {
                (*mc).leakedWarnedMask = (*mc).leakedWarnedMask | bit;
                vex_warn_w_mem_001_potential_leak((*(*mc).file).filename, (u32)((*sl).declLine), (u32)((*sl).declCol));
            }
        }
    }
}

static fn VexDoctor_checkExprUse(VexDocMethodCtx *mc, readonly VexDocState *st,
                                 readonly VexExpr *e, bool emitDiag)
{
    if (!e) {
        return;
    }
    switch ((*e).kind) {
        case VEX_EXPR_IDENT: {
            bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
            if (idx != (bytes) -1 && (*mc).slots[idx].isHandle) {
                VexLiveness lv = (*st).live[idx];
                if (lv == VEX_LIVENESS_DECONSTRUCTED || lv == VEX_LIVENESS_MAYBE_DEAD) {
                    if (emitDiag) {
                        vex_err_uaf_use_after_deconstruct_line((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.lit.data, (bytes)((i32) (*e).as.lit.len)), (u32)((*st).deconLine[idx]));
                        (*mc).hadError = true;
                    }
                }
            }
            break;
        }
        case VEX_EXPR_MEMBER: {
            if ((*e).as.member.object && (*(*e).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*e).as.member.field, true);
                if (idx != (bytes) -1 && (*mc).slots[idx].isHandle) {
                    VexLiveness lv = (*st).live[idx];
                    if (lv == VEX_LIVENESS_DECONSTRUCTED || lv == VEX_LIVENESS_MAYBE_DEAD) {
                        if (emitDiag) {
                            vex_err_uaf_use_self_after_deconstruct_line((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts((*e).as.member.field.data, (bytes)((i32) (*e).as.member.field.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    }
                }
            } else {
                VexDoctor_checkExprUse(mc, st, (*e).as.member.object, emitDiag);
            }
            break;
        }
        case VEX_EXPR_BINARY:
            VexDoctor_checkExprUse(mc, st, (*e).as.binary.left, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.binary.right, emitDiag);
            if (emitDiag) {
                VexTokenKind bop = (*e).as.binary.op;
                if (bop == VEX_TOK_SLASH || bop == VEX_TOK_PERCENT) {
                    VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
                    if (rv.hasRange && rv.lo == 0LL && rv.hi == 0LL) {
                        vex_err_div_zero_divisor_provably_zero_along_path((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        (*mc).hadError = true;
                    }
                } else if (bop == VEX_TOK_SHL || bop == VEX_TOK_SHR) {
                    VexInterval rv = VexDoctor_evalInterval(mc, st, (*e).as.binary.right);
                    if (rv.hasRange && rv.hi < 0LL) {
                        vex_err_shift_shift_amount_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        (*mc).hadError = true;
                    } else if (rv.hasRange && rv.lo >= 64LL) {
                        vex_err_shift_shift_amount_exceeds_bit_width((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) rv.lo));
                        (*mc).hadError = true;
                    }
                }
            }
            break;
        case VEX_EXPR_UNARY:
            VexDoctor_checkExprUse(mc, st, (*e).as.unary.operand, emitDiag);
            break;
        case VEX_EXPR_CAST:
            VexDoctor_checkExprUse(mc, st, (*e).as.cast.operand, emitDiag);
            break;
        case VEX_EXPR_CALL:
            if (emitDiag && (*e).as.call.callee) {
                if ((*(*e).as.call.callee).kind == VEX_EXPR_IDENT) {
                    VexStr calName = (*(*e).as.call.callee).as.lit;
                    bytes calIdx = VexDoctor_findSlot(mc, calName, false);
                    if (calIdx != (bytes) -1 && (*mc).slots[calIdx].isFnVar &&
                        (*st).nullSt[calIdx] == VEX_NULL_DEFINITELY_NULL) {
                        vex_err_null_cannot_invoke_null_function_variable((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), VexStr_fromParts(calName.data, (bytes)((i32) calName.len)));
                        (*mc).hadError = true;
                    }
                } else if ((*(*e).as.call.callee).kind == VEX_EXPR_MEMBER &&
                           (*(*e).as.call.callee).as.member.object &&
                           (*(*(*e).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
                    VexStr objName = (*(*(*e).as.call.callee).as.member.object).as.lit;
                    VexStr mName = (*(*e).as.call.callee).as.member.field;
                    bytes objIdx = VexDoctor_findSlot(mc, objName, false);
                    if (objIdx != (bytes) -1 && (*mc).slots[objIdx].isMaybe &&
                        (VexStr_equalsC(mName, "get") || VexStr_equalsC(mName, "value") ||
                         VexStr_equalsC(mName, "unwrap") || VexStr_equalsC(mName, "read"))) {
                        if ((*st).nullSt[objIdx] == VEX_NULL_DEFINITELY_NULL) {
                            vex_err_maybe_empty_unchecked_read((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                            (*mc).hadError = true;
                        } else if ((*st).nullSt[objIdx] == VEX_NULL_MAYBE_NULL) {
                            vex_warn_w_mem_004_maybe_unchecked_read((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                        }
                    }
                    if (VexStr_equalsC(objName, "Thread") || VexStr_equalsC(objName, "Future") ||
                        VexStr_equalsC(objName, "Parallel")) {
                        for (bytes ai = 0u; ai < (*e).as.call.argCount; ai++) {
                            if (VexDoctor_exprHasLocalView(mc, st, (*e).as.call.args[ai])) {
                                vex_warn_w_thread_005_view_escapes_task((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                                break;
                            }
                        }
                    }
                }
            }
            VexDoctor_checkExprUse(mc, st, (*e).as.call.callee, emitDiag);
            for (bytes i = 0u; i < (*e).as.call.argCount; i++) {
                VexDoctor_checkExprUse(mc, st, (*e).as.call.args[i], emitDiag);
            }
            break;
        case VEX_EXPR_INDEX:
            VexDoctor_checkExprUse(mc, st, (*e).as.index.object, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.index.index, emitDiag);
            if (emitDiag && (*e).as.index.object && (*(*e).as.index.object).kind == VEX_EXPR_IDENT) {
                bytes objIdx = VexDoctor_findSlot(mc, (*(*e).as.index.object).as.lit, false);
                if (objIdx != (bytes) -1 && (*mc).slots[objIdx].isSlice) {
                    VexInterval iv = VexDoctor_evalInterval(mc, st, (*e).as.index.index);
                    if (iv.hasRange && iv.hi < 0LL) {
                        vex_err_index_index_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) iv.hi));
                        (*mc).hadError = true;
                    } else if (iv.hasRange && (*st).sliceLen[objIdx].hasRange &&
                               (*st).sliceLen[objIdx].hi >= 0LL &&
                               iv.lo >= (*st).sliceLen[objIdx].hi) {
                        vex_err_index_index_out_bounds_length((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) iv.lo), (i64)((long long) iv.hi), VexStr_fromParts((*mc).slots[objIdx].name.data, (bytes)((i32) (*mc).slots[objIdx].name.len)), (i64)((long long) (*st).sliceLen[objIdx].hi));
                        (*mc).hadError = true;
                    }
                }
            }
            break;
        case VEX_EXPR_SLICE:
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.object, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.start, emitDiag);
            VexDoctor_checkExprUse(mc, st, (*e).as.slice.end, emitDiag);
            if (emitDiag && (*e).as.slice.object && (*(*e).as.slice.object).kind == VEX_EXPR_IDENT) {
                bytes objIdx = VexDoctor_findSlot(mc, (*(*e).as.slice.object).as.lit, false);
                VexInterval sv = VexDoctor_evalInterval(mc, st, (*e).as.slice.start);
                VexInterval ev = VexDoctor_evalInterval(mc, st, (*e).as.slice.end);
                if (sv.hasRange && sv.hi < 0LL) {
                    vex_err_index_slice_start_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    (*mc).hadError = true;
                } else if (ev.hasRange && ev.hi < 0LL) {
                    vex_err_index_slice_end_provably_negative((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col));
                    (*mc).hadError = true;
                } else if (sv.hasRange && ev.hasRange && sv.lo > ev.hi) {
                    vex_err_index_slice_start_exceeds_end((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) sv.lo), (i64)((long long) ev.hi));
                    (*mc).hadError = true;
                } else if (objIdx != (bytes) -1 && (*mc).slots[objIdx].isSlice &&
                           ev.hasRange && (*st).sliceLen[objIdx].hasRange &&
                           (*st).sliceLen[objIdx].hi >= 0LL &&
                           ev.lo > (*st).sliceLen[objIdx].hi) {
                    vex_err_index_slice_end_exceeds_length((*(*mc).file).filename, (u32)((*e).line), (u32)((*e).col), (i64)((long long) ev.lo), VexStr_fromParts((*mc).slots[objIdx].name.data, (bytes)((i32) (*mc).slots[objIdx].name.len)), (i64)((long long) (*st).sliceLen[objIdx].hi));
                    (*mc).hadError = true;
                }
            }
            break;
        default:
            break;
    }
}

static VexNullState VexDoctor_evalExprNull(readonly VexDocMethodCtx *mc, readonly VexDocState *st,
                                           readonly VexExpr *e)
{
    if (!e) {
        return VEX_NULL_MAYBE_NULL;
    }
    if ((*e).kind == VEX_EXPR_NULL) {
        return VEX_NULL_DEFINITELY_NULL;
    }
    if ((*e).kind == VEX_EXPR_IDENT) {
        bytes idx = VexDoctor_findSlot(mc, (*e).as.lit, false);
        if (idx != (bytes) -1) {
            return (*st).nullSt[idx];
        }
    }
    if ((*e).kind == VEX_EXPR_CAST) {
        return VexDoctor_evalExprNull(mc, st, (*e).as.cast.operand);
    }
    return VEX_NULL_NON_NULL;
}

static fn VexDoctor_transferStmt(VexDocMethodCtx *mc, VexDocState *st,
                                 readonly VexStmt *s, bool emitDiag)
{
    if (!s) {
        return;
    }
    switch ((*s).kind) {
        case VEX_STMT_VAR_DECL: {
            if (emitDiag) {
                u64 syncSeen = 0ULL;
                VexDoctor_checkSyncReentrant(mc, (*s).as.varDecl.init, &syncSeen);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.varDecl.init, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.varDecl.init, false);
            bytes idx = VexDoctor_findSlot(mc, (*s).as.varDecl.varName, false);
            if (idx == (bytes) -1) {
                break;
            }
            if ((*mc).slots[idx].declLine == 0u) {
                (*mc).slots[idx].declLine = (*s).line;
                (*mc).slots[idx].declCol = (*s).col;
            }
            (*st).live[idx] = VEX_LIVENESS_ALIVE;
            (*st).deconLine[idx] = 0u;
            (*st).escaped[idx] = 0u;
            (*st).unreadStore[idx] = ((*s).as.varDecl.init != nullptr && !(*mc).slots[idx].isHandle && !(*mc).slots[idx].isOwnedAlloc) ? 1u : 0u;
            (*st).borrowMask[idx] = VexDoctor_exprBorrowMask(mc, st, (*s).as.varDecl.init);
            if ((*mc).slots[idx].isMaybe) {
                if (!(*s).as.varDecl.init || (*(*s).as.varDecl.init).kind == VEX_EXPR_NULL) {
                    (*st).nullSt[idx] = VEX_NULL_DEFINITELY_NULL;
                } else if ((*(*s).as.varDecl.init).kind == VEX_EXPR_CALL ||
                           (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                    (*st).nullSt[idx] = VEX_NULL_MAYBE_NULL;
                } else {
                    (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                }
            } else {
                (*st).nullSt[idx] = (*s).as.varDecl.init
                                        ? VexDoctor_evalExprNull(mc, st, (*s).as.varDecl.init)
                                        : VEX_NULL_DEFINITELY_NULL;
            }

            if ((*mc).slots[idx].isInt) {
                (*st).ival[idx] = (*s).as.varDecl.init
                                      ? VexDoctor_evalInterval(mc, st, (*s).as.varDecl.init)
                                      : VexDoctor_intervalExact(0LL);
            }
            if ((*mc).slots[idx].isSlice) {
                (*st).sliceLen[idx] = VexDoctor_intervalUnknown();
                if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_INDEX &&
                    (*(*s).as.varDecl.init).as.index.object &&
                    (*(*(*s).as.varDecl.init).as.index.object).kind == VEX_EXPR_IDENT &&
                    VexDoctor_findSlot(mc, (*(*(*s).as.varDecl.init).as.index.object).as.lit, false) == (bytes) -1) {
                    (*st).sliceLen[idx] = VexDoctor_evalInterval(mc, st, (*(*s).as.varDecl.init).as.index.index);
                }
            }
            (*st).aliasMask[idx] = VexDoctor_bitFor(idx);
            if ((*s).as.varDecl.init && (*(*s).as.varDecl.init).kind == VEX_EXPR_IDENT) {
                bytes src = VexDoctor_findSlot(mc, (*(*s).as.varDecl.init).as.lit, false);
                if (src != (bytes) -1) {
                    bool lhsIsOwnedWrapper = !(*mc).slots[idx].isSlice &&
                                             (VexStr_equalsC((*mc).slots[idx].typeName, "virtual") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Virtual") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "mail") ||
                                              VexStr_equalsC((*mc).slots[idx].typeName, "Mail"));
                    readonly VexFile *srcCls = (!(*mc).slots[src].isSlice && (*mc).slots[src].typeName.len > 0u)
                                                   ? vex_overseer_find_class((*mc).ov, (*mc).slots[src].typeName)
                                                   : nullptr;
                    bool unwrappingPrim = srcCls && (*srcCls).isPrimitive &&
                                          (*srcCls).primitiveFieldCount > 0u &&
                                          !VexStr_equals((*mc).slots[src].typeName, (*mc).slots[idx].typeName);
                    if (!lhsIsOwnedWrapper && !unwrappingPrim) {
                        (*st).aliasMask[idx] = (*st).aliasMask[src];
                        (*st).live[idx] = (*st).live[src];
                        (*st).deconLine[idx] = (*st).deconLine[src];
                        if ((*mc).slots[idx].isSlice && (*mc).slots[src].isSlice) {
                            (*st).sliceLen[idx] = (*st).sliceLen[src];
                        }
                    }
                }
            }
            break;
        }

        case VEX_STMT_ASSIGN: {
            if (emitDiag) {
                u64 syncSeen = 0ULL;
                VexDoctor_checkSyncReentrant(mc, (*s).as.assign.value, &syncSeen);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.assign.value, emitDiag);
            bool assignToField = (*s).as.assign.target && (*(*s).as.assign.target).kind == VEX_EXPR_MEMBER;
            VexDoctor_markExprReads(mc, st, (*s).as.assign.value, assignToField);
            if (emitDiag && ((*s).as.assign.op == VEX_TOK_SLASH_ASSIGN || (*s).as.assign.op == VEX_TOK_PERCENT_ASSIGN)) {
                VexInterval rv = VexDoctor_evalInterval(mc, st, (*s).as.assign.value);
                if (rv.hasRange && rv.lo == 0LL && rv.hi == 0LL) {
                    vex_err_div_zero_compound_divisor_provably_zero_along((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    (*mc).hadError = true;
                }
            }
            readonly VexExpr *tgt = (*s).as.assign.target;
            if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.lit, false);
                if (idx != (bytes) -1) {
                    if (emitDiag && (*s).as.assign.op == VEX_TOK_ASSIGN &&
                        (*st).unreadStore[idx] == 1u && !(*mc).slots[idx].isSelfField &&
                        (*mc).slots[idx].name.len > 0u && (*mc).slots[idx].name.data[0] != '_') {
                        vex_warn_w_dead_006_dead_store((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    }
                    (*st).unreadStore[idx] = ((*s).as.assign.op == VEX_TOK_ASSIGN && !(*mc).slots[idx].isHandle && !(*mc).slots[idx].isOwnedAlloc) ? 1u : 0u;
                    (*st).borrowMask[idx] = VexDoctor_exprBorrowMask(mc, st, (*s).as.assign.value);
                    if ((*mc).slots[idx].isInt) {
                        VexInterval rv = VexDoctor_evalInterval(mc, st, (*s).as.assign.value);
                        if ((*s).as.assign.op == VEX_TOK_ASSIGN) {
                            (*st).ival[idx] = rv;
                        } else if ((*s).as.assign.op == VEX_TOK_PLUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                   (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                   rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                            (*st).ival[idx] = VexDoctor_intervalRange((*st).ival[idx].lo + rv.lo,
                                                                      (*st).ival[idx].hi + rv.hi);
                        } else if ((*s).as.assign.op == VEX_TOK_MINUS_ASSIGN && (*st).ival[idx].hasRange && rv.hasRange &&
                                   (*st).ival[idx].lo > LLONG_MIN / 2 && (*st).ival[idx].hi < LLONG_MAX / 2 &&
                                   rv.lo > LLONG_MIN / 2 && rv.hi < LLONG_MAX / 2) {
                            (*st).ival[idx] = VexDoctor_intervalRange((*st).ival[idx].lo - rv.hi,
                                                                      (*st).ival[idx].hi - rv.lo);
                        } else {
                            (*st).ival[idx] = VexDoctor_intervalUnknown();
                        }
                    }
                    if ((*mc).slots[idx].isSlice && (*s).as.assign.op == VEX_TOK_ASSIGN) {
                        (*st).sliceLen[idx] = VexDoctor_intervalUnknown();
                        if ((*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_INDEX &&
                            (*(*s).as.assign.value).as.index.object &&
                            (*(*(*s).as.assign.value).as.index.object).kind == VEX_EXPR_IDENT &&
                            VexDoctor_findSlot(mc, (*(*(*s).as.assign.value).as.index.object).as.lit, false) == (bytes) -1) {
                            (*st).sliceLen[idx] = VexDoctor_evalInterval(mc, st, (*(*s).as.assign.value).as.index.index);
                        }
                    }
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).deconLine[idx] = 0u;
                    (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, (*s).as.assign.value);
                    (*st).aliasMask[idx] = VexDoctor_bitFor(idx);
                    if ((*s).as.assign.value && (*(*s).as.assign.value).kind == VEX_EXPR_IDENT) {
                        bytes src = VexDoctor_findSlot(mc, (*(*s).as.assign.value).as.lit, false);
                        if (src != (bytes) -1) {
                            bool lhsIsOwnedWrapper = !(*mc).slots[idx].isSlice &&
                                                     (VexStr_equalsC((*mc).slots[idx].typeName, "virtual") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Virtual") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "mail") ||
                                                      VexStr_equalsC((*mc).slots[idx].typeName, "Mail"));
                            readonly VexFile *srcCls = (!(*mc).slots[src].isSlice && (*mc).slots[src].typeName.len > 0u)
                                                           ? vex_overseer_find_class((*mc).ov, (*mc).slots[src].typeName)
                                                           : nullptr;
                            bool unwrappingPrim = srcCls && (*srcCls).isPrimitive &&
                                                  (*srcCls).primitiveFieldCount > 0u &&
                                                  !VexStr_equals((*mc).slots[src].typeName, (*mc).slots[idx].typeName);
                            if (!lhsIsOwnedWrapper && !unwrappingPrim) {
                                (*st).aliasMask[idx] = (*st).aliasMask[src];
                                (*st).live[idx] = (*st).live[src];
                                (*st).deconLine[idx] = (*st).deconLine[src];
                                if ((*mc).slots[idx].isSlice && (*mc).slots[src].isSlice) {
                                    (*st).sliceLen[idx] = (*st).sliceLen[src];
                                }
                            }
                        }
                    }
                }
            } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                       (*tgt).as.member.object && (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.member.field, true);
                if (idx != (bytes) -1) {
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).deconLine[idx] = 0u;
                    (*st).nullSt[idx] = VexDoctor_evalExprNull(mc, st, (*s).as.assign.value);
                }
            }
            break;
        }

        case VEX_STMT_DECONSTRUCT: {
            readonly VexExpr *tgt = (*s).as.decon.target;
            if (tgt && (*tgt).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.lit, false);
                if (idx != (bytes) -1) {
                    if ((*st).nullSt[idx] == VEX_NULL_DEFINITELY_NULL) {
                        if (emitDiag) {
                            vex_err_null_cannot_deconstruct_provably_null_handle((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)));
                            (*mc).hadError = true;
                        }
                    } else if ((*st).live[idx] == VEX_LIVENESS_DECONSTRUCTED ||
                               (*st).live[idx] == VEX_LIVENESS_MAYBE_DEAD) {
                        if (emitDiag) {
                            vex_err_double_free_was_already_deconstructed_line((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.lit.data, (bytes)((i32) (*tgt).as.lit.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    } else {
                        u64 freedSites = (*st).aliasMask[idx];
                        if (freedSites == 0ULL) {
                            freedSites = VexDoctor_bitFor(idx);
                        }
                        (*st).live[idx] = VEX_LIVENESS_DECONSTRUCTED;
                        (*st).escaped[idx] = 1u;
                        (*st).deconLine[idx] = (*s).line;
                        for (bytes k = 0u; k < (*mc).slotCount && k < 64u; k++) {
                            if (k != idx && ((*st).aliasMask[k] & freedSites) != 0ULL) {
                                bool mustAlias = ((*st).aliasMask[k] & ~freedSites) == 0ULL;
                                (*st).live[k] = mustAlias
                                                    ? VEX_LIVENESS_DECONSTRUCTED
                                                    : VEX_LIVENESS_MAYBE_DEAD;
                                if ((*st).deconLine[k] == 0u) {
                                    (*st).deconLine[k] = (*s).line;
                                }
                            }
                        }
                    }
                }
            } else if (tgt && (*tgt).kind == VEX_EXPR_MEMBER &&
                       (*tgt).as.member.object && (*(*tgt).as.member.object).kind == VEX_EXPR_SELF) {
                bytes idx = VexDoctor_findSlot(mc, (*tgt).as.member.field, true);
                if (idx != (bytes) -1) {
                    if ((*st).live[idx] == VEX_LIVENESS_DECONSTRUCTED ||
                        (*st).live[idx] == VEX_LIVENESS_MAYBE_DEAD) {
                        if (emitDiag) {
                            vex_err_double_free_self_was_already_deconstructed_line((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col), VexStr_fromParts((*tgt).as.member.field.data, (bytes)((i32) (*tgt).as.member.field.len)), (u32)((*st).deconLine[idx]));
                            (*mc).hadError = true;
                        }
                    } else {
                        (*st).live[idx] = VEX_LIVENESS_DECONSTRUCTED;
                        (*st).deconLine[idx] = (*s).line;
                    }
                }
            }
            break;
        }

        case VEX_STMT_FOR_C:
            for (bytes k = 0u; k < (*s).as.forC.initCount; k++) {
                VexDoctor_checkExprUse(mc, st, (*s).as.forC.inits[k].init, emitDiag);
                bytes idx = VexDoctor_findSlot(mc, (*s).as.forC.inits[k].varName, false);
                if (idx != (bytes) -1) {
                    (*st).live[idx] = VEX_LIVENESS_ALIVE;
                    (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                    (*st).aliasMask[idx] = VexDoctor_bitFor(idx);
                    if ((*mc).slots[idx].isInt) {
                        (*st).ival[idx] = (*s).as.forC.inits[k].init
                                              ? VexDoctor_evalInterval(mc, st, (*s).as.forC.inits[k].init)
                                              : VexDoctor_intervalExact(0LL);
                    }
                }
            }
            break;

        case VEX_STMT_FOR_IN: {
            VexDoctor_checkExprUse(mc, st, (*s).as.forIn.iterable, emitDiag);
            bytes idx = VexDoctor_findSlot(mc, (*s).as.forIn.varName, false);
            if (idx != (bytes) -1) {
                (*st).live[idx] = VEX_LIVENESS_ALIVE;
                (*st).nullSt[idx] = VEX_NULL_NON_NULL;
                (*st).aliasMask[idx] = VexDoctor_bitFor(idx);
                if ((*mc).slots[idx].isInt) {
                    (*st).ival[idx] = VexDoctor_intervalUnknown();
                }
            }
            break;
        }

        case VEX_STMT_RETURN:
            if (emitDiag && (*s).as.ret.value) {
                u64 syncSeen = 0ULL;
                VexDoctor_checkSyncReentrant(mc, (*s).as.ret.value, &syncSeen);
                if (VexDoctor_exprBorrowMask(mc, st, (*s).as.ret.value) != 0ULL) {
                    vex_err_life_escape_borrowed_view_escapes((*(*mc).file).filename, (u32)((*s).line), (u32)((*s).col));
                    (*mc).hadError = true;
                }
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.ret.value, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.ret.value, true);
            if (emitDiag) {
                VexDoctor_checkLeaksAtExit(mc, st);
            }
            break;

        case VEX_STMT_EXPR:
            if (emitDiag) {
                u64 syncSeen = 0ULL;
                VexDoctor_checkSyncReentrant(mc, (*s).as.exprStmt.expr, &syncSeen);
            }
            VexDoctor_checkExprUse(mc, st, (*s).as.exprStmt.expr, emitDiag);
            VexDoctor_markExprReads(mc, st, (*s).as.exprStmt.expr, false);
            if ((*s).as.exprStmt.expr && (*(*s).as.exprStmt.expr).kind == VEX_EXPR_POSTFIX &&
                (*(*s).as.exprStmt.expr).as.postfix.operand &&
                (*(*(*s).as.exprStmt.expr).as.postfix.operand).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(mc, (*(*(*s).as.exprStmt.expr).as.postfix.operand).as.lit, false);
                if (idx != (bytes) -1 && (*mc).slots[idx].isInt && (*st).ival[idx].hasRange) {
                    if ((*(*s).as.exprStmt.expr).as.postfix.op == VEX_TOK_PLUS_PLUS &&
                        (*st).ival[idx].hi < LLONG_MAX) {
                        (*st).ival[idx].lo = (*st).ival[idx].lo + 1LL;
                        (*st).ival[idx].hi = (*st).ival[idx].hi + 1LL;
                    } else if ((*(*s).as.exprStmt.expr).as.postfix.op == VEX_TOK_MINUS_MINUS &&
                               (*st).ival[idx].lo > LLONG_MIN) {
                        (*st).ival[idx].lo = (*st).ival[idx].lo - 1LL;
                        (*st).ival[idx].hi = (*st).ival[idx].hi - 1LL;
                    }
                }
            }
            break;

        case VEX_STMT_SWITCH:
            VexDoctor_checkExprUse(mc, st, (*s).as.switchStmt.expr, emitDiag);
            for (bytes c = 0u; c < (*s).as.switchStmt.caseCount; c++) {
                for (bytes vi = 0u; vi < (*s).as.switchStmt.cases[c].valueCount; vi++) {
                    VexDoctor_checkExprUse(mc, st, (*s).as.switchStmt.cases[c].values[vi], emitDiag);
                }
            }
            break;

        default:
            break;
    }
}

static fn VexDoctor_refineNullBranch(readonly VexDocMethodCtx *mc, VexDocState *st,
                                     readonly VexExpr *cond, bool isTrueBranch)
{
    if (!cond) {
        return;
    }
    if ((*cond).kind == VEX_EXPR_UNARY && (*cond).as.unary.op == VEX_TOK_BANG) {
        VexDoctor_refineNullBranch(mc, st, (*cond).as.unary.operand, !isTrueBranch);
        return;
    }
    if ((*cond).kind == VEX_EXPR_CALL && (*cond).as.call.callee &&
        (*(*cond).as.call.callee).kind == VEX_EXPR_MEMBER &&
        (*(*cond).as.call.callee).as.member.object &&
        (*(*(*cond).as.call.callee).as.member.object).kind == VEX_EXPR_IDENT) {
        bytes midx = VexDoctor_findSlot(mc, (*(*(*cond).as.call.callee).as.member.object).as.lit, false);
        VexStr mname = (*(*cond).as.call.callee).as.member.field;
        if (midx != (bytes) -1 && (*mc).slots[midx].isMaybe) {
            if (VexStr_equalsC(mname, "isPresent") || VexStr_equalsC(mname, "hasValue")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_NON_NULL : VEX_NULL_DEFINITELY_NULL;
            } else if (VexStr_equalsC(mname, "isEmpty")) {
                (*st).nullSt[midx] = isTrueBranch ? VEX_NULL_DEFINITELY_NULL : VEX_NULL_NON_NULL;
            }
        }
        return;
    }
    if ((*cond).kind != VEX_EXPR_BINARY) {
        return;
    }
    VexTokenKind op = (*cond).as.binary.op;
    readonly VexExpr *lhs = (*cond).as.binary.left;
    readonly VexExpr *rhs = (*cond).as.binary.right;
    if (!lhs || !rhs || (*lhs).kind != VEX_EXPR_IDENT) {
        return;
    }
    bytes idx = VexDoctor_findSlot(mc, (*lhs).as.lit, false);
    if (idx == (bytes) -1) {
        return;
    }
    if ((*rhs).kind == VEX_EXPR_NULL && (op == VEX_TOK_EQ || op == VEX_TOK_NEQ)) {
        bool isNullOnEdge = (op == VEX_TOK_EQ) ? isTrueBranch : !isTrueBranch;
        (*st).nullSt[idx] = isNullOnEdge ? VEX_NULL_DEFINITELY_NULL : VEX_NULL_NON_NULL;
        return;
    }
    if (!(*mc).slots[idx].isInt) {
        return;
    }
    VexInterval rv = VexDoctor_evalInterval(mc, st, rhs);
    if (!rv.hasRange) {
        return;
    }
    VexTokenKind eff = op;
    if (!isTrueBranch) {
        if (op == VEX_TOK_LT) { eff = VEX_TOK_GTE; }
        else if (op == VEX_TOK_LTE) { eff = VEX_TOK_GT; }
        else if (op == VEX_TOK_GT) { eff = VEX_TOK_LTE; }
        else if (op == VEX_TOK_GTE) { eff = VEX_TOK_LT; }
        else if (op == VEX_TOK_EQ) { eff = VEX_TOK_NEQ; }
        else if (op == VEX_TOK_NEQ) { eff = VEX_TOK_EQ; }
        else { return; }
    }
    i64 curLo = (*st).ival[idx].hasRange ? (*st).ival[idx].lo : (*mc).slots[idx].typeLo;
    i64 curHi = (*st).ival[idx].hasRange ? (*st).ival[idx].hi : (*mc).slots[idx].typeHi;
    if (eff == VEX_TOK_EQ && rv.lo == rv.hi) {
        (*st).ival[idx] = VexDoctor_intervalExact(rv.lo);
    } else if (eff == VEX_TOK_LT && rv.hi > LLONG_MIN) {
        i64 nhi = rv.hi - 1LL;
        if (nhi < curHi) { curHi = nhi; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_LTE) {
        if (rv.hi < curHi) { curHi = rv.hi; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_GT && rv.lo < LLONG_MAX) {
        i64 nlo = rv.lo + 1LL;
        if (nlo > curLo) { curLo = nlo; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    } else if (eff == VEX_TOK_GTE) {
        if (rv.lo > curLo) { curLo = rv.lo; }
        if (curLo <= curHi) { (*st).ival[idx] = VexDoctor_intervalRange(curLo, curHi); }
    }
}

static VexInterval VexDoctor_joinInterval(VexInterval a, VexInterval b, bool widen,
                                          i64 typeLo, i64 typeHi)
{
    if (!a.hasRange || !b.hasRange) {
        return VexDoctor_intervalUnknown();
    }
    i64 lo = a.lo < b.lo ? a.lo : b.lo;
    i64 hi = a.hi > b.hi ? a.hi : b.hi;
    if (widen) {
        if (b.lo < a.lo) { lo = typeLo; }
        if (b.hi > a.hi) { hi = typeHi; }
    }
    return VexDoctor_intervalRange(lo, hi);
}

static fn VexDoctor_initState(VexCompilerArena *arena, VexDocState *st, bytes slotCount)
{
    (*st).live = slotCount > 0u
                     ? (VexLiveness*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexLiveness))
                     : nullptr;
    (*st).nullSt = slotCount > 0u
                       ? (VexNullState*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexNullState))
                       : nullptr;
    (*st).aliasMask = slotCount > 0u
                          ? (u64*) VexCompilerArena_alloc(arena, slotCount * sizeof(u64))
                          : nullptr;
    (*st).borrowMask = slotCount > 0u
                           ? (u64*) VexCompilerArena_alloc(arena, slotCount * sizeof(u64))
                           : nullptr;
    (*st).deconLine = slotCount > 0u
                          ? (u32*) VexCompilerArena_alloc(arena, slotCount * sizeof(u32))
                          : nullptr;
    (*st).unreadStore = slotCount > 0u
                            ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                            : nullptr;
    (*st).escaped = slotCount > 0u
                        ? (u8*) VexCompilerArena_alloc(arena, slotCount * sizeof(u8))
                        : nullptr;
    (*st).ival = slotCount > 0u
                     ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                     : nullptr;
    (*st).sliceLen = slotCount > 0u
                         ? (VexInterval*) VexCompilerArena_alloc(arena, slotCount * sizeof(VexInterval))
                         : nullptr;
    (*st).reachable = false;
    for (bytes i = 0u; i < slotCount; i++) {
        (*st).live[i] = VEX_LIVENESS_UNINIT;
        (*st).nullSt[i] = VEX_NULL_NON_NULL;
        (*st).aliasMask[i] = VexDoctor_bitFor(i);
        (*st).borrowMask[i] = 0ULL;
        (*st).deconLine[i] = 0u;
        (*st).unreadStore[i] = 0u;
        (*st).escaped[i] = 0u;
        (*st).ival[i] = VexDoctor_intervalUnknown();
        (*st).sliceLen[i] = VexDoctor_intervalUnknown();
    }
}

static fn VexDoctor_copyState(VexDocState *dst, readonly VexDocState *src, bytes slotCount)
{
    (*dst).reachable = (*src).reachable;
    if (slotCount > 0u) {
        memcpy((*dst).live, (*src).live, slotCount * sizeof(VexLiveness));
        memcpy((*dst).nullSt, (*src).nullSt, slotCount * sizeof(VexNullState));
        memcpy((*dst).aliasMask, (*src).aliasMask, slotCount * sizeof(u64));
        memcpy((*dst).borrowMask, (*src).borrowMask, slotCount * sizeof(u64));
        memcpy((*dst).deconLine, (*src).deconLine, slotCount * sizeof(u32));
        memcpy((*dst).unreadStore, (*src).unreadStore, slotCount * sizeof(u8));
        memcpy((*dst).escaped, (*src).escaped, slotCount * sizeof(u8));
        memcpy((*dst).ival, (*src).ival, slotCount * sizeof(VexInterval));
        memcpy((*dst).sliceLen, (*src).sliceLen, slotCount * sizeof(VexInterval));
    }
}

static bool VexDoctor_joinInto(readonly VexDocMethodCtx *mc, VexDocState *dst,
                               readonly VexDocState *incoming, bytes slotCount, bool widen)
{
    if (!(*incoming).reachable) {
        return false;
    }
    if (!(*dst).reachable) {
        VexDoctor_copyState(dst, incoming, slotCount);
        return true;
    }
    bool changed = false;
    for (bytes i = 0u; i < slotCount; i++) {
        VexLiveness jl = VexDoctor_joinLiveness((*dst).live[i], (*incoming).live[i]);
        if (jl != (*dst).live[i]) {
            (*dst).live[i] = jl;
            changed = true;
        }
        VexNullState jn = VexDoctor_joinNull((*dst).nullSt[i], (*incoming).nullSt[i]);
        if (jn != (*dst).nullSt[i]) {
            (*dst).nullSt[i] = jn;
            changed = true;
        }
        u64 ja = (*dst).aliasMask[i] | (*incoming).aliasMask[i];
        if (ja != (*dst).aliasMask[i]) {
            (*dst).aliasMask[i] = ja;
            changed = true;
        }
        u64 jb = (*dst).borrowMask[i] | (*incoming).borrowMask[i];
        if (jb != (*dst).borrowMask[i]) {
            (*dst).borrowMask[i] = jb;
            changed = true;
        }
        u8 ju = ((*dst).unreadStore[i] != 0u && (*incoming).unreadStore[i] != 0u) ? 1u : 0u;
        if (ju != (*dst).unreadStore[i]) {
            (*dst).unreadStore[i] = ju;
            changed = true;
        }
        u8 je = ((*dst).escaped[i] != 0u || (*incoming).escaped[i] != 0u) ? 1u : 0u;
        if (je != (*dst).escaped[i]) {
            (*dst).escaped[i] = je;
            changed = true;
        }
        if ((*dst).deconLine[i] == 0u && (*incoming).deconLine[i] != 0u) {
            (*dst).deconLine[i] = (*incoming).deconLine[i];
            changed = true;
        }
        VexInterval ji = VexDoctor_joinInterval((*dst).ival[i], (*incoming).ival[i], widen,
                                                (*mc).slots[i].typeLo, (*mc).slots[i].typeHi);
        if (ji.hasRange != (*dst).ival[i].hasRange || ji.lo != (*dst).ival[i].lo || ji.hi != (*dst).ival[i].hi) {
            (*dst).ival[i] = ji;
            changed = true;
        }
        VexInterval js = VexDoctor_joinInterval((*dst).sliceLen[i], (*incoming).sliceLen[i], widen, 0LL, LLONG_MAX);
        if (js.hasRange != (*dst).sliceLen[i].hasRange || js.lo != (*dst).sliceLen[i].lo || js.hi != (*dst).sliceLen[i].hi) {
            (*dst).sliceLen[i] = js;
            changed = true;
        }
    }
    return changed;
}

static bool VexDoctor_analyzeMethod(readonly VexOverseer *ov, readonly VexFile *f,
                                    readonly VexMethod *meth)
{
    VexDocMethodCtx mc;
    memset(&mc, 0, sizeof(VexDocMethodCtx));
    mc.ov = ov;
    mc.arena = (*ov).arena;
    mc.file = f;
    mc.method = meth;

    for (bytes p = 0u; p < (*meth).paramCount; p++) {
        if ((*meth).params[p].name.len > 0u) {
            VexStr pty = (*meth).params[p].typeName;
            bool psl = (*meth).params[p].isSlice;
            if ((*meth).params[p].isVariadic && pty.len == 0u) {
                pty = VexStr_fromC("string");
                psl = true;
            }
            bytes pidx = VexDoctor_addSlot(&mc, (*meth).params[p].name, pty, psl,
                                           false, (*meth).params[p].isNotNull, false);
            mc.slots[pidx].isParam = true;
        }
    }
    VexDoctor_collectSlotsStmts(&mc, (*meth).body, (*meth).bodyCount);

    VexCfg cfg = VexDoctor_buildCfg((*ov).arena, (*meth).body, (*meth).bodyCount);
    VexDocState *inStates = (VexDocState*) VexCompilerArena_alloc(
        (*ov).arena, cfg.blockCount * sizeof(VexDocState));
    for (bytes b = 0u; b < cfg.blockCount; b++) {
        VexDoctor_initState((*ov).arena, &inStates[b], mc.slotCount);
    }

    inStates[cfg.entryBlock].reachable = true;
    for (bytes s = 0u; s < mc.slotCount; s++) {
        if (mc.slots[s].isParam || mc.slots[s].isSelfField) {
            inStates[cfg.entryBlock].live[s] = VEX_LIVENESS_ALIVE;
            inStates[cfg.entryBlock].nullSt[s] = mc.slots[s].isMaybe ? VEX_NULL_MAYBE_NULL : VEX_NULL_NON_NULL;
        }
    }

    VexDocState work;
    VexDoctor_initState((*ov).arena, &work, mc.slotCount);
    VexDocState edgeWork;
    VexDoctor_initState((*ov).arena, &edgeWork, mc.slotCount);

    bool changed = true;
    u32 maxIters = (u32) (cfg.blockCount * 4u + 8u);
    for (u32 iter = 0u; changed && iter < maxIters; iter++) {
        changed = false;
        for (bytes b = 0u; b < cfg.blockCount; b++) {
            if (!inStates[b].reachable) {
                continue;
            }
            VexDoctor_copyState(&work, &inStates[b], mc.slotCount);
            readonly VexCfgBlock *blk = &cfg.blocks[b];
            for (bytes si = 0u; si < (*blk).stmtCount; si++) {
                VexDoctor_transferStmt(&mc, &work, (*blk).stmts[si], false);
            }
            if ((*blk).stepExpr && (*(*blk).stepExpr).kind == VEX_EXPR_POSTFIX &&
                (*(*blk).stepExpr).as.postfix.operand &&
                (*(*(*blk).stepExpr).as.postfix.operand).kind == VEX_EXPR_IDENT) {
                bytes idx = VexDoctor_findSlot(&mc, (*(*(*blk).stepExpr).as.postfix.operand).as.lit, false);
                if (idx != (bytes) -1 && mc.slots[idx].isInt && work.ival[idx].hasRange) {
                    if ((*(*blk).stepExpr).as.postfix.op == VEX_TOK_PLUS_PLUS && work.ival[idx].hi < LLONG_MAX) {
                        work.ival[idx].lo = work.ival[idx].lo + 1LL;
                        work.ival[idx].hi = work.ival[idx].hi + 1LL;
                    } else if ((*(*blk).stepExpr).as.postfix.op == VEX_TOK_MINUS_MINUS && work.ival[idx].lo > LLONG_MIN) {
                        work.ival[idx].lo = work.ival[idx].lo - 1LL;
                        work.ival[idx].hi = work.ival[idx].hi - 1LL;
                    }
                }
            }
            for (bytes ei = 0u; ei < (*blk).edgeCount; ei++) {
                u32 tgt = (*blk).edges[ei].targetBlock;
                bool isBackEdge = (*blk).edges[ei].kind == VEX_EDGE_CONTINUE;
                VexDoctor_copyState(&edgeWork, &work, mc.slotCount);
                if ((*blk).hasBranchCond) {
                    if (tgt == (*blk).trueTarget) {
                        VexDoctor_refineNullBranch(&mc, &edgeWork, (*blk).branchCond, true);
                    } else if (tgt == (*blk).falseTarget) {
                        VexDoctor_refineNullBranch(&mc, &edgeWork, (*blk).branchCond, false);
                    }
                }
                if (VexDoctor_joinInto(&mc, &inStates[tgt], &edgeWork, mc.slotCount, isBackEdge)) {
                    changed = true;
                }
            }
        }
    }

    for (bytes b = 0u; b < cfg.blockCount; b++) {
        if (!inStates[b].reachable) {
            continue;
        }
        VexDoctor_copyState(&work, &inStates[b], mc.slotCount);
        readonly VexCfgBlock *blk = &cfg.blocks[b];
        for (bytes si = 0u; si < (*blk).stmtCount; si++) {
            VexDoctor_transferStmt(&mc, &work, (*blk).stmts[si], true);
        }
        if ((*blk).stepExpr) {
            VexDoctor_checkExprUse(&mc, &work, (*blk).stepExpr, true);
        }
        if ((*blk).edgeCount == 0u) {
            VexDoctor_checkLeaksAtExit(&mc, &work);
        }
    }

    return !mc.hadError;
}

bool vex_doctor_check(readonly VexOverseer *ov)
{
    if (!ov) {
        return false;
    }
    bool ok = true;
    for (bytes fi = 0u; fi < (*ov).fileCount; fi++) {
        readonly VexFile *f = &(*ov).files[fi];
        for (bytes mi = 0u; mi < (*f).methodCount; mi++) {
            readonly VexMethod *m = &(*f).methods[mi];
            if ((*m).isIntrinsic || (*m).isAbstract) {
                continue;
            }
            if (!VexDoctor_analyzeMethod(ov, f, m)) {
                ok = false;
            }
        }
    }
    return ok;
}
