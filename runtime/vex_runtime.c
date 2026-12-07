#include "vex_runtime.h"

#if defined(_WIN32)
#include <windows.h>
#include <io.h>
#define VEX_STDERR_FD 2
#else
#include <sys/mman.h>
#include <unistd.h>
#include <signal.h>
#if defined(__APPLE__) || defined(__linux__)
#include <execinfo.h>
#endif
#define VEX_STDERR_FD STDERR_FILENO
#endif

#define VEX_DEFAULT_CHUNK_BYTES (1024u * 1024u)

/**
 * Single OS-page-backed chunk inside a VexArena.
 * @field base     OS-mapped base pointer
 * @field capBytes total mapped bytes
 * @field offset   current bump offset
 * @field next     next chunk in arena chain
 */
struct VexArenaChunk {
    u8            *base;
    bytes          capBytes;
    bytes          offset;
    VexArenaChunk *next;
};

/**
 * Growable OS-page-backed arena owning VexMemoryHeader blocks.
 * @field head            first chunk
 * @field tail            current active chunk
 * @field byteBudget      optional byte ceiling (0 = unbounded)
 * @field maxPages        optional OS page ceiling (0 = unbounded)
 * @field totalAllocated  cumulative mapped bytes across chunks
 * @field activeBytes     live allocated payload bytes
 * @field exhaustionCount count of refused allocations
 * @field owned           true when heap-allocated via vex_arena_create
 */
struct VexArena {
    VexArenaChunk  *head;
    VexArenaChunk  *tail;
    bytes           byteBudget;
    bytes           maxPages;
    bytes           totalAllocated;
    bytes           activeBytes;
    atomic u64      exhaustionCount;
    bool            owned;
};

static atomic u32 s_vex_gen_counter = 1u;
static atomic i32 s_vex_fault_policy = VEX_FAULT_ABORT;
static atomic u64 s_vex_fault_count = 0u;

#define VEX_MAX_CHUNK_SPANS 4096u

typedef struct VexChunkSpan {
    u8       *base;
    bytes     capBytes;
    VexArena *owner;
} VexChunkSpan;

static atomic_flag s_chunk_lock = ATOMIC_FLAG_INIT;
static atomic_flag s_free_lock = ATOMIC_FLAG_INIT;
static VexChunkSpan s_chunk_spans[VEX_MAX_CHUNK_SPANS];
static bytes s_chunk_span_count = 0u;

static fn vex_chunk_lock_acquire(void)
{
    while (atomic_flag_test_and_set_explicit(&s_chunk_lock, memory_order_acquire)) {
    }
}

static fn vex_chunk_lock_release(void)
{
    atomic_flag_clear_explicit(&s_chunk_lock, memory_order_release);
}

static fn vex_chunk_register(u8 *base, bytes capBytes, VexArena *owner)
{
    vex_chunk_lock_acquire();
    if (s_chunk_span_count < VEX_MAX_CHUNK_SPANS) {
        s_chunk_spans[s_chunk_span_count].base = base;
        s_chunk_spans[s_chunk_span_count].capBytes = capBytes;
        s_chunk_spans[s_chunk_span_count].owner = owner;
        s_chunk_span_count = s_chunk_span_count + 1u;
    }
    vex_chunk_lock_release();
}

static fn vex_chunk_unregister(const u8 *base)
{
    vex_chunk_lock_acquire();
    for (bytes i = 0u; i < s_chunk_span_count; i++) {
        if (s_chunk_spans[i].base == base) {
            s_chunk_spans[i] = s_chunk_spans[s_chunk_span_count - 1u];
            s_chunk_span_count = s_chunk_span_count - 1u;
            break;
        }
    }
    vex_chunk_lock_release();
}

