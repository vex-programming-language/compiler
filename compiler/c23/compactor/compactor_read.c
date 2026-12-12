#include "compactor/compactor.h"

static u8 VexCompRead_u8(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 1u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u8 v = (*rd).data[(*rd).pos];
    (*rd).pos = (*rd).pos + 1u;
    return v;
}

static u16 VexCompRead_u16(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 2u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u16 v = (u16) ((u16) (*rd).data[(*rd).pos] | ((u16) (*rd).data[(*rd).pos + 1u] << 8u));
    (*rd).pos = (*rd).pos + 2u;
    return v;
}

static u32 VexCompRead_u32(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 4u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u32 v = 0u;
    for (u32 i = 0u; i < 4u; i++) {
        v = v | ((u32) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 4u;
    return v;
}

static u64 VexCompRead_u64(VexCompReader *rd)
{
    if ((*rd).hadError || (*rd).pos + 8u > (*rd).len) {
        (*rd).hadError = true;
        return 0u;
    }
    u64 v = 0u;
    for (u32 i = 0u; i < 8u; i++) {
        v = v | ((u64) (*rd).data[(*rd).pos + i] << (i * 8u));
    }
    (*rd).pos = (*rd).pos + 8u;
    return v;
}

static VexStr VexCompRead_str(VexCompReader *rd)
{
    VexStr empty;
    empty.data = nullptr;
    empty.len = 0u;
    u32 n = VexCompRead_u32(rd);
    if ((*rd).hadError || n > (*rd).len - (*rd).pos) {
        (*rd).hadError = true;
        return empty;
    }
    char *buf = (char *) VexCompilerArena_alloc((*rd).arena, (bytes) n + 1u);
    if (n > 0u) {
        memcpy(buf, (*rd).data + (*rd).pos, (bytes) n);
    }
    buf[n] = '\0';
    (*rd).pos = (*rd).pos + (bytes) n;
    VexStr out;
    out.data = buf;
    out.len = (bytes) n;
    return out;
}

/**
 * Reads and validates a binary .vexc file into a VexCompUnit.
 * @param arena compiler arena
 * @param path  path to .vexc file
 * @param out   receives populated VexCompUnit
 * @return true when valid and loaded cleanly
 */
bool vex_compactor_read_file(VexCompilerArena *arena,
                             string path,
                             VexCompUnit *out)
{
    memset(out, 0, sizeof(VexCompUnit));
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        fprintf(stderr, "error: [VEXC]: cannot open '%s'\n", path);
        return false;
    }
    (discard) fseek(fp, 0, SEEK_END);
    i64 sz = ftell(fp);
    (discard) fseek(fp, 0, SEEK_SET);
    if (sz < 20) {
        fclose(fp);
        fprintf(stderr, "error: [VEXC]: '%s' is too small or corrupt\n", path);
        return false;
    }
    u8 *raw = (u8 *) VexCompilerArena_alloc(arena, (bytes) sz);
    bytes got = fread(raw, 1u, (bytes) sz, fp);
    fclose(fp);
    if (got != (bytes) sz) {
        fprintf(stderr, "error: [VEXC]: short read on '%s'\n", path);
        return false;
    }

    VexCompReader rd;
    memset(&rd, 0, sizeof(VexCompReader));
    rd.arena = arena;
    rd.data = raw;
    rd.len = (bytes) sz;

    u8 m0 = VexCompRead_u8(&rd);
    u8 m1 = VexCompRead_u8(&rd);
    u8 m2 = VexCompRead_u8(&rd);
    u8 m3 = VexCompRead_u8(&rd);
    if (m0 != (u8) VEX_COMP_MAGIC_0 || m1 != (u8) VEX_COMP_MAGIC_1 ||
        m2 != (u8) VEX_COMP_MAGIC_2 || m3 != (u8) VEX_COMP_MAGIC_3) {
        fprintf(stderr, "error: [VEXC]: invalid magic header in '%s' (expected 'VEXC')\n", path);
        return false;
    }

    (*out).versionMajor = VexCompRead_u16(&rd);
    (*out).versionMinor = VexCompRead_u16(&rd);
    if ((*out).versionMajor != VEX_COMP_VERSION_MAJOR) {
        fprintf(stderr, "error: [VEXC]: unsupported format version %u.%u in '%s'\n",
                (*out).versionMajor, (*out).versionMinor, path);
        return false;
    }
    (*out).flags = VexCompRead_u32(&rd);
    (*out).abiHash = VexCompRead_u64(&rd);
    (*out).className = VexCompRead_str(&rd);
    (*out).packageName = VexCompRead_str(&rd);
    (*out).symbolPrefix = VexCompRead_str(&rd);

    (*out).depCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).depCount > 4096u) {
        fprintf(stderr, "error: [VEXC]: corrupt deps table in '%s'\n", path);
        return false;
    }
    if ((*out).depCount > 0u) {
        (*out).deps = (VexCompDep *) VexCompilerArena_alloc(arena, (bytes) (*out).depCount * sizeof(VexCompDep));
        for (u32 i = 0u; i < (*out).depCount; i++) {
            (*out).deps[i].kind = VexCompRead_u8(&rd);
            (*out).deps[i].path = VexCompRead_str(&rd);
            (*out).deps[i].alias = VexCompRead_str(&rd);
            (*out).deps[i].targetPrefix = VexCompRead_str(&rd);
        }
    }

    (*out).nameCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).nameCount > 65535u) {
        fprintf(stderr, "error: [VEXC]: corrupt names table in '%s'\n", path);
        return false;
    }
    if ((*out).nameCount > 0u) {
        (*out).names = (VexCompNameEntry *) VexCompilerArena_alloc(
            arena, (bytes) (*out).nameCount * sizeof(VexCompNameEntry));
        for (u32 i = 0u; i < (*out).nameCount; i++) {
            (*out).names[i].kind = VexCompRead_u8(&rd);
            (*out).names[i].flags = VexCompRead_u8(&rd);
            (*out).names[i].auxA = VexCompRead_u16(&rd);
            (*out).names[i].auxB = VexCompRead_u16(&rd);
            (*out).names[i].text = VexCompRead_str(&rd);
        }
    }

    (*out).fieldCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).fieldCount > 4096u) {
        fprintf(stderr, "error: [VEXC]: corrupt fields table in '%s'\n", path);
        return false;
    }
    if ((*out).fieldCount > 0u) {
        (*out).fields = (VexCompField *) VexCompilerArena_alloc(
            arena, (bytes) (*out).fieldCount * sizeof(VexCompField));
        for (u32 i = 0u; i < (*out).fieldCount; i++) {
            (*out).fields[i].nameIdx = VexCompRead_u16(&rd);
            (*out).fields[i].typeIdx = VexCompRead_u16(&rd);
            u8 ff = VexCompRead_u8(&rd);
            (*out).fields[i].isSlice = (ff & 1u) != 0u;
            (*out).fields[i].isPrivate = (ff & 2u) != 0u;
            (*out).fields[i].isFinal = (ff & 4u) != 0u;
            if ((*out).fields[i].nameIdx >= (*out).nameCount || (*out).fields[i].typeIdx >= (*out).nameCount) {
                rd.hadError = true;
            }
        }
    }

    (*out).methodCount = VexCompRead_u32(&rd);
    if (rd.hadError || (*out).methodCount > 4096u) {
        fprintf(stderr, "error: [VEXC]: corrupt methods table in '%s'\n", path);
        return false;
    }
    if ((*out).methodCount > 0u) {
        (*out).methods = (VexCompMethod *) VexCompilerArena_alloc(
            arena, (bytes) (*out).methodCount * sizeof(VexCompMethod));
        for (u32 m = 0u; m < (*out).methodCount; m++) {
            VexCompMethod *cm = &(*out).methods[m];
            memset(cm, 0, sizeof(VexCompMethod));
            (*cm).nameIdx = VexCompRead_u16(&rd);
            (*cm).retTypeIdx = VexCompRead_u16(&rd);
            (*cm).retIsSlice = VexCompRead_u8(&rd) != 0u;
            (*cm).flags = VexCompRead_u32(&rd);
            (*cm).externAliasIdx = VexCompRead_u16(&rd);
            if ((*cm).nameIdx >= (*out).nameCount || (*cm).retTypeIdx >= (*out).nameCount) {
                rd.hadError = true;
            }

            (*cm).paramCount = VexCompRead_u16(&rd);
            if ((*cm).paramCount > 0u && !rd.hadError) {
                (*cm).params = (VexCompParam *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).paramCount * sizeof(VexCompParam));
                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    (*cm).params[p].nameIdx = VexCompRead_u16(&rd);
                    (*cm).params[p].typeIdx = VexCompRead_u16(&rd);
                    u8 pf = VexCompRead_u8(&rd);
                    (*cm).params[p].isSlice = (pf & 1u) != 0u;
                    (*cm).params[p].isSelf = (pf & 2u) != 0u;
                    if ((*cm).params[p].nameIdx >= (*out).nameCount || (*cm).params[p].typeIdx >= (*out).nameCount) {
                        rd.hadError = true;
                    }
                }
            }

            (*cm).regCount = VexCompRead_u16(&rd);
            if ((*cm).regCount > 0u && !rd.hadError) {
                (*cm).regTypes = (VexCompRegType *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).regCount * sizeof(VexCompRegType));
                for (u16 r = 0u; r < (*cm).regCount; r++) {
                    (*cm).regTypes[r].typeIdx = VexCompRead_u16(&rd);
                    (*cm).regTypes[r].isSlice = VexCompRead_u8(&rd) != 0u;
                    if ((*cm).regTypes[r].typeIdx >= (*out).nameCount) {
                        rd.hadError = true;
                    }
                }
            }

            (*cm).instrCount = VexCompRead_u32(&rd);
            if ((*cm).instrCount > 65536u) {
                rd.hadError = true;
            }
            if ((*cm).instrCount > 0u && !rd.hadError) {
                (*cm).instrs = (VexCompInstr *) VexCompilerArena_alloc(
                    arena, (bytes) (*cm).instrCount * sizeof(VexCompInstr));
                for (u32 k = 0u; k < (*cm).instrCount; k++) {
                    (*cm).instrs[k].op = VexCompRead_u8(&rd);
                    (*cm).instrs[k].flags = VexCompRead_u8(&rd);
                    (*cm).instrs[k].dst = VexCompRead_u16(&rd);
                    (*cm).instrs[k].a = VexCompRead_u16(&rd);
                    (*cm).instrs[k].b = VexCompRead_u16(&rd);
                    (*cm).instrs[k].c = VexCompRead_u16(&rd);
                    (*cm).instrs[k].d = VexCompRead_u16(&rd);
                    (*cm).instrs[k].imm = (i64) VexCompRead_u64(&rd);
                }
            }
        }
    }

    if (rd.hadError) {
        fprintf(stderr, "error: [VEXC]: truncated or malformed bytecode in '%s'\n", path);
        return false;
    }
    return true;
}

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
                               VexFile *out)
{
    memset(out, 0, sizeof(VexFile));
    (*out).filename = sourcePath;
    (*out).className = (*unit).className;
    (*out).packageName = (*unit).packageName;
    (*out).isFromVexc = true;
    (*out).vexcAlias = alias.len > 0u ? alias : (*unit).className;
    (*out).vexcSymbolPrefix = (*unit).symbolPrefix.len > 0u ? (*unit).symbolPrefix : (*unit).className;
    (*out).hasStruct = ((*unit).flags & VEX_CUNIT_HAS_STRUCT) != 0u;
    (*out).isScalar = ((*unit).flags & VEX_CUNIT_IS_SCALAR) != 0u;
    (*out).isFinal = ((*unit).flags & VEX_CUNIT_IS_FINAL) != 0u;
    (*out).isAbstract = ((*unit).flags & VEX_CUNIT_IS_ABSTRACT) != 0u;

    if ((*unit).fieldCount > 0u) {
        (*out).fields = (VexField *) VexCompilerArena_alloc(arena, (bytes) (*unit).fieldCount * sizeof(VexField));
        (*out).fieldCount = (bytes) (*unit).fieldCount;
        for (u32 i = 0u; i < (*unit).fieldCount; i++) {
            memset(&(*out).fields[i], 0, sizeof(VexField));
            (*out).fields[i].name = (*unit).names[(*unit).fields[i].nameIdx].text;
            (*out).fields[i].typeName = (*unit).names[(*unit).fields[i].typeIdx].text;
            (*out).fields[i].isSlice = (*unit).fields[i].isSlice;
            (*out).fields[i].isPrivate = (*unit).fields[i].isPrivate;
            (*out).fields[i].isPublic = !(*unit).fields[i].isPrivate;
            (*out).fields[i].isFinal = (*unit).fields[i].isFinal;
            (*out).fields[i].line = 1u;
        }
    }

    if ((*unit).methodCount > 0u) {
        (*out).methods = (VexMethod *) VexCompilerArena_alloc(arena, (bytes) (*unit).methodCount * sizeof(VexMethod));
        bytes mCount = 0u;
        for (u32 m = 0u; m < (*unit).methodCount; m++) {
            readonly VexCompMethod *cm = &(*unit).methods[m];
            if (((*cm).flags & VEX_CFN_PRIVATE) != 0u || ((*cm).flags & VEX_CFN_EXTERN) != 0u) {
                continue;
            }
            VexMethod *dm = &(*out).methods[mCount];
            memset(dm, 0, sizeof(VexMethod));
            (*dm).name = (*unit).names[(*cm).nameIdx].text;
            VexStr rty = (*unit).names[(*cm).retTypeIdx].text;
            if (!VexStr_equalsC(rty, "void")) {
                (*dm).returnType = rty;
            }
            (*dm).returnIsSlice = (*cm).retIsSlice;
            (*dm).isInternal = ((*cm).flags & VEX_CFN_INTERNAL) != 0u;
            (*dm).isConstruct = ((*cm).flags & VEX_CFN_CONSTRUCT) != 0u;
            (*dm).hasSelf = ((*cm).flags & VEX_CFN_HAS_SELF) != 0u;
            (*dm).line = 1u;
            if ((*cm).paramCount > 0u) {
                (*dm).params = (VexParam *) VexCompilerArena_alloc(arena, (bytes) (*cm).paramCount * sizeof(VexParam));
                (*dm).paramCount = (bytes) (*cm).paramCount;
                for (u16 p = 0u; p < (*cm).paramCount; p++) {
                    memset(&(*dm).params[p], 0, sizeof(VexParam));
                    (*dm).params[p].name = (*unit).names[(*cm).params[p].nameIdx].text;
                    (*dm).params[p].typeName = (*unit).names[(*cm).params[p].typeIdx].text;
                    (*dm).params[p].isSlice = (*cm).params[p].isSlice;
                    (*dm).params[p].isSelf = (*cm).params[p].isSelf;
                    (*dm).params[p].line = 1u;
                }
            }
            mCount = mCount + 1u;
        }
        (*out).methodCount = mCount;
    }
    return true;
}

