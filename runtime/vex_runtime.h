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
#if defined(__SIZEOF_INT128__)
typedef __int128            i128;
#else
typedef struct {
    u64 lo;
    i64 hi;
} i128;
#endif
typedef uint8_t             u8;
typedef uint16_t            u16;
typedef uint32_t            u32;
typedef uint64_t            u64;
#if defined(__SIZEOF_INT128__)
typedef unsigned __int128   u128;
#else
typedef struct {
    u64 lo;
    u64 hi;
} u128;
#endif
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
    u64             id;
} VexAny;

typedef VexAny any;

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

bytes vex_str_len(string s);
bool vex_str_eq(str a, str b);
string vex_str_slice(VexArena *arena, string s, i64 start, i64 end, string file, u32 line);
VexSlice_string vex_args_from_argv(VexArena *arena, i32 argc, char **argv);
void *vex_slice_alloc_raw(VexArena *arena, bytes elemSize, bytes count);
void *vex_block_copy_raw(VexArena *arena, const void *srcPtr, bytes elemSize, bytes count);

VexSlice_utf8 vex_os_file_separator(void);
VexSlice_utf8 vex_os_path_separator(void);
string vex_os_line_separator(void);

fn vex_console_flush(void);
fn vex_console_print_strings(VexSlice_string args);
string vex_console_read_line(VexArena *arena);
i32 vex_console_read_char(void);
bool vex_console_is_tty(void);
fn vex_console_clear(void);
fn vex_console_warn_prefix(string file, u32 line);

string vex_sys_os_name(void);
string vex_sys_arch(void);
u32 vex_sys_cpu_count(void);
bytes vex_sys_page_size(void);
i64 vex_sys_pid(void);
string vex_sys_env(string name);
i64 vex_sys_time_millis(void);
i64 vex_sys_time_nanos(void);

static inline u64 vex_hash_mix64(u64 x)
{
    u64 z = x + 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31u);
}

static inline bool vex_probable_roll(u64 *seed, u32 weight, u32 total)
{
    if (total == 0u || weight == 0u) {
        return false;
    }
    if (weight >= total) {
        return true;
    }
    u64 x = *seed;
    if (x == 0u) {
        x = vex_hash_mix64((u64) (uintptr_t) seed ^ (u64) vex_sys_time_nanos());
        if (x == 0u) {
            x = 0x9E3779B97F4A7C15ULL;
        }
    }
    x = x ^ (x << 13u);
    x = x ^ (x >> 7u);
    x = x ^ (x << 17u);
    *seed = x;
    return ((x & 0x7FFFFFFFFFFFFFFFULL) % (u64) total) < (u64) weight;
}

static inline u64 vex_hash_str(string s)
{
    u64 h = 14695981039346656037ULL;
    if (!s) {
        return h;
    }
    while (*s != '\0') {
        h = h ^ (u64) (u8) (*s);
        h = h * 1099511628211ULL;
        s = s + 1;
    }
    return h;
}

static inline fn vex_require_not_null(bool isNull, string msg, string file, u32 line)
{
    if (isNull) {
        vex_crash_dump("NULL_FAULT", file, line,
                       msg ? msg : "null reference passed to Object.requireNotNull",
                       nullptr, nullptr,
                       "check != null before calling Object.requireNotNull");
    }
}

static inline bytes vex_checked_alloc_len(i64 n, string file, u32 line)
{
    if (n < 0) {
        vex_crash_dump("INDEX_FAULT", file, line,
                       "negative block allocation length",
                       nullptr, nullptr,
                       "ensure slice allocation length is >= 0");
    }
    return (bytes) n;
}

static inline string vex_utf8_to_string(VexArena *arena, VexSlice_utf8 s)
{
    if (!s.ptr || s.len == 0u) {
        return "";
    }
    if (s.len == SIZE_MAX) {
        vex_crash_dump("ALLOC_OVERFLOW", "vex_runtime.h", (u32) __LINE__,
                       "utf8 to string length overflow",
                       nullptr, nullptr,
                       "ensure slice length is less than SIZE_MAX");
    }
    utf8 *buf = (utf8*) vex_slice_alloc_raw(arena, 1u, s.len + 1u);
    memcpy(buf, s.ptr, s.len);
    buf[s.len] = '\0';
    return (string) buf;
}