static VexArena *vex_find_owner_arena(const void *ptr)
{
    if (!ptr || ptr == VEX_FREED_SENTINEL) {
        return nullptr;
    }
    if ((((uintptr_t) ptr) & VEX_MEMORY_ALIGN_MASK) != 0u) {
        return nullptr;
    }
    uintptr_t addr = (uintptr_t) ptr;
    VexArena *found = nullptr;
    vex_chunk_lock_acquire();
    for (bytes i = 0u; i < s_chunk_span_count; i++) {
        uintptr_t lo = (uintptr_t) s_chunk_spans[i].base + VEX_MEMORY_HEADER_SIZE;
        uintptr_t hi = (uintptr_t) s_chunk_spans[i].base + s_chunk_spans[i].capBytes;
        if (addr >= lo && addr < hi) {
            found = s_chunk_spans[i].owner;
            break;
        }
    }
    vex_chunk_lock_release();
    return found;
}

static _Thread_local VexArena s_default_arena = {0};
static _Thread_local VexArena s_default_temp = {0};
static _Thread_local VexContext s_vex_ctx = {nullptr, nullptr, 0u};

static fn vex_write_raw(string s)
{
    if (!s) {
        return;
    }
    bytes len = strlen(s);
#if defined(_WIN32)
    (discard) _write(VEX_STDERR_FD, s, (unsigned int) len);
#else
    bytes written = 0u;
    while (written < len) {
        ssize_t n = write(VEX_STDERR_FD, s + written, len - written);
        if (n <= 0) {
            break;
        }
        written = written + (bytes) n;
    }
#endif
}

static fn vex_write_hex(u64 val)
{
    static const char hex[] = "0123456789abcdef";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (i32 i = 0; i < 16; i++) {
        u32 shift = (u32) ((15 - i) * 4);
        buf[2 + i] = hex[(val >> shift) & 0xFu];
    }
    buf[18] = '\0';
    vex_write_raw(buf);
}

static fn vex_write_u64_dec(u64 val)
{
    char buf[24];
    i32 idx = 23;
    buf[idx] = '\0';
    if (val == 0u) {
        idx = idx - 1;
        buf[idx] = '0';
    } else {
        while (val > 0u && idx > 0) {
            idx = idx - 1;
            buf[idx] = (char) ('0' + (val % 10u));
            val = val / 10u;
        }
    }
    vex_write_raw(&buf[idx]);
}

