#ifndef VEX_COMPACTOR_H
#define VEX_COMPACTOR_H

#include "ast/ast.h"
#include "mir/mir.h"
#include "overseer/overseer.h"

#define VEX_COMP_MAGIC_0 'V'
#define VEX_COMP_MAGIC_1 'E'
#define VEX_COMP_MAGIC_2 'X'
#define VEX_COMP_MAGIC_3 'C'
#define VEX_COMP_VERSION_MAJOR 1u
#define VEX_COMP_VERSION_MINOR 0u

#define VEX_CUNIT_HAS_STRUCT  (1u << 0u)
#define VEX_CUNIT_IS_SCALAR   (1u << 1u)
#define VEX_CUNIT_IS_FINAL    (1u << 2u)
#define VEX_CUNIT_IS_ABSTRACT (1u << 3u)

#define VEX_CFN_PRIVATE     (1u << 0u)
#define VEX_CFN_INTERNAL    (1u << 1u)
#define VEX_CFN_EXTERN      (1u << 2u)
#define VEX_CFN_CONSTRUCT   (1u << 3u)
#define VEX_CFN_HAS_SELF    (1u << 4u)
#define VEX_CFN_NO_ALLOC    (1u << 5u)
#define VEX_CFN_PROVED_SAFE (1u << 6u)
#define VEX_CFN_INTRINSIC   (1u << 7u)

/**
 * Dependency entry kind stored in a .vexc deps table.
 */
typedef enum VexCompDepKind {
    VEX_CDEP_VEXC    = 0,
    VEX_CDEP_FOREIGN = 1,
    VEX_CDEP_SHIM    = 2
} VexCompDepKind;

/**
 * Entry kind in a .vexc flat names table.
 */
typedef enum VexCompNameKind {
    VEX_CNAME_STR       = 0,
    VEX_CNAME_TYPE      = 1,
    VEX_CNAME_OBJ       = 2,
    VEX_CNAME_FIELD     = 3,
    VEX_CNAME_EXTERN_FN = 4,
    VEX_CNAME_FN        = 5
} VexCompNameKind;

/**
 * Register / 3-address bytecode opcodes for .vexc method bodies.
 */
typedef enum VexCompOp {
    VEX_OP_NOP          = 0x00,
    VEX_OP_CONST_I64    = 0x01,
    VEX_OP_CONST_F64    = 0x02,
    VEX_OP_CONST_STR    = 0x03,
    VEX_OP_CONST_BOOL   = 0x04,
    VEX_OP_CONST_NULL   = 0x05,
    VEX_OP_MOV          = 0x06,

    VEX_OP_ADD          = 0x10,
    VEX_OP_SUB          = 0x11,
    VEX_OP_MUL          = 0x12,
    VEX_OP_DIV          = 0x13,
    VEX_OP_MOD          = 0x14,
    VEX_OP_BAND         = 0x15,
    VEX_OP_BOR          = 0x16,
    VEX_OP_BXOR         = 0x17,
    VEX_OP_SHL          = 0x18,
    VEX_OP_SHR          = 0x19,
    VEX_OP_NEG          = 0x1A,
    VEX_OP_NOT          = 0x1B,
    VEX_OP_BNOT         = 0x1C,

    VEX_OP_CMP_EQ       = 0x20,
    VEX_OP_CMP_NEQ      = 0x21,
    VEX_OP_CMP_LT       = 0x22,
    VEX_OP_CMP_LTE      = 0x23,
    VEX_OP_CMP_GT       = 0x24,
    VEX_OP_CMP_GTE      = 0x25,
    VEX_OP_AND          = 0x26,
    VEX_OP_OR           = 0x27,

    VEX_OP_CAST         = 0x30,
    VEX_OP_BITCAST      = 0x31,

    VEX_OP_GET_FIELD    = 0x40,
    VEX_OP_SET_FIELD    = 0x41,

    VEX_OP_CALL_LOCAL   = 0x50,
    VEX_OP_CALL_EXTERN  = 0x51,
    VEX_OP_CALL_CLASS   = 0x52,
    VEX_OP_CALL_BUILTIN = 0x53,
    VEX_OP_ARG          = 0x54,

    VEX_OP_LABEL        = 0x60,
    VEX_OP_JMP          = 0x61,
    VEX_OP_BR_IF_FALSE  = 0x62,

    VEX_OP_RET          = 0x70,
    VEX_OP_RET_VOID     = 0x71
} VexCompOp;

/**
 * Single dependency entry inside a .vexc unit.
 */
typedef struct VexCompDep {
    u8     kind;
    VexStr path;
    VexStr alias;
    VexStr targetPrefix;
} VexCompDep;

/**
 * Single indexed entry in the .vexc names table.
 */
typedef struct VexCompNameEntry {
    u8     kind;
    u8     flags;
    u16    auxA;
    u16    auxB;
    VexStr text;
} VexCompNameEntry;

/**
 * Struct field descriptor stored in a .vexc unit.
 */
typedef struct VexCompField {
    u16  nameIdx;
    u16  typeIdx;
    bool isSlice;
    bool isPrivate;
    bool isFinal;
} VexCompField;

/**
 * Method parameter descriptor stored in a .vexc unit.
 */
typedef struct VexCompParam {
    u16  nameIdx;
    u16  typeIdx;
    bool isSlice;
    bool isSelf;
} VexCompParam;

/**
 * Virtual register type descriptor inside a compacted method.
 */
typedef struct VexCompRegType {
    u16  typeIdx;
    bool isSlice;
} VexCompRegType;