static inline VexSlice_utf8 vex_utf8_from_string(VexArena *arena, string s)
{
    bytes len = vex_str_len(s);
    if (len == 0u) {
        return (VexSlice_utf8){ nullptr, 0u };
    }
    utf8 *buf = (utf8*) vex_slice_alloc_raw(arena, 1u, len);
    memcpy(buf, s, len);
    return (VexSlice_utf8){ buf, len };
}

#define VEX_SLICE_COPY_HELPER(ElemType, SliceName) \
    static inline SliceName SliceName##_copy(VexArena *arena, SliceName s) \
    { \
        if (!s.ptr || s.len == 0u) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        return (SliceName){ (ElemType*) vex_block_copy_raw(arena, s.ptr, sizeof(ElemType), s.len), s.len }; \
    } \
    static inline SliceName SliceName##_filter(VexArena *arena, SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || s.len == 0u || !pred) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        bytes matched = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                matched = matched + 1u; \
            } \
        } \
        if (matched == 0u) { \
            return (SliceName){ nullptr, 0u }; \
        } \
        ElemType *out = (ElemType*) vex_slice_alloc_raw(arena, sizeof(ElemType), matched); \
        bytes pos = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                out[pos] = s.ptr[i]; \
                pos = pos + 1u; \
            } \
        } \
        return (SliceName){ out, matched }; \
    } \
    static inline fn SliceName##_forEach(SliceName s, fn (*act)(ElemType)) \
    { \
        if (!s.ptr || !act) { \
            return; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            act(s.ptr[i]); \
        } \
    } \
    static inline bool SliceName##_any(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return false; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                return true; \
            } \
        } \
        return false; \
    } \
    static inline bool SliceName##_all(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return true; \
        } \
        for (bytes i = 0u; i < s.len; i++) { \
            if (!pred(s.ptr[i])) { \
                return false; \
            } \
        } \
        return true; \
    } \
    static inline bytes SliceName##_count(SliceName s, bool (*pred)(ElemType)) \
    { \
        if (!s.ptr || !pred) { \
            return 0u; \
        } \
        bytes matched = 0u; \
        for (bytes i = 0u; i < s.len; i++) { \
            if (pred(s.ptr[i])) { \
                matched = matched + 1u; \
            } \
        } \
        return matched; \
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
    a.id = 0u;
    return a;
}

static inline VexAny vex_any_box(const VexClass *cls, u64 id, void *ptr)
{
    VexAny a;
    a.cls = cls;
    a.ptr = ptr;
    a.id = id;
    return a;
}

static inline VexRange VexRange_of(i64 min, i64 max)
{
    VexRange r;
    r.min = min;
    r.max = max;
    return r;
}

static inline bool vex_align_up_checked(bytes n, bytes align, bytes *out)
{
    if (!out || align == 0u || (align & (align - 1u)) != 0u || n > SIZE_MAX - (align - 1u)) {
        return false;
    }
    *out = (n + (align - 1u)) & ~(align - 1u);
    return true;
}

static inline bytes vex_align_up(bytes n, bytes align)
{
    return (n + (align - 1u)) & ~(align - 1u);
}

static inline f64 vex_pow_f64(f64 base, f64 exp)
{
    return pow(base, exp);
}

static inline f32 vex_checked_f32(f32 v, string file, u32 line)
{
    if (isnan(v)) {
        vex_crash_dump("FLOAT_NAN_FAULT", file, line,
                       "floating-point operation produced NaN",
                       nullptr, nullptr,
                       "NaN values are forbidden in Vex; guard operands before float math");
    }
    return v;
}