static u64 vex_hash_header(u64 typeId, u64 length, u64 pointer)
{
    u64 h = typeId ^ (length * 0x9E3779B97F4A7C15ULL) ^ (pointer * 0xBF58476D1CE4E5B9ULL);
    h = (h ^ (h >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    h = (h ^ (h >> 27u)) * 0x94D049BB133111EBULL;
    h = h ^ (h >> 31u);
    return h;
}

static void *vex_os_map_pages(bytes byteCount)
{
    bytes aligned = vex_align_up(byteCount, VEX_PAGE_SIZE);
#if defined(_WIN32)
    return VirtualAlloc(nullptr, aligned, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void *p = mmap(nullptr, aligned, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) {
        return nullptr;
    }
    return p;
#endif
}

static fn vex_os_unmap_pages(void *ptr, bytes byteCount)
{
    if (!ptr || byteCount == 0u) {
        return;
    }
    bytes aligned = vex_align_up(byteCount, VEX_PAGE_SIZE);
#if defined(_WIN32)
    (discard) VirtualFree(ptr, 0u, MEM_RELEASE);
#else
    (discard) munmap(ptr, aligned);
#endif
}

static VexArenaChunk *vex_chunk_new(bytes minBytes)
{
    bytes bodySize = minBytes > VEX_DEFAULT_CHUNK_BYTES ? minBytes : VEX_DEFAULT_CHUNK_BYTES;
    bytes total = vex_align_up(sizeof(VexArenaChunk) + VEX_MEMORY_PAYLOAD_ALIGN + bodySize, VEX_PAGE_SIZE);
    u8 *mem = (u8*) vex_os_map_pages(total);
    if (!mem) {
        return nullptr;
    }
    VexArenaChunk *chunk = (VexArenaChunk*) mem;
    (*chunk).base = mem;
    (*chunk).capBytes = total;
    (*chunk).offset = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
    (*chunk).next = nullptr;
    return chunk;
}

static bool vex_arena_can_grow(const VexArena *arena, bytes needTotal)
{
    if ((*arena).byteBudget > 0u && (*arena).totalAllocated + needTotal > (*arena).byteBudget) {
        return false;
    }
    if ((*arena).maxPages > 0u) {
        bytes maxBytes = (*arena).maxPages << VEX_PAGE_SHIFT;
        if ((*arena).totalAllocated + needTotal > maxBytes) {
            return false;
        }
    }
    return true;
}

static VexArena *vex_ensure_default_arena(void)
{
    if (!s_vex_ctx.arena) {
        s_vex_ctx.arena = &s_default_arena;
    }
    if (!s_vex_ctx.temp) {
        s_vex_ctx.temp = &s_default_temp;
    }
    return s_vex_ctx.arena;
}

#if !defined(_WIN32)
static fn vex_sig_handler(i32 sig)
{
    vex_write_raw("\n[VEX FATAL SIGNAL] signal=");
    vex_write_u64_dec((u64) sig);
    vex_write_raw("\ntip: inspect the backtrace below and run under --debug for bounds/handle diagnostics\n");
#if defined(__APPLE__) || defined(__linux__)
    void *frames[32];
    int n = backtrace(frames, 32);
    if (n > 0) {
        backtrace_symbols_fd(frames, n, VEX_STDERR_FD);
    }
#endif
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, nullptr);
    raise(sig);
}
#endif

fn vex_runtime_init(void)
{
    (discard) vex_ensure_default_arena();
#if !defined(_WIN32)
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = vex_sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    sigaction(SIGILL, &sa, nullptr);
#endif
}

fn vex_runtime_shutdown(void)
{
    vex_arena_destroy(&s_default_temp);
    vex_arena_destroy(&s_default_arena);
    s_vex_ctx.arena = nullptr;
    s_vex_ctx.temp = nullptr;
}

VexContext vex_ctx_current(void)
{
    (discard) vex_ensure_default_arena();
    return s_vex_ctx;
}

VexArena *vex_ctx_arena(void)
{
    return vex_ensure_default_arena();
}

VexArena *vex_ctx_temp(void)
{
    (discard) vex_ensure_default_arena();
    return s_vex_ctx.temp;
}

VexContext vex_ctx_push(VexArena *arena)
{
    VexContext prev = vex_ctx_current();
    if (arena) {
        s_vex_ctx.arena = arena;
    }
    return prev;
}

fn vex_ctx_pop(VexContext prev)
{
    s_vex_ctx = prev;
}

VexArena *vex_arena_create(bytes byteBudget, bytes maxPages)
{
    bytes metaBytes = vex_align_up(sizeof(VexArena), VEX_PAGE_SIZE);
    VexArena *arena = (VexArena*) vex_os_map_pages(metaBytes);
    if (!arena) {
        return nullptr;
    }
    (*arena).head = nullptr;
    (*arena).tail = nullptr;
    (*arena).byteBudget = byteBudget;
    (*arena).maxPages = maxPages;
    (*arena).totalAllocated = 0u;
    (*arena).activeBytes = 0u;
    (*arena).exhaustionCount = 0u;
    (*arena).owned = true;
    return arena;
}

fn vex_arena_destroy(VexArena *arena)
{
    if (!arena) {
        return;
    }
    VexArenaChunk *c = (*arena).head;
    while (c) {
        VexArenaChunk *next = (*c).next;
        vex_chunk_unregister((*c).base);
        vex_os_unmap_pages((*c).base, (*c).capBytes);
        c = next;
    }
    (*arena).head = nullptr;
    (*arena).tail = nullptr;
    (*arena).totalAllocated = 0u;
    (*arena).activeBytes = 0u;
    if ((*arena).owned) {
        vex_os_unmap_pages(arena, sizeof(VexArena));
    }
}

fn vex_arena_reset(VexArena *arena)
{
    if (!arena || !(*arena).head) {
        return;
    }
    VexArenaChunk *first = (*arena).head;
    VexArenaChunk *extra = (*first).next;
    while (extra) {
        VexArenaChunk *next = (*extra).next;
        (*arena).totalAllocated = (*arena).totalAllocated - (*extra).capBytes;
        vex_chunk_unregister((*extra).base);
        vex_os_unmap_pages((*extra).base, (*extra).capBytes);
        extra = next;
    }
    (*first).next = nullptr;
    (*first).offset = vex_align_up(sizeof(VexArenaChunk), VEX_MEMORY_PAYLOAD_ALIGN);
    (*arena).tail = first;
    (*arena).activeBytes = 0u;
}

bytes vex_arena_active_bytes(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return (*arena).activeBytes;
}

bytes vex_arena_total_allocated(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return (*arena).totalAllocated;
}

u64 vex_arena_exhaustions(const VexArena *arena)
{
    if (!arena) {
        return 0u;
    }
    return atomic_load(&(*arena).exhaustionCount);
}

void *vex_arena_try_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId)
{
    if (!arena) {
        arena = vex_ensure_default_arena();
    }
    bytes alignedPayload = vex_align_up(sz > 0u ? sz : 1u, VEX_MEMORY_PAYLOAD_ALIGN);
    bytes totalNeed = VEX_MEMORY_HEADER_SIZE + alignedPayload;

    VexArenaChunk *c = (*arena).tail;
    if (!c || vex_align_up((*c).offset, VEX_MEMORY_PAYLOAD_ALIGN) + totalNeed > (*c).capBytes) {
        bytes chunkMin = totalNeed + 64u;
        bytes predicted = vex_align_up(
            sizeof(VexArenaChunk) + VEX_MEMORY_PAYLOAD_ALIGN +
            (chunkMin > VEX_DEFAULT_CHUNK_BYTES ? chunkMin : VEX_DEFAULT_CHUNK_BYTES),
            VEX_PAGE_SIZE);
        if (!vex_arena_can_grow(arena, predicted)) {
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
        VexArenaChunk *next = vex_chunk_new(chunkMin);
        if (!next) {
            atomic_fetch_add(&(*arena).exhaustionCount, 1u);
            return nullptr;
        }
        vex_chunk_register((*next).base, (*next).capBytes, arena);
        (*arena).totalAllocated = (*arena).totalAllocated + (*next).capBytes;
        if (!(*arena).head) {
            (*arena).head = next;
        } else {
            (*(*arena).tail).next = next;
        }
        (*arena).tail = next;
        c = next;
    }

    bytes hdrOff = vex_align_up((*c).offset, VEX_MEMORY_PAYLOAD_ALIGN);
    u8 *hdrPtr = (*c).base + hdrOff;
    u8 *payload = hdrPtr + VEX_MEMORY_HEADER_SIZE;
    memset(payload, 0, sz);

    u32 gen = atomic_fetch_add(&s_vex_gen_counter, 1u);
    if (gen == 0u) {
        gen = atomic_fetch_add(&s_vex_gen_counter, 1u);
    }
    u64 fullId = VEX_MEMORY_SUGAR_VALUE | (((u64) gen) << 16u) | (typeTag & 0xFFFFULL);
    VexMemoryHeader *hdr = (VexMemoryHeader*) hdrPtr;
    (*hdr).typeId = fullId;
    (*hdr).length = (u64) sz;
    (*hdr).pointer = (u64) (uintptr_t) payload;
    (*hdr).hash = vex_hash_header(fullId, (u64) sz, (*hdr).pointer);

    (*c).offset = hdrOff + totalNeed;
    (*arena).activeBytes = (*arena).activeBytes + sz;
    if (outHandleId) {
        *outHandleId = fullId;
    }
    return payload;
}

void *vex_arena_alloc(VexArena *arena, u64 typeTag, bytes sz, u64 *outHandleId)
{
    void *ptr = vex_arena_try_alloc(arena, typeTag, sz, outHandleId);
    if (!ptr) {
        vex_crash_dump("ARENA_EXHAUSTED", __FILE__, __LINE__,
                       "arena exhausted byte or page budget",
                       nullptr, arena,
                       "raise arena budget or reset transient scratch between frames");
    }
    return ptr;
}

static bool vex_handle_memory_fault(string kind, string file, u32 line, string msg,
                                    const void *ptr, const VexArena *arena, string tip)
{
    atomic_fetch_add(&s_vex_fault_count, 1u);
    if (atomic_load(&s_vex_fault_policy) == VEX_FAULT_RETURN_FALSE) {
        return false;
    }
    vex_crash_dump(kind, file, line, msg, ptr, arena, tip);
}

static bool vex_validate_header(const void *ptr, VexMemoryHeader **outHdr, VexArena **outOwner)
{
    VexArena *owner = vex_find_owner_arena(ptr);
    if (!owner) {
        return false;
    }
    VexMemoryHeader *hdr = (VexMemoryHeader*) ((u8*) (uintptr_t) ptr - VEX_MEMORY_HEADER_SIZE);
    if (((*hdr).typeId & VEX_MEMORY_SUGAR_MASK) != VEX_MEMORY_SUGAR_VALUE) {
        return false;
    }
    if ((*hdr).pointer != (u64) (uintptr_t) ptr) {
        return false;
    }
    if ((*hdr).hash != vex_hash_header((*hdr).typeId, (*hdr).length, (*hdr).pointer)) {
        return false;
    }
    if (outHdr) {
        *outHdr = hdr;
    }
    if (outOwner) {
        *outOwner = owner;
    }
    return true;
}

bool vex_arena_free_raw(VexArena *arena, void *ptr, string file, u32 line)
{
    if (!ptr) {
        return true;
    }
    if (ptr == VEX_FREED_SENTINEL) {
        return vex_handle_memory_fault("DOUBLE_FREE", file, line,
                                       "attempted to free FREED sentinel",
                                       ptr, arena,
                                       "clear or reconstruct object after deconstruct(obj)");
    }
    if ((((uintptr_t) ptr) & VEX_MEMORY_ALIGN_MASK) != 0u) {
        return vex_handle_memory_fault("MISALIGNED_FREE", file, line,
                                       "pointer violates 32-byte alignment floor",
                                       ptr, arena,
                                       "only free arena-allocated pointers, never stack or interior pointers");
    }
    while (atomic_flag_test_and_set_explicit(&s_free_lock, memory_order_acquire)) {
    }
    VexMemoryHeader *hdr = nullptr;
    VexArena *owner = nullptr;
    if (!vex_validate_header(ptr, &hdr, &owner)) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("INVALID_FREE", file, line,
                                       "double-free, foreign pointer, or tampered 32-byte header",
                                       ptr, arena,
                                       "fix the duplicate owner or clear the pointer on release");
    }
    if (arena && owner != arena) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("WRONG_ARENA_FREE", file, line,
                                       "attempted to free block into a non-owning arena",
                                       ptr, arena,
                                       "free blocks using their owning arena");
    }
    bytes len = (bytes) (*hdr).length;
    (*hdr).typeId = 0u;
    (*hdr).hash = 0u;
    (*hdr).length = 0u;
    (*hdr).pointer = (u64) (uintptr_t) VEX_FREED_SENTINEL;
    if (owner && (*owner).activeBytes >= len) {
        (*owner).activeBytes = (*owner).activeBytes - len;
    }
    atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
    return true;
}

