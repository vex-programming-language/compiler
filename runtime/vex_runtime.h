#ifndef VEXLANG_RUNTIME_H
#define VEXLANG_RUNTIME_H

#define VEX_RUNTIME_ABI 2

#include <math.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int8_t              i8;
typedef int16_t             i16;
typedef int32_t             i32;
typedef int64_t             i64;
typedef __int128            i128;
typedef uint8_t             u8;
typedef uint16_t            u16;
typedef uint32_t            u32;
typedef uint64_t            u64;
typedef unsigned __int128   u128;
typedef _Float16            f16;
#if defined(__FLT16_MANT_DIG__) && defined(__ARM_BF16_FORMAT_ALTERNATIVE) || defined(__clang__)
typedef __bf16              b16;
#else
typedef u16                 b16;
#endif
typedef float               f32;
typedef double              f64;
typedef size_t              bytes;
typedef char                utf8;
typedef const char         *str;
typedef const char         *string;

#define fn      void
#define final   const
#define atomic  _Atomic
#define discard void

typedef f32 vec2f __attribute__((ext_vector_type(2)));
typedef f32 vec3f __attribute__((ext_vector_type(3)));
typedef f32 vec4f __attribute__((ext_vector_type(4)));
typedef f64 vec2d __attribute__((ext_vector_type(2)));
typedef f64 vec3d __attribute__((ext_vector_type(3)));
typedef f64 vec4d __attribute__((ext_vector_type(4)));
typedef i32 vec2i __attribute__((ext_vector_type(2)));
typedef i32 vec3i __attribute__((ext_vector_type(3)));
typedef i32 vec4i __attribute__((ext_vector_type(4)));
typedef u32 vec2u __attribute__((ext_vector_type(2)));
typedef u32 vec3u __attribute__((ext_vector_type(3)));
typedef u32 vec4u __attribute__((ext_vector_type(4)));

/**
 * 2x2 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat2f {
    vec2f col[2];
} mat2f;

/**
 * 3x3 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat3f {
    vec3f col[3];
} mat3f;

/**
 * 4x4 single-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat4f {
    vec4f col[4];
} mat4f;

/**
 * 2x2 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat2d {
    vec2d col[2];
} mat2d;

/**
 * 3x3 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat3d {
    vec3d col[3];
} mat3d;

/**
 * 4x4 double-precision column-major matrix.
 * @field col column vectors
 */
typedef struct mat4d {
    vec4d col[4];
} mat4d;

/**
 * Runtime class metadata descriptor returned by Class.of(any).
 * @field name class name
 * @field size byte size of class instance
 */
typedef struct VexClass {
    string name;
    bytes  size;
} VexClass;

/**
 * Tagged dynamic value backing vex lang `any`.
 * @field cls runtime class descriptor (nullptr for naked any)
 * @field ptr object pointer or payload address
 */
typedef struct VexAny {
    const VexClass *cls;
    void           *ptr;
} VexAny;

typedef VexAny any;

/**
 * Mutable UTF-8 byte slice backing vex lang `chars`.
 * @field ptr mutable UTF-8 byte buffer (arena-backed, NUL-terminated)
 * @field len byte length excluding trailing NUL
 */
typedef struct VexChars {
    utf8  *ptr;
    bytes  len;
} VexChars;

#define VEX_SLICE_TYPEDEF(ElemType, SliceName) \
    typedef struct SliceName { \
        ElemType *ptr; \
        bytes     len; \
    } SliceName

VEX_SLICE_TYPEDEF(i8, VexSlice_i8);
VEX_SLICE_TYPEDEF(i16, VexSlice_i16);
VEX_SLICE_TYPEDEF(i32, VexSlice_i32);
VEX_SLICE_TYPEDEF(i64, VexSlice_i64);
VEX_SLICE_TYPEDEF(u8, VexSlice_u8);
VEX_SLICE_TYPEDEF(u16, VexSlice_u16);
VEX_SLICE_TYPEDEF(u32, VexSlice_u32);
VEX_SLICE_TYPEDEF(u64, VexSlice_u64);
VEX_SLICE_TYPEDEF(bytes, VexSlice_bytes);
VEX_SLICE_TYPEDEF(f32, VexSlice_f32);
VEX_SLICE_TYPEDEF(f64, VexSlice_f64);
VEX_SLICE_TYPEDEF(bool, VexSlice_bool);
VEX_SLICE_TYPEDEF(utf8, VexSlice_utf8);
VEX_SLICE_TYPEDEF(string, VexSlice_string);
VEX_SLICE_TYPEDEF(VexChars, VexSlice_chars);
VEX_SLICE_TYPEDEF(VexAny, VexSlice_any);

