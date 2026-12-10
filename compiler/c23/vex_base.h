#ifndef VEXLANG_BASE_H
#define VEXLANG_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int8_t       i8;
typedef int16_t      i16;
typedef int32_t      i32;
typedef int64_t      i64;
typedef uint8_t      u8;
typedef uint16_t     u16;
typedef uint32_t     u32;
typedef uint64_t     u64;
typedef float        f32;
typedef double       f64;
typedef size_t       bytes;
typedef const char  *string;
typedef void        *any;

#define fn       void
#define readonly const
#define discard  void

#define VEXC_ARENA_CAP (8u * 1024u * 1024u)

/**
 * Borrowed non-owning UTF-8 slice into a source buffer.
 * @field data pointer to first byte
 * @field len  byte length of slice
 */
typedef struct VexStr {
    string data;
    bytes  len;
} VexStr;

static inline VexStr VexStr_fromParts(string data, bytes len)
{
    VexStr s;
    s.data = data ? data : "";
    s.len = data ? len : 0u;
    return s;
}

#include "vex_diag_gen.h"

/**
 * Single heap slab inside a growable VexCompilerArena.
 * @field base   slab bytes
 * @field offset current bump offset
 * @field cap    slab capacity in bytes
 * @field next   previous slab in chain
 */
typedef struct VexCompilerSlab {
    u8                     *base;
    bytes                   offset;
    bytes                   cap;
    struct VexCompilerSlab *next;
} VexCompilerSlab;

/**
 * Growable bump-pointer compiler arena backing all AST, token, and checker allocations.
 * @field head current active slab
 */
typedef struct VexCompilerArena {
    VexCompilerSlab *head;
} VexCompilerArena;

static inline VexStr VexStr_fromC(string c)
{
    VexStr s;
    s.data = c ? c : "";
    s.len = c ? strlen(c) : 0u;
    return s;
}

static inline bool VexStr_equals(VexStr a, VexStr b)
{
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0u) {
        return true;
    }
    return memcmp(a.data, b.data, a.len) == 0;
}

static inline bool VexStr_equalsC(VexStr a, string c)
{
    if (!c) {
        return a.len == 0u;
    }
    bytes clen = strlen(c);
    if (a.len != clen) {
        return false;
    }
    if (clen == 0u) {
        return true;
    }
    return memcmp(a.data, c, clen) == 0;
}

static inline VexCompilerSlab *VexCompilerSlab_new(bytes cap)
{
    VexCompilerSlab *slab = (VexCompilerSlab*) calloc(1u, sizeof(VexCompilerSlab));
    if (!slab) {
        return nullptr;
    }
    u8 *mem = (u8*) calloc(1u, cap);
    if (!mem) {
        free(slab);
        return nullptr;
    }
    (*slab).base = mem;
    (*slab).offset = 0u;
    (*slab).cap = cap;
    (*slab).next = nullptr;
    return slab;
}

static inline bool VexCompilerArena_init(VexCompilerArena *arena, bytes cap)
{
    if (!arena) {
        return false;
    }
    bytes resolved = cap > 0u ? cap : VEXC_ARENA_CAP;
    (*arena).head = VexCompilerSlab_new(resolved);
    return (*arena).head != nullptr;
}

static inline fn VexCompilerArena_destroy(VexCompilerArena *arena)
{
    if (!arena) {
        return;
    }
    VexCompilerSlab *cur = (*arena).head;
    while (cur) {
        VexCompilerSlab *next = (*cur).next;
        if ((*cur).base) {
            free((*cur).base);
        }
        free(cur);
        cur = next;
    }
    (*arena).head = nullptr;
}

static inline any VexCompilerArena_alloc(VexCompilerArena *arena, bytes sz)
{
    if (!arena) {
        return nullptr;
    }
    if (!(*arena).head && !VexCompilerArena_init(arena, VEXC_ARENA_CAP)) {
        return nullptr;
    }
    VexCompilerSlab *cur = (*arena).head;
    if ((*cur).offset > SIZE_MAX - 15u) {
        vex_err_internal_compiler_arena_offset_overflow();
        abort();
    }
    bytes aligned = ((*cur).offset + 15u) & ~(bytes) 15u;
    if (aligned > (*cur).cap || sz > (*cur).cap - aligned) {
        if (sz > SIZE_MAX - 64u) {
            vex_err_internal_compiler_arena_allocation_size_overflow((bytes)(sz));
            abort();
        }
        bytes nextCap = ((*cur).cap <= SIZE_MAX / 2u) ? ((*cur).cap * 2u) : SIZE_MAX;
        if (nextCap < sz + 64u) {
            nextCap = sz + 64u;
        }
        VexCompilerSlab *fresh = VexCompilerSlab_new(nextCap);
        if (!fresh) {
            vex_err_internal_compiler_arena_out_memory_need((bytes)(sz));
            abort();
        }
        (*fresh).next = cur;
        (*arena).head = fresh;
        cur = fresh;
        aligned = 0u;
    }
    any ptr = (*cur).base + aligned;
    memset(ptr, 0, sz);
    (*cur).offset = aligned + sz;
    return ptr;
}

static inline any VexCompilerArena_grow(VexCompilerArena *arena, any oldPtr, bytes oldBytes, bytes newBytes)
{
    any next = VexCompilerArena_alloc(arena, newBytes);
    if (!next) {
        return nullptr;
    }
    if (oldPtr && oldBytes > 0u) {
        bytes copyBytes = oldBytes < newBytes ? oldBytes : newBytes;
        memcpy(next, oldPtr, copyBytes);
    }
    return next;
}

static inline string VexStr_dupC(VexCompilerArena *arena, VexStr s)
{
    if (s.len == SIZE_MAX) {
        vex_err_internal_string_length_overflow();
        abort();
    }

    char* buf = VexCompilerArena_alloc(arena, s.len + 1u);
    if (!buf) {
        return nullptr;
    }
    if (s.len > 0u) {
        memcpy(buf, s.data, s.len);
    }
    buf[s.len] = '\0';
    return buf;
}

#endif