bool vex_arena_free_handle(u64 *handleId, void **handlePtr, string file, u32 line)
{
    if (!handlePtr || !*handlePtr) {
        return true;
    }
    void *ptr = *handlePtr;
    if (ptr == VEX_FREED_SENTINEL || (handleId && *handleId == 0u)) {
        return vex_handle_memory_fault("DOUBLE_FREE", file, line,
                                       "double deconstruct on already-freed handle",
                                       ptr, nullptr,
                                       "do not call deconstruct(obj) twice without reconstructing");
    }
    while (atomic_flag_test_and_set_explicit(&s_free_lock, memory_order_acquire)) {
    }
    VexMemoryHeader *hdr = nullptr;
    VexArena *owner = nullptr;
    if (!vex_validate_header(ptr, &hdr, &owner)) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("INVALID_FREE", file, line,
                                       "handle points to invalid, foreign, or already-freed block",
                                       ptr, nullptr,
                                       "ensure aliases are not deconstructed twice");
    }
    if (handleId && (*hdr).typeId != *handleId) {
        atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
        return vex_handle_memory_fault("STALE_HANDLE_FREE", file, line,
                                       "handle generation mismatch on deconstruct",
                                       ptr, nullptr,
                                       "do not deconstruct stale alias handles");
    }
    bytes len = (bytes) (*hdr).length;
    (*hdr).typeId = 0u;
    (*hdr).hash = 0u;
    (*hdr).length = 0u;
    (*hdr).pointer = (u64) (uintptr_t) VEX_FREED_SENTINEL;
    if (owner && (*owner).activeBytes >= len) {
        (*owner).activeBytes = (*owner).activeBytes - len;
    }
    atomic_flag_clear_explicit(&s_free_lock, memory_order_release);
    if (handleId) {
        *handleId = 0u;
    }
    *handlePtr = VEX_FREED_SENTINEL;
    return true;
}