/**
 * Half-open integer range [min, max) used by Range.of(min, max).
 * @field min inclusive lower bound
 * @field max exclusive upper bound
 */
typedef struct VexRange {
    i64 min;
    i64 max;
} VexRange;

#define VEX_MEMORY_HEADER_SIZE  32u
#define VEX_MEMORY_PAYLOAD_ALIGN 32u
#define VEX_MEMORY_ALIGN_MASK   (VEX_MEMORY_PAYLOAD_ALIGN - 1u)
#define VEX_MEMORY_SUGAR_MASK   0xFFFF000000000000ULL
#define VEX_MEMORY_SUGAR_VALUE  0xBE6C000000000000ULL
#define VEX_FREED_SENTINEL      ((void*) (uintptr_t) 0xDEAD000000000020ULL)

#if defined(__APPLE__) && defined(__aarch64__)
#define VEX_PAGE_SIZE  16384u
#define VEX_PAGE_SHIFT 14u
#else
#define VEX_PAGE_SIZE  4096u
#define VEX_PAGE_SHIFT 12u
#endif

_Static_assert(VEX_MEMORY_PAYLOAD_ALIGN == 32u, "payload floor is 32 bytes");
_Static_assert((1u << VEX_PAGE_SHIFT) == VEX_PAGE_SIZE, "page shift must match page size");

/**
 * 32-byte allocation prefix header before every arena payload.
 * @field typeId  self-describing type word with BE6C sugar and generation
 * @field hash    recomputed veto hash over (typeId, length, pointer)
 * @field length  payload byte count
 * @field pointer payload address (or FREED sentinel when poisoned)
 */
typedef struct VexMemoryHeader {
    u64 typeId;
    u64 hash;
    u64 length;
    u64 pointer;
} VexMemoryHeader;

_Static_assert(sizeof(VexMemoryHeader) == 32u, "VexMemoryHeader must stay 32 bytes");

/**
 * Policy for allocator memory-safety faults.
 */
typedef enum VexFaultPolicy {
    VEX_FAULT_ABORT = 0,
    VEX_FAULT_RETURN_FALSE = 1
} VexFaultPolicy;

typedef struct VexArenaChunk VexArenaChunk;
typedef struct VexArena VexArena;

/**
 * Saved arena watermark restored when leaving a temporary scope.
 * @field arena  owning VexArena pointer
 * @field chunk  saved active chunk pointer
 * @field offset saved byte offset within chunk
 */
typedef struct VexArenaMark {
    VexArena      *arena;
    VexArenaChunk *chunk;
    bytes          offset;
} VexArenaMark;

/**
 * Jai-style thread-local execution context holding active allocators.
 * @field arena current primary object arena
 * @field temp  current transient scratch arena
 * @field flags reserved context flags
 */
typedef struct VexContext {
    VexArena *arena;
    VexArena *temp;
    u64       flags;
} VexContext;

fn vex_runtime_init(void);
fn vex_runtime_shutdown(void);

VexContext vex_ctx_current(void);
VexArena *vex_ctx_arena(void);
VexArena *vex_ctx_temp(void);
VexContext vex_ctx_push(VexArena *arena);
fn vex_ctx_pop(VexContext prev);

VexArena *vex_arena_create(bytes byteBudget, bytes maxPages);
fn vex_arena_destroy(VexArena *arena);
fn vex_arena_reset(VexArena *arena);
bytes vex_arena_active_bytes(const VexArena *arena);
bytes vex_arena_total_allocated(const VexArena *arena);
u64 vex_arena_exhaustions(const VexArena *arena);

void *vex_arena_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId);
void *vex_arena_try_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId);
bool vex_arena_free_raw(VexArena *arena, void *ptr, string file, u32 line);
bool vex_arena_free_handle(u64 *handleId, void **handlePtr, string file, u32 line);

bool vex_mem_is_freed(const void *ptr);
u64 vex_mem_type(const void *ptr);
bytes vex_mem_length(const void *ptr);
fn vex_mem_set_fault_policy(VexFaultPolicy policy);
u64 vex_mem_fault_count(void);