static inline f64 vex_checked_f64(f64 v, string file, u32 line)
{
    if (isnan(v)) {
        vex_crash_dump("FLOAT_NAN_FAULT", file, line,
                       "floating-point operation produced NaN",
                       nullptr, nullptr,
                       "NaN values are forbidden in Vex; guard operands before float math");
    }
    return v;
}

static inline f64 vex_checked_pow_f64(f64 base, f64 exp, string file, u32 line)
{
    f64 out = pow(base, exp);
    if (isnan(out)) {
        vex_crash_dump("FLOAT_NAN_FAULT", file, line,
                       "exponentiation (**) produced NaN",
                       nullptr, nullptr,
                       "guard negative base with fractional exponent before **");
    }
    return out;
}

static inline u64 vex_handle_id_from_ptr(const void *ptr)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL) {
        return 0u;
    }
    const VexMemoryHeader *hdr = (const VexMemoryHeader*) ((const u8*) ptr - VEX_MEMORY_HEADER_SIZE);
    return (*hdr).typeId;
}

void vex_checked_handle_live(u64 id, const void *ptr, string file, u32 line);
bool vex_handle_truthy(u64 id, const void *ptr, string file, u32 line);
u64  vex_unbox_handle(VexAny val, const VexClass *expected, string file, u32 line);

static inline void vex_checked_handle(u64 id, const void *ptr, string file, u32 line)
{
    vex_checked_handle_live(id, ptr, file, line);
}

static inline bytes vex_checked_idx(i64 idx, bytes len, string file, u32 line)
{
    if (idx < 0 || (bytes) idx >= len) {
        vex_crash_dump("BOUNDS_FAULT", file, line,
                       "index out of bounds",
                       nullptr, nullptr,
                       "verify 0 <= idx && idx < len before indexing");
    }
    return (bytes) idx;
}

static inline bytes vex_checked_slice_len(i64 start, i64 end, bytes len, string file, u32 line)
{
    if (start < 0 || end < start || (bytes) end > len) {
        vex_crash_dump("SLICE_BOUNDS", file, line,
                       "slice range out of bounds",
                       nullptr, nullptr,
                       "ensure 0 <= start && start <= end && end <= len");
    }
    return (bytes) (end - start);
}

static inline i64 vex_checked_div_i64(i64 a, i64 b, string file, u32 line)
{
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
    return a / b;
}

static inline i64 vex_checked_mod_i64(i64 a, i64 b, string file, u32 line)
{
    if (b == 0) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "integer modulo by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before %");
    }
    if (a == INT64_MIN && b == -1) {
        return 0;
    }
    return a % b;
}

static inline u64 vex_checked_div_u64(u64 a, u64 b, string file, u32 line)
{
    if (b == 0u) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "unsigned division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before / or %");
    }
    return a / b;
}

static inline u64 vex_checked_mod_u64(u64 a, u64 b, string file, u32 line)
{
    if (b == 0u) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "unsigned modulo by zero",
                       nullptr, nullptr,
                       "guard divisor != 0 before %");
    }
    return a % b;
}

static inline f32 vex_div_f32(f32 a, f32 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0.0f) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "f32 division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0.0f before /");
    }
#endif
    f32 out = a / b;
    if (isnan(out)) {
        vex_crash_dump("FLOAT_NAN_FAULT", file, line,
                       "f32 division produced NaN",
                       nullptr, nullptr,
                       "NaN values are forbidden in Vex; guard operands before /");
    }
    return out;
}

static inline f64 vex_div_f64(f64 a, f64 b, string file, u32 line)
{
#ifdef VEX_DEBUG
    if (b == 0.0) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "f64 division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0.0 before /");
    }
#endif
    f64 out = a / b;
    if (isnan(out)) {
        vex_crash_dump("FLOAT_NAN_FAULT", file, line,
                       "f64 division produced NaN",
                       nullptr, nullptr,
                       "NaN values are forbidden in Vex; guard operands before /");
    }
    return out;
}

static inline f64 vex_checked_div_f64(f64 a, f64 b, string file, u32 line)
{
    if (b == 0.0) {
        vex_crash_dump("DIV_ZERO", file, line,
                       "f64 division by zero",
                       nullptr, nullptr,
                       "guard divisor != 0.0 before /");
    }
    return a / b;
}