bool vex_mem_is_freed(const void *ptr)
{
    if (!ptr) {
        return false;
    }
    if (ptr == VEX_FREED_SENTINEL) {
        return true;
    }
    VexMemoryHeader *hdr = nullptr;
    return !vex_validate_header(ptr, &hdr, nullptr);
}

u64 vex_mem_type(const void *ptr)
{
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr)) {
        return 0u;
    }
    return (*hdr).typeId;
}

bytes vex_mem_length(const void *ptr)
{
    VexMemoryHeader *hdr = nullptr;
    if (!vex_validate_header(ptr, &hdr, nullptr)) {
        return 0u;
    }
    return (bytes) (*hdr).length;
}

fn vex_mem_set_fault_policy(VexFaultPolicy policy)
{
    atomic_store(&s_vex_fault_policy, (i32) policy);
}

u64 vex_mem_fault_count(void)
{
    return atomic_load(&s_vex_fault_count);
}

VexArenaMark vex_arena_enter(VexArena *arena)
{
    VexArenaMark m;
    m.arena = arena ? arena : vex_ctx_temp();
    m.chunk = (*m.arena).tail;
    m.offset = m.chunk ? (*m.chunk).offset : 0u;
    return m;
}

fn vex_arena_leave(VexArenaMark mark)
{
    if (!mark.arena) {
        return;
    }
    if (!mark.chunk) {
        vex_arena_reset(mark.arena);
        return;
    }
    VexArenaChunk *extra = (*mark.chunk).next;
    while (extra) {
        VexArenaChunk *next = (*extra).next;
        (*mark.arena).totalAllocated = (*mark.arena).totalAllocated - (*extra).capBytes;
        vex_chunk_unregister((*extra).base);
        vex_os_unmap_pages((*extra).base, (*extra).capBytes);
        extra = next;
    }
    (*mark.chunk).next = nullptr;
    (*mark.chunk).offset = mark.offset;
    (*mark.arena).tail = mark.chunk;
}

