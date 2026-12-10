#ifndef VEX_PARSE_H
#define VEX_PARSE_H

#include "vex_ast.h"

#define VEX_MAX_PARSE_DEPTH 256u

/**
 * Recursive-descent parser cursor state.
 */
typedef struct VexParser {
    VexCompilerArena  *arena;
    readonly VexToken *tokens;
    bytes              count;
    bytes              pos;
    u32                depth;
    u32                nextLambdaId;
    string             filename;
    bool               hadError;
} VexParser;

bool vex_parse_file(VexCompilerArena *arena, readonly VexTokenList *tokens,
                    string filename, string source, VexFile *out);
fn vex_file_dump_ast(readonly VexFile *file);

#endif