static inline i64 vex_checked_shl_i64(i64 a, i64 b, u32 width, string file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_crash_dump("SHIFT_FAULT", file, line,
                       "signed left shift count negative or >= bit width",
                       nullptr, nullptr,
                       "ensure 0 <= shift < bit_width before <<");
    }
    return (i64) ((u64) a << (u32) b);
}

static inline i64 vex_checked_shr_i64(i64 a, i64 b, u32 width, string file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_crash_dump("SHIFT_FAULT", file, line,
                       "signed right shift count negative or >= bit width",
                       nullptr, nullptr,
                       "ensure 0 <= shift < bit_width before >>");
    }
    return a >> (u32) b;
}

static inline u64 vex_checked_shl_u64(u64 a, i64 b, u32 width, string file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_crash_dump("SHIFT_FAULT", file, line,
                       "unsigned left shift count negative or >= bit width",
                       nullptr, nullptr,
                       "ensure 0 <= shift < bit_width before <<");
    }
    return a << (u32) b;
}

static inline u64 vex_checked_shr_u64(u64 a, i64 b, u32 width, string file, u32 line)
{
    if (b < 0 || (u64) b >= (u64) width) {
        vex_crash_dump("SHIFT_FAULT", file, line,
                       "unsigned right shift count negative or >= bit width",
                       nullptr, nullptr,
                       "ensure 0 <= shift < bit_width before >>");
    }
    return a >> (u32) b;
}

static inline i32 vex_checked_f64_to_i32(f64 v, string file, u32 line)
{
    if (isnan(v) || isinf(v) || v < (f64) INT32_MIN || v > (f64) INT32_MAX) {
        vex_crash_dump("FLOAT_CAST_FAULT", file, line,
                       "float-to-i32 cast on NaN, Inf, or out-of-range value",
                       nullptr, nullptr,
                       "validate finite range before casting float to integer");
    }
    return (i32) v;
}

static inline i64 vex_checked_f64_to_i64(f64 v, string file, u32 line)
{
    if (isnan(v) || isinf(v) || v < -9223372036854775808.0 || v >= 9223372036854775808.0) {
        vex_crash_dump("FLOAT_CAST_FAULT", file, line,
                       "float-to-i64 cast on NaN, Inf, or out-of-range value",
                       nullptr, nullptr,
                       "validate finite range before casting float to integer");
    }
    return (i64) v;
}

static inline u32 vex_checked_f64_to_u32(f64 v, string file, u32 line)
{
    if (isnan(v) || isinf(v) || v < 0.0 || v > (f64) UINT32_MAX) {
        vex_crash_dump("FLOAT_CAST_FAULT", file, line,
                       "float-to-u32 cast on NaN, Inf, negative, or out-of-range value",
                       nullptr, nullptr,
                       "validate finite non-negative range before casting float to unsigned integer");
    }
    return (u32) v;
}

static inline u64 vex_checked_f64_to_u64(f64 v, string file, u32 line)
{
    if (isnan(v) || isinf(v) || v < 0.0 || v >= 18446744073709551616.0) {
        vex_crash_dump("FLOAT_CAST_FAULT", file, line,
                       "float-to-u64 cast on NaN, Inf, negative, or out-of-range value",
                       nullptr, nullptr,
                       "validate finite non-negative range before casting float to unsigned integer");
    }
    return (u64) v;
}