fn vex_throw_prefix(string file, u32 line)
{
    fprintf(stderr, "\x1b[1;31m[VEX THROW %s:%u]\x1b[0m ", file ? file : "?", line);
}

_Noreturn fn vex_crash_dump(string kind, string file, u32 line, string msg,
                            const void *ptr, const VexArena *arena, string tip)
{
    vex_write_raw("\nFATAL MEMORY FAULT [");
    vex_write_raw(kind ? kind : "CRASH");
    vex_write_raw("] at ");
    vex_write_raw(file ? file : "?");
    vex_write_raw(":");
    vex_write_u64_dec((u64) line);
    vex_write_raw("\n  reason: ");
    vex_write_raw(msg ? msg : "fault");
    if (ptr) {
        vex_write_raw("\n  ptr:    ");
        vex_write_hex((u64) (uintptr_t) ptr);
    }
    if (arena) {
        vex_write_raw("\n  arena:  ");
        vex_write_hex((u64) (uintptr_t) arena);
    }
    vex_write_raw("\n  tip:    ");
    vex_write_raw(tip ? tip : "do not silence faults; fix ownership or bounds");
    vex_write_raw("\n");
#if defined(__APPLE__) || defined(__linux__)
    void *frames[32];
    int n = backtrace(frames, 32);
    if (n > 0) {
        backtrace_symbols_fd(frames, n, VEX_STDERR_FD);
    }
#endif
    abort();
}

_Noreturn fn vex_crash_msg(string file, u32 line, string msg)
{
    vex_crash_dump("SYSTEM_CRASH", file, line, msg, nullptr, nullptr,
                   "inspect the invariant failure above");
}