/**
 * Single 3-address bytecode instruction.
 */
typedef struct VexCompInstr {
    u8  op;
    u8  flags;
    u16 dst;
    u16 a;
    u16 b;
    u16 c;
    u16 d;
    i64 imm;
} VexCompInstr;

/**
 * Compacted method descriptor and register bytecode stream.
 */
typedef struct VexCompMethod {
    u16             nameIdx;
    u16             retTypeIdx;
    bool            retIsSlice;
    u32             flags;
    u16             externAliasIdx;
    VexCompParam   *params;
    u16             paramCount;
    VexCompRegType *regTypes;
    u16             regCount;
    VexCompInstr   *instrs;
    u32             instrCount;
} VexCompMethod;

/**
 * Complete in-memory representation of a .vexc unit.
 */
typedef struct VexCompUnit {
    u16               versionMajor;
    u16               versionMinor;
    u32               flags;
    u64               abiHash;
    VexStr            className;
    VexStr            packageName;
    VexStr            symbolPrefix;
    VexCompDep       *deps;
    u32               depCount;
    VexCompNameEntry *names;
    u32               nameCount;
    VexCompField     *fields;
    u32               fieldCount;
    VexCompMethod    *methods;
    u32               methodCount;
} VexCompUnit;

/**
 * Growable byte buffer for binary .vexc serialization.
 */
typedef struct VexCompBuf {
    VexCompilerArena *arena;
    u8               *data;
    bytes             len;
    bytes             cap;
} VexCompBuf;

/**
 * Cursor for bounds-checked binary .vexc deserialization.
 */
typedef struct VexCompReader {
    VexCompilerArena *arena;
    const u8         *data;
    bytes             len;
    bytes             pos;
    bool              hadError;
} VexCompReader;

/**
 * Local variable to virtual register binding during AST-to-bytecode lowering.
 */
typedef struct VexCompLocal {
    VexStr name;
    u16    reg;
    u16    typeIdx;
    bool   isSlice;
} VexCompLocal;

/**
 * Per-method lowering state for AST-to-bytecode compaction.
 */
typedef struct VexCompLowerer {
    VexCompilerArena     *arena;
    readonly VexOverseer *ov;
    readonly VexFile     *file;
    VexCompUnit          *unit;
    u32                   nameCap;
    VexCompRegType       *regTypes;
    u16                   regCount;
    u16                   regCap;
    VexCompInstr         *instrs;
    u32                   instrCount;
    u32                   instrCap;
    VexCompLocal         *locals;
    bytes                 localCount;
    bytes                 localCap;
    u16                   nextLabel;
    u16                   breakLabel;
    u16                   continueLabel;
} VexCompLowerer;

/**
 * Packs a checked VexFile into a VexCompUnit (header, deps, names, opcodes).
 * @param arena compiler arena
 * @param ov    populated overseer state
 * @param mir   doctor MIR program (optional)
 * @param f     parsed and checked VexFile
 * @param out   receives populated VexCompUnit
 * @return true on success
 */
bool vex_compactor_pack_file(VexCompilerArena *arena,
                             readonly VexOverseer *ov,
                             readonly VexMirProgram *mir,
                             readonly VexFile *f,
                             VexCompUnit *out);

/**
 * Serializes a VexCompUnit to a binary .vexc file on disk.
 * @param arena   compiler arena for temporary buffer allocation
 * @param unit    compacted unit to serialize
 * @param outPath destination .vexc file path
 * @return true on success
 */
bool vex_compactor_write_file(VexCompilerArena *arena,
                              readonly VexCompUnit *unit,
                              string outPath);

/**
 * Reads and validates a binary .vexc file into a VexCompUnit.
 * @param arena compiler arena
 * @param path  path to .vexc file
 * @param out   receives populated VexCompUnit
 * @return true when valid and loaded cleanly
 */
bool vex_compactor_read_file(VexCompilerArena *arena,
                             string path,
                             VexCompUnit *out);

/**
 * Reconstructs a VexFile interface AST from a loaded VexCompUnit.
 * @param arena      compiler arena
 * @param unit       loaded VexCompUnit
 * @param sourcePath filesystem path of the .vexc file
 * @param alias      import alias (or empty to use className)
 * @param out        receives populated interface VexFile
 * @return true on success
 */
bool vex_compactor_to_vex_file(VexCompilerArena *arena,
                               readonly VexCompUnit *unit,
                               string sourcePath,
                               VexStr alias,
                               VexFile *out);

/**
 * Prints a human-readable disassembly of a VexCompUnit (class, deps, names, opcodes).
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_dump(readonly VexCompUnit *unit, FILE *out);

/**
 * Lowers a VexCompUnit into thin C23 header and source files in outDir.
 * @param unit     loaded VexCompUnit
 * @param outDir   destination directory for generated C23 files
 * @param emitMain true to emit C int main() if the unit defines static main()
 * @return true on success
 */
bool vex_compactor_emit_c(readonly VexCompUnit *unit, string outDir, bool emitMain);

/**
 * Lowers a VexCompUnit directly into Apple Silicon ARM64 macOS Mach-O assembly (.s).
 * @param unit     loaded VexCompUnit
 * @param out      destination output stream for generated ARM64 assembly
 * @param emitMain true to emit _main entry point if the unit defines static main()
 * @return true on success
 */
bool vex_compactor_emit_arm64_macos(readonly VexCompUnit *unit, FILE *out, bool emitMain);

#endif