#define VEX_DBG_SHL(a, b, file, line) _Generic((a), \
    u8:    (u8) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u16:   (u16) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u32:   (u32) vex_checked_shl_u64((u64)(a), (i64)(b), 32u, file, line), \
    u64:   vex_checked_shl_u64((u64)(a), (i64)(b), 64u, file, line), \
    bytes: (bytes) vex_checked_shl_u64((u64)(a), (i64)(b), 64u, file, line), \
    i8:    (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    i16:   (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    i32:   (i32) vex_checked_shl_i64((i64)(a), (i64)(b), 32u, file, line), \
    default: vex_checked_shl_i64((i64)(a), (i64)(b), 64u, file, line))

#define VEX_DBG_SHR(a, b, file, line) _Generic((a), \
    u8:    (u8) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u16:   (u16) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u32:   (u32) vex_checked_shr_u64((u64)(a), (i64)(b), 32u, file, line), \
    u64:   vex_checked_shr_u64((u64)(a), (i64)(b), 64u, file, line), \
    bytes: (bytes) vex_checked_shr_u64((u64)(a), (i64)(b), 64u, file, line), \
    i8:    (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    i16:   (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    i32:   (i32) vex_checked_shr_i64((i64)(a), (i64)(b), 32u, file, line), \
    default: vex_checked_shr_i64((i64)(a), (i64)(b), 64u, file, line))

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
    i64 out = 0;
    if (__builtin_add_overflow(a, b, &out)) {
        vex_crash_dump("INT_OVERFLOW", file, line,
                       "signed integer addition overflow",
                       nullptr, nullptr,
                       "widen to i64/i128 or check bounds before adding");
    }
    return out;
}

static inline i64 vex_checked_sub_i64(i64 a, i64 b, string file, u32 line)
{
    i64 out = 0;
    if (__builtin_sub_overflow(a, b, &out)) {
        vex_crash_dump("INT_OVERFLOW", file, line,
                       "signed integer subtraction overflow",
                       nullptr, nullptr,
                       "widen to i64/i128 or check bounds before subtracting");
    }
    return out;
}

static inline i64 vex_checked_mul_i64(i64 a, i64 b, string file, u32 line)
{
    i64 out = 0;
    if (__builtin_mul_overflow(a, b, &out)) {
        vex_crash_dump("INT_OVERFLOW", file, line,
                       "signed integer multiplication overflow",
                       nullptr, nullptr,
                       "widen to i64/i128 or check bounds before multiplying");
    }
    return out;
}

static inline fn vex_print_str_stream(FILE *out, str s)
{
    fputs(s ? s : "(null)", out);
}

static inline fn vex_print_utf8_slice_stream(FILE *out, VexSlice_utf8 s)
{
    if (!s.ptr) {
        fputs("(null)", out);
        return;
    }
    fwrite(s.ptr, 1u, s.len, out);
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
    VexSlice_utf8: vex_print_utf8_slice_stream, \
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

static inline u16 vex_f16_to_bits(f16 x)
{
    u16 bits = 0u;
    memcpy(&bits, &x, sizeof(u16));
    return bits;
}

static inline f16 vex_f16_from_bits(u16 bits)
{
    f16 x = (f16) 0.0f;
    memcpy(&x, &bits, sizeof(f16));
    return x;
}

static inline u32 vex_f32_to_bits(f32 x)
{
    u32 bits = 0u;
    memcpy(&bits, &x, sizeof(u32));
    return bits;
}

static inline f32 vex_f32_from_bits(u32 bits)
{
    f32 x = 0.0f;
    memcpy(&x, &bits, sizeof(f32));
    return x;
}

static inline u64 vex_f64_to_bits(f64 x)
{
    u64 bits = 0ull;
    memcpy(&bits, &x, sizeof(u64));
    return bits;
}

static inline f64 vex_f64_from_bits(u64 bits)
{
    f64 x = 0.0;
    memcpy(&x, &bits, sizeof(f64));
    return x;
}

static inline string vex_string_copy_cstr(VexArena *arena, const char *src, bytes len)
{
    utf8 *buf = (utf8*) vex_slice_alloc_raw(arena, 1u, len + 1u);
    if (len > 0u) {
        memcpy(buf, src, len);
    }
    buf[len] = '\0';
    return (string) buf;
}

static inline string vex_string_parse_str(VexArena *arena, string s)
{
    if (!s) {
        return "null";
    }
    return vex_string_copy_cstr(arena, s, strlen(s));
}

static inline string vex_string_parse_utf8_slice(VexArena *arena, VexSlice_utf8 s)
{
    return vex_utf8_to_string(arena, s);
}

static inline string vex_string_parse_class(VexArena *arena, const VexClass *c)
{
    return vex_string_parse_str(arena, c ? (*c).name : "null");
}

static inline string vex_string_parse_bool(VexArena *arena, bool v)
{
    const char *lit = v ? "true" : "false";
    return vex_string_copy_cstr(arena, lit, v ? 4u : 5u);
}

static inline string vex_string_parse_char(VexArena *arena, char v)
{
    char tmp[2];
    tmp[0] = v;
    tmp[1] = '\0';
    return vex_string_copy_cstr(arena, tmp, 1u);
}

static inline string vex_string_parse_i64(VexArena *arena, i64 v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%lld", (long long) v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_u64(VexArena *arena, u64 v)
{
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long) v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_u128(VexArena *arena, u128 v)
{
#if defined(__SIZEOF_INT128__)
    char tmp[48];
    bytes pos = 0u;
    if (v == 0u) {
        return vex_string_copy_cstr(arena, "0", 1u);
    }
    while (v > 0u) {
        tmp[pos] = (char) ('0' + (int) (v % 10u));
        pos = pos + 1u;
        v = v / 10u;
    }
    char out[48];
    for (bytes i = 0u; i < pos; i++) {
        out[i] = tmp[pos - 1u - i];
    }
    return vex_string_copy_cstr(arena, out, pos);
#else
    char tmp[48];
    int n = snprintf(tmp, sizeof(tmp), "0x%llx%016llx",
                     (unsigned long long) v.hi, (unsigned long long) v.lo);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
#endif
}

static inline string vex_string_parse_i128(VexArena *arena, i128 v)
{
#if defined(__SIZEOF_INT128__)
    char tmp[48];
    bytes pos = 0u;
    bool neg = v < 0;
    u128 mag = neg ? ((u128) (-(v + 1)) + (u128) 1u) : (u128) v;
    if (mag == 0u) {
        return vex_string_copy_cstr(arena, "0", 1u);
    }
    while (mag > 0u) {
        tmp[pos] = (char) ('0' + (int) (mag % 10u));
        pos = pos + 1u;
        mag = mag / 10u;
    }
    char out[48];
    bytes o = 0u;
    if (neg) {
        out[o] = '-';
        o = o + 1u;
    }
    for (bytes i = 0u; i < pos; i++) {
        out[o + i] = tmp[pos - 1u - i];
    }
    return vex_string_copy_cstr(arena, out, o + pos);
#else
    char tmp[48];
    int n = snprintf(tmp, sizeof(tmp), "0x%llx%016llx",
                     (unsigned long long) v.hi, (unsigned long long) v.lo);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
#endif
}

static inline string vex_string_parse_f64(VexArena *arena, f64 v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "%g", v);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_f16(VexArena *arena, f16 v)
{
    return vex_string_parse_f64(arena, (f64) v);
}

static inline string vex_string_parse_b16(VexArena *arena, b16 v)
{
    return vex_string_parse_f64(arena, (f64) v);
}

static inline string vex_string_parse_vec2f(VexArena *arena, vec2f v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g]", (f64) v.x, (f64) v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3f(VexArena *arena, vec3f v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g]", (f64) v.x, (f64) v.y, (f64) v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4f(VexArena *arena, vec4f v)
{
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g, %g]",
                     (f64) v.x, (f64) v.y, (f64) v.z, (f64) v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2d(VexArena *arena, vec2d v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3d(VexArena *arena, vec3d v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4d(VexArena *arena, vec4d v)
{
    char tmp[160];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g, %g]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2i(VexArena *arena, vec2i v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3i(VexArena *arena, vec3i v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d, %d]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4i(VexArena *arena, vec4i v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%d, %d, %d, %d]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec2u(VexArena *arena, vec2u v)
{
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u]", v.x, v.y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec3u(VexArena *arena, vec3u v)
{
    char tmp[96];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u, %u]", v.x, v.y, v.z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_vec4u(VexArena *arena, vec4u v)
{
    char tmp[128];
    int n = snprintf(tmp, sizeof(tmp), "[%u, %u, %u, %u]", v.x, v.y, v.z, v.w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat2f(VexArena *arena, mat2f m)
{
    char tmp[192];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g][%g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y,
                     (f64) m.col[1].x, (f64) m.col[1].y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat3f(VexArena *arena, mat3f m)
{
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g][%g, %g, %g][%g, %g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y, (f64) m.col[0].z,
                     (f64) m.col[1].x, (f64) m.col[1].y, (f64) m.col[1].z,
                     (f64) m.col[2].x, (f64) m.col[2].y, (f64) m.col[2].z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat4f(VexArena *arena, mat4f m)
{
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp),
                     "[%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g]",
                     (f64) m.col[0].x, (f64) m.col[0].y, (f64) m.col[0].z, (f64) m.col[0].w,
                     (f64) m.col[1].x, (f64) m.col[1].y, (f64) m.col[1].z, (f64) m.col[1].w,
                     (f64) m.col[2].x, (f64) m.col[2].y, (f64) m.col[2].z, (f64) m.col[2].w,
                     (f64) m.col[3].x, (f64) m.col[3].y, (f64) m.col[3].z, (f64) m.col[3].w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat2d(VexArena *arena, mat2d m)
{
    char tmp[192];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g][%g, %g]",
                     m.col[0].x, m.col[0].y,
                     m.col[1].x, m.col[1].y);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat3d(VexArena *arena, mat3d m)
{
    char tmp[320];
    int n = snprintf(tmp, sizeof(tmp), "[%g, %g, %g][%g, %g, %g][%g, %g, %g]",
                     m.col[0].x, m.col[0].y, m.col[0].z,
                     m.col[1].x, m.col[1].y, m.col[1].z,
                     m.col[2].x, m.col[2].y, m.col[2].z);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

static inline string vex_string_parse_mat4d(VexArena *arena, mat4d m)
{
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp),
                     "[%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g][%g, %g, %g, %g]",
                     m.col[0].x, m.col[0].y, m.col[0].z, m.col[0].w,
                     m.col[1].x, m.col[1].y, m.col[1].z, m.col[1].w,
                     m.col[2].x, m.col[2].y, m.col[2].z, m.col[2].w,
                     m.col[3].x, m.col[3].y, m.col[3].z, m.col[3].w);
    return vex_string_copy_cstr(arena, tmp, n > 0 ? (bytes) n : 0u);
}

#define vex_string_parse(arena, x) _Generic((x), \
    char *: vex_string_parse_str, \
    const char *: vex_string_parse_str, \
    VexSlice_utf8: vex_string_parse_utf8_slice, \
    const VexClass *: vex_string_parse_class, \
    bool: vex_string_parse_bool, \
    char: vex_string_parse_char, \
    i8: vex_string_parse_i64, \
    i16: vex_string_parse_i64, \
    i32: vex_string_parse_i64, \
    i64: vex_string_parse_i64, \
    i128: vex_string_parse_i128, \
    u8: vex_string_parse_u64, \
    u16: vex_string_parse_u64, \
    u32: vex_string_parse_u64, \
    u64: vex_string_parse_u64, \
    u128: vex_string_parse_u128, \
    f16: vex_string_parse_f16, \
    b16: vex_string_parse_b16, \
    f32: vex_string_parse_f64, \
    f64: vex_string_parse_f64, \
    vec2f: vex_string_parse_vec2f, \
    vec3f: vex_string_parse_vec3f, \
    vec4f: vex_string_parse_vec4f, \
    vec2d: vex_string_parse_vec2d, \
    vec3d: vex_string_parse_vec3d, \
    vec4d: vex_string_parse_vec4d, \
    vec2i: vex_string_parse_vec2i, \
    vec3i: vex_string_parse_vec3i, \
    vec4i: vex_string_parse_vec4i, \
    vec2u: vex_string_parse_vec2u, \
    vec3u: vex_string_parse_vec3u, \
    vec4u: vex_string_parse_vec4u, \
    mat2f: vex_string_parse_mat2f, \
    mat3f: vex_string_parse_mat3f, \
    mat4f: vex_string_parse_mat4f, \
    mat2d: vex_string_parse_mat2d, \
    mat3d: vex_string_parse_mat3d, \
    mat4d: vex_string_parse_mat4d, \
    default: vex_string_parse_u64 \
)(arena, x)

#define vex_print_one(x) vex_print_stream(stdout, x)
#define vex_throw_one(x) vex_print_stream(stderr, x)

typedef struct VexMailBox {
    _Atomic u8  state;
    u8          readIdx;
    u8          writeIdx;
    u8          pad0;
    bytes       elemSize;
    bytes       stride;
    _Atomic u64 version;
} VexMailBox;

static inline u64 vex_mail_alloc(bytes elemSize, const void *initData)
{
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    bytes stride = elemSize > 0u ? ((elemSize + (bytes) 63u) & ~(bytes) 63u) : (bytes) 64u;
    bytes total = hdr + (bytes) 3u * stride;
    VexMailBox *mb = (VexMailBox*) calloc(1u, total);
    if (!mb) {
        return (u64) 0u;
    }
    atomic_init(&(*mb).state, (u8) 1u);
    (*mb).readIdx = (u8) 0u;
    (*mb).writeIdx = (u8) 2u;
    (*mb).elemSize = elemSize;
    (*mb).stride = stride;
    atomic_init(&(*mb).version, (u64) 0u);
    if (initData != nullptr && elemSize > 0u) {
        u8 *base = ((u8*) mb) + hdr;
        memcpy(base, initData, elemSize);
        memcpy(base + stride, initData, elemSize);
        memcpy(base + (bytes) 2u * stride, initData, elemSize);
    }
    return (u64)(uintptr_t) mb;
}

static inline void vex_mail_publish(u64 handle, const void *src, bytes elemSize)
{
    if (handle == (u64) 0u || src == nullptr || elemSize == 0u) {
        return;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    u8 *base = ((u8*) mb) + hdr;
    u8 w = (*mb).writeIdx;
    memcpy(base + (bytes) w * (*mb).stride, src, elemSize);
    u8 prev = atomic_exchange_explicit(&(*mb).state, (u8)(w | (u8) 4u), memory_order_acq_rel);
    (*mb).writeIdx = (u8)(prev & (u8) 3u);
    atomic_fetch_add_explicit(&(*mb).version, (u64) 1u, memory_order_release);
}

static inline void vex_mail_read(u64 handle, void *dst, bytes elemSize)
{
    if (handle == (u64) 0u || dst == nullptr || elemSize == 0u) {
        return;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    bytes hdr = (sizeof(VexMailBox) + (bytes) 63u) & ~(bytes) 63u;
    u8 *base = ((u8*) mb) + hdr;
    u8 cur = atomic_load_explicit(&(*mb).state, memory_order_acquire);
    if ((cur & (u8) 4u) != (u8) 0u) {
        u8 prev = atomic_exchange_explicit(&(*mb).state, (*mb).readIdx, memory_order_acq_rel);
        (*mb).readIdx = (u8)(prev & (u8) 3u);
    }
    memcpy(dst, base + (bytes)(*mb).readIdx * (*mb).stride, elemSize);
}

static inline bool vex_mail_has_update(u64 handle)
{
    if (handle == (u64) 0u) {
        return false;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    return (atomic_load_explicit(&(*mb).state, memory_order_acquire) & (u8) 4u) != (u8) 0u;
}

static inline u64 vex_mail_version(u64 handle)
{
    if (handle == (u64) 0u) {
        return (u64) 0u;
    }
    VexMailBox *mb = (VexMailBox*)(uintptr_t) handle;
    return atomic_load_explicit(&(*mb).version, memory_order_acquire);
}

static inline void vex_mail_free(u64 handle)
{
    if (handle != (u64) 0u) {
        free((void*)(uintptr_t) handle);
    }
}

#endif