_Noreturn fn vex_crash_now(string file, u32 line)
{
    vex_crash_dump("SYSTEM_CRASH", file, line, "explicit System.crash()", nullptr, nullptr,
                   "explicit trap triggered");
}

VexChars vex_chars_from_lit(VexArena *arena, string lit, bytes len)
{
    VexChars c;
    c.ptr = nullptr;
    c.len = 0u;
    if (!lit) {
        return c;
    }
    utf8 *buf = (utf8*) vex_arena_alloc(arena, 0x0001u, len + 1u, nullptr);
    if (len > 0u) {
        memcpy(buf, lit, len);
    }
    buf[len] = '\0';
    c.ptr = buf;
    c.len = len;
    return c;
}

VexChars vex_chars_alloc(VexArena *arena, bytes len)
{
    VexChars c;
    c.ptr = (utf8*) vex_arena_alloc(arena, 0x0001u, len + 1u, nullptr);
    c.len = len;
    return c;
}

VexChars vex_chars_slice(VexChars src, i64 start, i64 end, string file, u32 line)
{
    if (start < 0 || end < start || (bytes) end > src.len) {
        vex_crash_dump("SLICE_BOUNDS", file, line,
                       "chars sub-slice range out of bounds",
                       src.ptr, nullptr,
                       "ensure 0 <= start <= end <= c.len");
    }
    VexChars out;
    out.ptr = src.ptr + start;
    out.len = (bytes) (end - start);
    return out;
}

string vex_chars_to_string(VexArena *arena, VexChars c)
{
    if (!c.ptr) {
        return "";
    }
    utf8 *buf = (utf8*) vex_arena_alloc(arena, 0x0002u, c.len + 1u, nullptr);
    if (c.len > 0u) {
        memcpy(buf, c.ptr, c.len);
    }
    buf[c.len] = '\0';
    return buf;
}

bool vex_chars_eq(VexChars a, VexChars b)
{
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0u) {
        return true;
    }
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

bytes vex_str_len(string s)
{
    return s ? strlen(s) : 0u;
}

bool vex_str_eq(str a, str b)
{
    if (a == b) {
        return true;
    }
    if (!a || !b) {
        return false;
    }
    return strcmp(a, b) == 0;
}

string vex_str_slice(VexArena *arena, string s, i64 start, i64 end, string file, u32 line)
{
    bytes total = vex_str_len(s);
    if (start < 0 || end < start || (bytes) end > total) {
        vex_crash_dump("SLICE_BOUNDS", file, line,
                       "string sub-slice range out of bounds",
                       s, nullptr,
                       "ensure 0 <= start <= end <= s.len");
    }
    bytes len = (bytes) (end - start);
    utf8 *buf = (utf8*) vex_arena_alloc(arena, 0x0002u, len + 1u, nullptr);
    if (len > 0u) {
        memcpy(buf, s + start, len);
    }
    buf[len] = '\0';
    return buf;
}

VexSlice_string vex_args_from_argv(VexArena *arena, i32 argc, char **argv)
{
    VexSlice_string out;
    out.ptr = nullptr;
    out.len = 0u;
    if (argc <= 0 || !argv) {
        return out;
    }
    string *arr = (string*) vex_arena_alloc(arena, 0x0003u, (bytes) argc * sizeof(string), nullptr);
    for (i32 i = 0; i < argc; i++) {
        arr[i] = argv[i] ? argv[i] : "";
    }
    out.ptr = arr;
    out.len = (bytes) argc;
    return out;
}

void *vex_slice_alloc_raw(VexArena *arena, bytes elemSize, bytes count)
{
    if (count == 0u || elemSize == 0u) {
        return nullptr;
    }
    return vex_arena_alloc(arena, 0x0004u, elemSize * count, nullptr);
}

void *vex_block_copy_raw(VexArena *arena, const void *srcPtr, bytes elemSize, bytes count)
{
    if (!srcPtr || count == 0u || elemSize == 0u) {
        return nullptr;
    }
    bytes total = elemSize * count;
    void *dst = vex_arena_alloc(arena, 0x0004u, total, nullptr);
    memcpy(dst, srcPtr, total);
    return dst;
}