VexArenaMark vex_arena_enter(VexArena *arena);
fn vex_arena_leave(VexArenaMark mark);

fn vex_throw_prefix(string file, u32 line);
_Noreturn fn vex_crash_dump(string kind, string file, u32 line, string msg,
                            const void *ptr, const VexArena *arena, string tip);
_Noreturn fn vex_crash_msg(string file, u32 line, string msg);
_Noreturn fn vex_crash_now(string file, u32 line);

VexChars vex_chars_from_lit(VexArena *arena, string lit, bytes len);
VexChars vex_chars_alloc(VexArena *arena, bytes len);
VexChars vex_chars_slice(VexChars src, i64 start, i64 end, string file, u32 line);
string vex_chars_to_string(VexArena *arena, VexChars c);
bool vex_chars_eq(VexChars a, VexChars b);

bytes vex_str_len(string s);
bool vex_str_eq(str a, str b);
string vex_str_slice(VexArena *arena, string s, i64 start, i64 end, string file, u32 line);
VexSlice_string vex_args_from_argv(VexArena *arena, i32 argc, char **argv);
void *vex_slice_alloc_raw(VexArena *arena, bytes elemSize, bytes count);
void *vex_block_copy_raw(VexArena *arena, const void *srcPtr, bytes elemSize, bytes count);

static inline VexChars vex_chars_copy(VexArena *arena, VexChars s)
{
    if (!s.ptr || s.len == 0u) {
        return (VexChars){ nullptr, 0u };
    }
    return vex_chars_from_lit(arena, (string) s.ptr, s.len);
}

#define VEX_SLICE_COPY_HELPER(ElemType, SliceName) \
    static inline SliceName SliceName##_copy(VexArena *arena, SliceName s) \
    { \
        return (SliceName){ (ElemType*) vex_block_copy_raw(arena, s.ptr, sizeof(ElemType), s.len), s.len }; \
    }

VEX_SLICE_COPY_HELPER(i8, VexSlice_i8)
VEX_SLICE_COPY_HELPER(i16, VexSlice_i16)
VEX_SLICE_COPY_HELPER(i32, VexSlice_i32)
VEX_SLICE_COPY_HELPER(i64, VexSlice_i64)
VEX_SLICE_COPY_HELPER(u8, VexSlice_u8)
VEX_SLICE_COPY_HELPER(u16, VexSlice_u16)
VEX_SLICE_COPY_HELPER(u32, VexSlice_u32)
VEX_SLICE_COPY_HELPER(u64, VexSlice_u64)
VEX_SLICE_COPY_HELPER(bytes, VexSlice_bytes)
VEX_SLICE_COPY_HELPER(f32, VexSlice_f32)
VEX_SLICE_COPY_HELPER(f64, VexSlice_f64)
VEX_SLICE_COPY_HELPER(bool, VexSlice_bool)
VEX_SLICE_COPY_HELPER(utf8, VexSlice_utf8)
VEX_SLICE_COPY_HELPER(string, VexSlice_string)
VEX_SLICE_COPY_HELPER(VexChars, VexSlice_chars)
VEX_SLICE_COPY_HELPER(VexAny, VexSlice_any)

static inline const VexClass *VexClass_of(VexAny val)
{
    return val.cls;
}

static inline string VexClass_name(const VexClass *cls)
{
    return cls ? (*cls).name : "";
}

static inline VexAny vex_any_naked(void *ptr)
{
    VexAny a;
    a.cls = nullptr;
    a.ptr = ptr;
    return a;
}

static inline VexAny vex_any_box(const VexClass *cls, void *ptr)
{
    VexAny a;
    a.cls = cls;
    a.ptr = ptr;
    return a;
}

static inline VexRange VexRange_of(i64 min, i64 max)
{
    VexRange r;
    r.min = min;
    r.max = max;
    return r;
}

static inline bytes vex_align_up(bytes n, bytes align)
{
    return (n + (align - 1u)) & ~(align - 1u);
}

static inline f64 vex_pow_f64(f64 base, f64 exp)
{
    return pow(base, exp);
}

static inline u64 vex_handle_id_from_ptr(const void *ptr)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL) {
        return 0u;
    }
    const VexMemoryHeader *hdr = (const VexMemoryHeader*) ((const u8*) ptr - VEX_MEMORY_HEADER_SIZE);
    return (*hdr).typeId;
}

