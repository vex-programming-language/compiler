#ifndef VEX_INSTANCE_PRIMITIVE_H
#define VEX_INSTANCE_PRIMITIVE_H

#include "base/base.h"

/**
 * Declarative row for a built-in vexlang primitive, vector, color, or matrix type.
 *
 * string name          - vexlang type name
 * string canonicalName - canonical equivalent type name (e.g. "u64" for "bytes")
 * string cType         - emitted C23 typedef or type spelling
 * string msl           - emitted Metal Shading Language type spelling
 * string glsl          - emitted GLSL type spelling
 * u32    flags         - VEX_PRIM_* classification bitmask
 * u16    bitWidth      - integer bit width (0 for non-integer types)
 * u16    byteSize      - exact size in bytes on 64-bit target (used by substrate)
 * u16    alignBytes    - natural alignment in bytes on 64-bit target
 * i64    minVal        - signed lower bound for integer domain proofs
 * i64    maxVal        - signed upper bound for integer domain proofs (clamped to INT64_MAX)
 */
typedef struct PrimitiveRule {
    string name;
    string canonicalName;
    string cType;
    string msl;
    string glsl;
    u32    flags;
    u16    bitWidth;
    u16    byteSize;
    u16    alignBytes;
    i64    minVal;
    i64    maxVal;
} PrimitiveRule;

extern readonly PrimitiveRule PRIMITIVE_TABLE[];
extern readonly bytes         PRIMITIVE_TABLE_COUNT;

/**
 * Looks up a PrimitiveRule by vexlang type name.
 * @param name type name slice
 * @return pointer to PrimitiveRule, or nullptr if not a built-in primitive
 */
readonly PrimitiveRule *Primitive_find(VexStr name);

/**
 * Returns the canonical equivalent type name for a primitive (or name itself if non-primitive).
 * @param name type name slice
 * @return canonical type name slice (e.g. "bytes" maps to "u64")
 */
VexStr Primitive_canonicalName(VexStr name);

/**
 * Returns true when two type names resolve to the exact same canonical primitive (e.g. bytes == u64).
 * @param a first type name slice
 * @param b second type name slice
 * @return true when equivalent built-in types
 */
bool Primitive_areEquivalent(VexStr a, VexStr b);

/**
 * Returns the byte size of a built-in primitive type (0 if unknown).
 * @param name type name slice
 * @return size in bytes
 */
bytes Primitive_byteSize(VexStr name);

/**
 * Returns the natural alignment of a built-in primitive type (0 if unknown).
 * @param name type name slice
 * @return alignment in bytes
 */
bytes Primitive_alignBytes(VexStr name);

/**
 * Returns the static integer domain [outMin, outMax] for a built-in integer type.
 * @param name   type name slice
 * @param outMin receives lower bound
 * @param outMax receives upper bound
 * @return true if name is a bounded integer primitive
 */
bool Primitive_intBounds(VexStr name, i64 *outMin, i64 *outMax);

#endif