static string VexComp_nameKindStr(u8 kind)
{
    switch (kind) {
        case VEX_CNAME_STR:       return "STR";
        case VEX_CNAME_TYPE:      return "TYPE";
        case VEX_CNAME_OBJ:       return "OBJ";
        case VEX_CNAME_FIELD:     return "FIELD";
        case VEX_CNAME_EXTERN_FN: return "EXTERN_FN";
        case VEX_CNAME_FN:        return "FN";
        default:                  return "UNK";
    }
}

static string VexComp_opName(u8 op)
{
    switch (op) {
        case VEX_OP_NOP:          return "NOP";
        case VEX_OP_CONST_I64:    return "CONST_I64";
        case VEX_OP_CONST_F64:    return "CONST_F64";
        case VEX_OP_CONST_STR:    return "CONST_STR";
        case VEX_OP_CONST_BOOL:   return "CONST_BOOL";
        case VEX_OP_CONST_NULL:   return "CONST_NULL";
        case VEX_OP_MOV:          return "MOV";
        case VEX_OP_ADD:          return "ADD";
        case VEX_OP_SUB:          return "SUB";
        case VEX_OP_MUL:          return "MUL";
        case VEX_OP_DIV:          return "DIV";
        case VEX_OP_MOD:          return "MOD";
        case VEX_OP_BAND:         return "BAND";
        case VEX_OP_BOR:          return "BOR";
        case VEX_OP_BXOR:         return "BXOR";
        case VEX_OP_SHL:          return "SHL";
        case VEX_OP_SHR:          return "SHR";
        case VEX_OP_NEG:          return "NEG";
        case VEX_OP_NOT:          return "NOT";
        case VEX_OP_BNOT:         return "BNOT";
        case VEX_OP_CMP_EQ:       return "CMP_EQ";
        case VEX_OP_CMP_NEQ:      return "CMP_NEQ";
        case VEX_OP_CMP_LT:       return "CMP_LT";
        case VEX_OP_CMP_LTE:      return "CMP_LTE";
        case VEX_OP_CMP_GT:       return "CMP_GT";
        case VEX_OP_CMP_GTE:      return "CMP_GTE";
        case VEX_OP_AND:          return "AND";
        case VEX_OP_OR:           return "OR";
        case VEX_OP_CAST:         return "CAST";
        case VEX_OP_BITCAST:      return "BITCAST";
        case VEX_OP_GET_FIELD:    return "GET_FIELD";
        case VEX_OP_SET_FIELD:    return "SET_FIELD";
        case VEX_OP_CALL_LOCAL:   return "CALL_LOCAL";
        case VEX_OP_CALL_EXTERN:  return "CALL_EXTERN";
        case VEX_OP_CALL_CLASS:   return "CALL_CLASS";
        case VEX_OP_CALL_BUILTIN: return "CALL_BUILTIN";
        case VEX_OP_ARG:          return "ARG";
        case VEX_OP_LABEL:        return "LABEL";
        case VEX_OP_JMP:          return "JMP";
        case VEX_OP_BR_IF_FALSE:  return "BR_IF_FALSE";
        case VEX_OP_RET:          return "RET";
        case VEX_OP_RET_VOID:     return "RET_VOID";
        default:                  return "OP_UNK";
    }
}