static inline void vex_checked_handle(u64 id, const void *ptr, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (!ptr || ptr == VEX_FREED_SENTINEL || id == 0u) {
        vex_crash_dump("HANDLE_FAULT", file, line,
                       "dereference of null or freed class handle",
                       ptr, nullptr,
                       "initialize handle via Class(...) or check != null before use");
    }
    const VexMemoryHeader *hdr = (const VexMemoryHeader*) ((const u8*) ptr - VEX_MEMORY_HEADER_SIZE);
    if (((*hdr).typeId & VEX_MEMORY_SUGAR_MASK) != VEX_MEMORY_SUGAR_VALUE || (*hdr).typeId != id) {
        vex_crash_dump("STALE_HANDLE", file, line,
                       "handle generation mismatch or corrupted block header",
                       ptr, nullptr,
                       "do not use aliases after deconstruct(obj)");
    }
#else
    (void) id;
    (void) ptr;
    (void) file;
    (void) line;
#endif
}

static inline bytes vex_checked_idx(i64 idx, bytes len, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (idx < 0 || (bytes) idx >= len) {
        vex_crash_dump("BOUNDS_FAULT", file, line,
                       "index out of bounds",
                       nullptr, nullptr,
                       "verify 0 <= idx && idx < len before indexing");
    }
#else
    (void) len;
    (void) file;
    (void) line;
#endif
    return (bytes) idx;
}

static inline bytes vex_checked_slice_len(i64 start, i64 end, bytes len, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (start < 0 || end < start || (bytes) end > len) {
        vex_crash_dump("SLICE_BOUNDS", file, line,
                       "slice range out of bounds",
                       nullptr, nullptr,
                       "ensure 0 <= start && start <= end && end <= len");
    }
#else
    (void) len;
    (void) file;
    (void) line;
#endif
    return (bytes) (end - start);
}

static inline i64 vex_checked_div_i64(i64 a, i64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "integer division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before / or %");
    }
    if (a == INT64_MIN && b == -1) {
        vex_crash_dump("INT_OVERFLOW", file, line,
                       "signed division overflow (INT64_MIN / -1)",
                       nullptr, nullptr,
                       "avoid dividing INT64_MIN by -1");
    }
#else
    (void) file;
    (void) line;
#endif
    return a / b;
}

static inline i64 vex_checked_mod_i64(i64 a, i64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "integer modulo by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before %");
    }
    if (a == INT64_MIN && b == -1) {
        return 0;
    }
#else
    (void) file;
    (void) line;
#endif
    return a % b;
}

static inline u64 vex_checked_div_u64(u64 a, u64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0u) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "unsigned division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before / or %");
    }
#else
    (void) file;
    (void) line;
#endif
    return a / b;
}

static inline u64 vex_checked_mod_u64(u64 a, u64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0u) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "unsigned modulo by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before %");
    }
#else
    (void) file;
    (void) line;
#endif
    return a % b;
}

static inline f32 vex_div_f32(f32 a, f32 b, string file, u32 line)
{
    (void) file;
    (void) line;
    return a / b;
}

static inline f64 vex_div_f64(f64 a, f64 b, string file, u32 line)
{
    (void) file;
    (void) line;
    return a / b;
}

#define VEX_DBG_DIV(a, b, file, line) _Generic((a) + (b), \
    f32: vex_div_f32((f32)(a), (f32)(b), file, line), \
    f64: vex_div_f64((f64)(a), (f64)(b), file, line), \
    u8:  vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u16: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u32: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    u64: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    bytes: vex_checked_div_u64((u64)(a), (u64)(b), file, line), \
    default: vex_checked_div_i64((i64)(a), (i64)(b), file, line))

#define VEX_DBG_MOD(a, b, file, line) _Generic((a) + (b), \
    u8:  vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u16: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u32: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    u64: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    bytes: vex_checked_mod_u64((u64)(a), (u64)(b), file, line), \
    default: vex_checked_mod_i64((i64)(a), (i64)(b), file, line))

static inline i64 vex_checked_add_i64(i64 a, i64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    i64 out = 0;
    if (__builtin_add_overflow(a, b, &out)) {
        vex_crash_dump("INT_OVERFLOW", file, line,
                       "signed integer addition overflow",
                       nullptr, nullptr,
                       "widen to i64/i128 or check bounds before adding");
    }
    return out;
#else
    (void) file;
    (void) line;
    return a + b;
#endif
}

static inline fn vex_print_str_stream(FILE *out, str s)
{
    fputs(s ? s : "(null)", out);
}

