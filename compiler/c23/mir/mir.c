#include "mir/mir.h"

#include <stdint.h>
#include <string.h>

/**
 * Computes a 64-bit hash for a (node pointer, check kind) pair.
 * @param node AST pointer key
 * @param kind check obligation kind
 * @return mixed 64-bit hash value
 */
static u64 VexMir_hashKey(const void * node, VexMirCheckKind kind)
{
    u64 h = (u64) (uintptr_t) node;
    h ^= (u64) kind * 0x9E3779B97F4A7C15ULL;
    h ^= h >> 33u;
    h *= 0xFF51AFD7ED558CCDULL;
    h ^= h >> 33u;
    h *= 0xC4CEB9FE1A85EC53ULL;
    h ^= h >> 33u;
    return h;
}

/**
 * Combines two proof verdicts conservatively so any non-SAFE verdict wins over SAFE.
 * @param existing previously recorded proof state
 * @param incoming newly computed proof state
 * @return conservative merged proof state
 */
static VexMirProofState VexMir_mergeProof(VexMirProofState existing, VexMirProofState incoming)
{
    if (existing == VEX_PROOF_ERROR || incoming == VEX_PROOF_ERROR) {
        return VEX_PROOF_ERROR;
    }
    if (existing == VEX_PROOF_ASSERT_TRAPPED || incoming == VEX_PROOF_ASSERT_TRAPPED) {
        return VEX_PROOF_ASSERT_TRAPPED;
    }
    if (existing == VEX_PROOF_UNPROVED || incoming == VEX_PROOF_UNPROVED) {
        return VEX_PROOF_UNPROVED;
    }
    return VEX_PROOF_SAFE;
}

/**
 * Grows and rehashes the open-addressing proof lookup table.
 * @param prog    MIR program container
 * @param nextCap new power-of-two table capacity
 */
static fn VexMir_rehash(VexMirProgram *prog, bytes nextCap)
{
    VexMirProofEntry *oldTable = (*prog).table;
    bytes oldCap = (*prog).tableCap;
    VexMirProofEntry *newTable = (VexMirProofEntry*) VexCompilerArena_alloc(
        (*prog).arena, nextCap * sizeof(VexMirProofEntry));
    memset(newTable, 0, nextCap * sizeof(VexMirProofEntry));

    bytes mask = nextCap - 1u;
    for (bytes i = 0u; i < oldCap; i++) {
        if (!oldTable[i].occupied) {
            continue;
        }
        bytes slot = (bytes) (VexMir_hashKey(oldTable[i].node, oldTable[i].kind) & (u64) mask);
        while (newTable[slot].occupied) {
            slot = (slot + 1u) & mask;
        }
        newTable[slot] = oldTable[i];
    }

    (*prog).table = newTable;
    (*prog).tableCap = nextCap;
}

fn vex_mir_init(VexMirProgram *prog, VexCompilerArena *arena)
{
    if (!prog) {
        return;
    }
    memset(prog, 0, sizeof(VexMirProgram));
    (*prog).arena = arena;
}

VexMirMethod *vex_mir_add_method(VexMirProgram *prog, readonly VexFile *file,
                                 readonly VexMethod *method, VexCfg cfg, bool isAssert)
{
    if (!prog || !(*prog).arena) {
        return nullptr;
    }
    if ((*prog).methodCount >= (*prog).methodCap) {
        bytes nextCap = (*prog).methodCap == 0u ? 32u : (*prog).methodCap * 2u;
        (*prog).methods = (VexMirMethod*) VexCompilerArena_grow(
            (*prog).arena, (*prog).methods,
            (*prog).methodCap * sizeof(VexMirMethod),
            nextCap * sizeof(VexMirMethod));
        (*prog).methodCap = nextCap;
    }
    VexMirMethod *mm = &(*prog).methods[(*prog).methodCount];
    memset(mm, 0, sizeof(VexMirMethod));
    (*mm).file = file;
    (*mm).method = method;
    (*mm).cfg = cfg;
    (*mm).isAssert = isAssert;
    (*prog).methodCount = (*prog).methodCount + 1u;
    return mm;
}

fn vex_mir_record_proof(VexMirProgram *prog, VexMirMethod *mm,
                        const void * node, VexMirCheckKind kind,
                        VexMirProofState state, u32 blockId, u32 line, u32 col)
{
    if (!prog || !(*prog).arena || !node) {
        return;
    }
    if (mm) {
        if ((*mm).checkCount >= (*mm).checkCap) {
            bytes nextCap = (*mm).checkCap == 0u ? 8u : (*mm).checkCap * 2u;
            (*mm).checks = (VexMirCheckOp*) VexCompilerArena_grow(
                (*prog).arena, (*mm).checks,
                (*mm).checkCap * sizeof(VexMirCheckOp),
                nextCap * sizeof(VexMirCheckOp));
            (*mm).checkCap = nextCap;
        }
        VexMirCheckOp *op = &(*mm).checks[(*mm).checkCount];
        (*op).kind = kind;
        (*op).proof = state;
        (*op).node = node;
        (*op).blockId = blockId;
        (*op).line = line;
        (*op).col = col;
        (*mm).checkCount = (*mm).checkCount + 1u;
    }

    if ((*prog).tableCap == 0u) {
        VexMir_rehash(prog, 256u);
    } else if (((*prog).tableCount + 1u) * 2u >= (*prog).tableCap) {
        VexMir_rehash(prog, (*prog).tableCap * 2u);
    }

    bytes mask = (*prog).tableCap - 1u;
    bytes slot = (bytes) (VexMir_hashKey(node, kind) & (u64) mask);
    while ((*prog).table[slot].occupied) {
        if ((*prog).table[slot].node == node && (*prog).table[slot].kind == kind) {
            (*prog).table[slot].proof = VexMir_mergeProof((*prog).table[slot].proof, state);
            return;
        }
        slot = (slot + 1u) & mask;
    }
    (*prog).table[slot].node = node;
    (*prog).table[slot].kind = kind;
    (*prog).table[slot].proof = state;
    (*prog).table[slot].occupied = true;
    (*prog).tableCount = (*prog).tableCount + 1u;
}

VexMirProofState vex_mir_lookup_proof(readonly VexMirProgram *prog,
                                      const void * node, VexMirCheckKind kind)
{
    if (!prog || !(*prog).table || (*prog).tableCap == 0u || !node) {
        return VEX_PROOF_UNPROVED;
    }
    bytes mask = (*prog).tableCap - 1u;
    bytes slot = (bytes) (VexMir_hashKey(node, kind) & (u64) mask);
    for (bytes probe = 0u; probe < (*prog).tableCap; probe++) {
        readonly VexMirProofEntry *e = &(*prog).table[slot];
        if (!(*e).occupied) {
            return VEX_PROOF_UNPROVED;
        }
        if ((*e).node == node && (*e).kind == kind) {
            return (*e).proof;
        }
        slot = (slot + 1u) & mask;
    }
    return VEX_PROOF_UNPROVED;
}