/**
 * Prints a human-readable disassembly of a VexCompUnit (class, deps, names, opcodes).
 * @param unit loaded VexCompUnit
 * @param out  destination stream
 */
fn vex_compactor_dump(readonly VexCompUnit *unit, FILE *out)
{
    fprintf(out, "class: \"%.*s\" (package: \"%.*s\", prefix: \"%.*s\", abi: 0x%016llx, v%u.%u)\n",
            (i32) (*unit).className.len, (*unit).className.data ? (*unit).className.data : "",
            (i32) (*unit).packageName.len, (*unit).packageName.data ? (*unit).packageName.data : "",
            (i32) (*unit).symbolPrefix.len, (*unit).symbolPrefix.data ? (*unit).symbolPrefix.data : "",
            (unsigned long long) (*unit).abiHash,
            (*unit).versionMajor, (*unit).versionMinor);

    fprintf(out, "\ndeps:\n");
    if ((*unit).depCount == 0u) {
        fprintf(out, "  (none)\n");
    } else {
        for (u32 i = 0u; i < (*unit).depCount; i++) {
            string dk = (*unit).deps[i].kind == (u8) VEX_CDEP_VEXC
                            ? "vexc"
                            : ((*unit).deps[i].kind == (u8) VEX_CDEP_SHIM ? "shim" : "foreign");
            fprintf(out, "  #%u %-7s \"%.*s\"",
                    i, dk, (i32) (*unit).deps[i].path.len, (*unit).deps[i].path.data);
            if ((*unit).deps[i].alias.len > 0u) {
                fprintf(out, " :: %.*s", (i32) (*unit).deps[i].alias.len, (*unit).deps[i].alias.data);
            }
            fputc('\n', out);
        }
    }

    fprintf(out, "\nnames:\n");
    for (u32 i = 0u; i < (*unit).nameCount; i++) {
        fprintf(out, "  #%u %-9s \"%.*s\"\n",
                i, VexComp_nameKindStr((*unit).names[i].kind),
                (i32) (*unit).names[i].text.len,
                (*unit).names[i].text.data ? (*unit).names[i].text.data : "");
    }

    fprintf(out, "\nopcodes:\n");
    for (u32 m = 0u; m < (*unit).methodCount; m++) {
        readonly VexCompMethod *cm = &(*unit).methods[m];
        VexStr mname = (*unit).names[(*cm).nameIdx].text;
        VexStr rtype = (*unit).names[(*cm).retTypeIdx].text;
        fprintf(out, "  %s%.*s %.*s(",
                ((*cm).flags & VEX_CFN_EXTERN) != 0u ? "#extern " : "",
                (i32) rtype.len, rtype.data,
                (i32) mname.len, mname.data);
        for (u16 p = 0u; p < (*cm).paramCount; p++) {
            if (p > 0u) {
                fputs(", ", out);
            }
            VexStr pty = (*unit).names[(*cm).params[p].typeIdx].text;
            VexStr pnm = (*unit).names[(*cm).params[p].nameIdx].text;
            fprintf(out, "%.*s %.*s", (i32) pty.len, pty.data, (i32) pnm.len, pnm.data);
        }
        fprintf(out, ") [regs=%u, ops=%u]:\n", (*cm).regCount, (*cm).instrCount);
        for (u32 k = 0u; k < (*cm).instrCount; k++) {
            readonly VexCompInstr *ins = &(*cm).instrs[k];
            fprintf(out, "    %04u: %02x %04x %04x %04x  %-12s",
                    k, (*ins).op, (*ins).dst, (*ins).a, (*ins).b, VexComp_opName((*ins).op));
            if ((*ins).op == (u8) VEX_OP_CONST_I64) {
                fprintf(out, " r%u, %lld", (*ins).dst, (long long) (*ins).imm);
            } else if ((*ins).op == (u8) VEX_OP_CONST_STR && (*ins).a < (*unit).nameCount) {
                VexStr s = (*unit).names[(*ins).a].text;
                fprintf(out, " r%u, #%u (\"%.*s\")", (*ins).dst, (*ins).a, (i32) s.len, s.data);
            } else if ((*ins).op == (u8) VEX_OP_CALL_BUILTIN || (*ins).op == (u8) VEX_OP_CALL_CLASS) {
                VexStr on = (*ins).a < (*unit).nameCount ? (*unit).names[(*ins).a].text : VexStr_fromC("?");
                VexStr mn = (*ins).b < (*unit).nameCount ? (*unit).names[(*ins).b].text : VexStr_fromC("?");
                fprintf(out, " r%u, %.*s.%.*s(%u args)", (*ins).dst,
                        (i32) on.len, on.data, (i32) mn.len, mn.data, (*ins).d);
            } else if ((*ins).op == (u8) VEX_OP_CALL_LOCAL || (*ins).op == (u8) VEX_OP_CALL_EXTERN) {
                VexStr fnName = (*ins).a < (*unit).nameCount ? (*unit).names[(*ins).a].text : VexStr_fromC("?");
                fprintf(out, " r%u, %.*s(%u args)", (*ins).dst,
                        (i32) fnName.len, fnName.data, (*ins).c);
            } else if ((*ins).op == (u8) VEX_OP_ARG) {
                fprintf(out, " arg%u, r%u", (*ins).dst, (*ins).a);
            } else if ((*ins).op == (u8) VEX_OP_RET) {
                fprintf(out, " r%u", (*ins).a);
            } else if ((*ins).op == (u8) VEX_OP_LABEL || (*ins).op == (u8) VEX_OP_JMP) {
                fprintf(out, " L%u", (*ins).dst);
            } else if ((*ins).op == (u8) VEX_OP_BR_IF_FALSE) {
                fprintf(out, " r%u, L%u", (*ins).a, (*ins).dst);
            } else if ((*ins).op != (u8) VEX_OP_RET_VOID && (*ins).op != (u8) VEX_OP_NOP) {
                fprintf(out, " r%u, r%u, r%u", (*ins).dst, (*ins).a, (*ins).b);
            }
            fputc('\n', out);
        }
    }
}