static inline fn vex_print_chars_stream(FILE *out, VexChars c)
{
    if (!c.ptr) {
        fputs("(null)", out);
        return;
    }
    fwrite(c.ptr, 1u, c.len, out);
}

static inline fn vex_print_char_stream(FILE *out, utf8 c)
{
    fputc(c, out);
}

static inline fn vex_print_i64_stream(FILE *out, i64 v)
{
    fprintf(out, "%lld", (long long) v);
}

static inline fn vex_print_u64_stream(FILE *out, u64 v)
{
    fprintf(out, "%llu", (unsigned long long) v);
}

static inline fn vex_print_i128_stream(FILE *out, i128 v)
{
    if (v == 0) {
        fputc('0', out);
        return;
    }
    u128 mag = 0;
    if (v < 0) {
        fputc('-', out);
        mag = (u128) (-(v + 1)) + 1u;
    } else {
        mag = (u128) v;
    }
    char buf[48];
    i32 idx = 47;
    buf[idx] = '\0';
    while (mag > 0u && idx > 0) {
        idx = idx - 1;
        buf[idx] = (char) ('0' + (mag % 10u));
        mag = mag / 10u;
    }
    fputs(&buf[idx], out);
}

static inline fn vex_print_u128_stream(FILE *out, u128 v)
{
    if (v == 0u) {
        fputc('0', out);
        return;
    }
    char buf[48];
    i32 idx = 47;
    buf[idx] = '\0';
    while (v > 0u && idx > 0) {
        idx = idx - 1;
        buf[idx] = (char) ('0' + (v % 10u));
        v = v / 10u;
    }
    fputs(&buf[idx], out);
}

static inline fn vex_print_f64_stream(FILE *out, f64 v)
{
    fprintf(out, "%g", v);
}

static inline fn vex_print_f16_stream(FILE *out, f16 v)
{
    fprintf(out, "%g", (f64) v);
}

static inline fn vex_print_b16_stream(FILE *out, b16 v)
{
    fprintf(out, "%g", (f64) v);
}

static inline fn vex_print_bool_stream(FILE *out, bool v)
{
    fputs(v ? "true" : "false", out);
}

static inline fn vex_print_class_stream(FILE *out, const VexClass *c)
{
    fputs(c ? (*c).name : "null", out);
}

static inline fn vex_print_vec2f_stream(FILE *out, vec2f v)
{
    fprintf(out, "(%g, %g)", (f64) v.x, (f64) v.y);
}

static inline fn vex_print_vec3f_stream(FILE *out, vec3f v)
{
    fprintf(out, "(%g, %g, %g)", (f64) v.x, (f64) v.y, (f64) v.z);
}

static inline fn vex_print_vec4f_stream(FILE *out, vec4f v)
{
    fprintf(out, "(%g, %g, %g, %g)", (f64) v.x, (f64) v.y, (f64) v.z, (f64) v.w);
}

static inline fn vex_print_nl_stream(FILE *out)
{
    fputc('\n', out);
}

static inline fn vex_print_nl(void)
{
    fputc('\n', stdout);
}

#define vex_print_stream(out, x) _Generic((x), \
    char *: vex_print_str_stream, \
    const char *: vex_print_str_stream, \
    VexChars: vex_print_chars_stream, \
    const VexClass *: vex_print_class_stream, \
    bool: vex_print_bool_stream, \
    char: vex_print_char_stream, \
    i8: vex_print_i64_stream, \
    i16: vex_print_i64_stream, \
    i32: vex_print_i64_stream, \
    i64: vex_print_i64_stream, \
    i128: vex_print_i128_stream, \
    u8: vex_print_u64_stream, \
    u16: vex_print_u64_stream, \
    u32: vex_print_u64_stream, \
    u64: vex_print_u64_stream, \
    u128: vex_print_u128_stream, \
    f16: vex_print_f16_stream, \
    b16: vex_print_b16_stream, \
    f32: vex_print_f64_stream, \
    f64: vex_print_f64_stream, \
    vec2f: vex_print_vec2f_stream, \
    vec3f: vex_print_vec3f_stream, \
    vec4f: vex_print_vec4f_stream, \
    default: vex_print_i64_stream \
)(out, x)

#define vex_print_one(x) vex_print_stream(stdout, x)
#define vex_throw_one(x) vex_print_stream(stderr, x)

#endif
