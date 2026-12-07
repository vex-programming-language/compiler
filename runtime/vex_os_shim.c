#include "vex_os_shim.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <stdlib.h>
#endif

u64 vex_os_arena_create(bytes byteBudget, bytes maxPages)
{
    VexArena *a = vex_arena_create(byteBudget, maxPages);
    return (u64) (uintptr_t) a;
}

fn vex_os_arena_destroy(u64 raw)
{
    if (raw != 0u) {
        vex_arena_destroy((VexArena*) (uintptr_t) raw);
    }
}

fn vex_os_arena_reset(u64 raw)
{
    if (raw != 0u) {
        vex_arena_reset((VexArena*) (uintptr_t) raw);
    }
}

bytes vex_os_arena_active_bytes(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_active_bytes((const VexArena*) (uintptr_t) raw);
}

bytes vex_os_arena_total_allocated(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_total_allocated((const VexArena*) (uintptr_t) raw);
}

u64 vex_os_arena_exhaustions(u64 raw)
{
    if (raw == 0u) {
        return 0u;
    }
    return vex_arena_exhaustions((const VexArena*) (uintptr_t) raw);
}

u64 vex_os_temp_mark(void)
{
    VexArenaMark m = vex_arena_enter(vex_ctx_temp());
    return (u64) m.offset;
}

fn vex_os_temp_leave(u64 markRaw)
{
    VexArenaMark m;
    m.arena = vex_ctx_temp();
    m.chunk = nullptr;
    m.offset = (bytes) markRaw;
    if (m.arena) {
        vex_arena_reset(m.arena);
    }
    (void) m;
}

fn vex_os_temp_reset(void)
{
    vex_arena_reset(vex_ctx_temp());
}

u64 vex_os_atomic_load_u64(u64 rawAddr)
{
    if (rawAddr == 0u) {
        return 0u;
    }
    return atomic_load((atomic u64*) (uintptr_t) rawAddr);
}

fn vex_os_atomic_store_u64(u64 rawAddr, u64 val)
{
    if (rawAddr != 0u) {
        atomic_store((atomic u64*) (uintptr_t) rawAddr, val);
    }
}

bool vex_os_atomic_cas_u32(u64 rawAddr, u32 expected, u32 desired)
{
    if (rawAddr == 0u) {
        return false;
    }
    u32 exp = expected;
    return atomic_compare_exchange_strong((atomic u32*) (uintptr_t) rawAddr, &exp, desired);
}

i32 vex_os_file_open(string path, i32 mode)
{
    if (!path) {
        return -1;
    }
    int flags = O_RDONLY;
    if (mode == 1) {
        flags = O_WRONLY | O_CREAT | O_TRUNC;
    } else if (mode == 2) {
        flags = O_RDWR | O_CREAT;
    } else if (mode == 3) {
        flags = O_WRONLY | O_CREAT | O_APPEND;
    }
    return (i32) open(path, flags, 0644);
}

i64 vex_os_file_read(i32 fd, VexChars buf, bytes maxBytes)
{
    if (fd < 0 || !buf.ptr || maxBytes == 0u) {
        return -1;
    }
    bytes cap = maxBytes < buf.len ? maxBytes : buf.len;
    ssize_t n = read((int) fd, buf.ptr, cap);
    if (n < 0) {
        return -1;
    }
    return (i64) n;
}

i64 vex_os_file_write_str(i32 fd, string data, bytes len)
{
    if (fd < 0 || !data) {
        return -1;
    }
    bytes total = len > 0u ? len : strlen(data);
    ssize_t n = write((int) fd, data, total);
    return (i64) n;
}

i64 vex_os_file_write_chars(i32 fd, VexChars data)
{
    if (fd < 0 || !data.ptr) {
        return -1;
    }
    ssize_t n = write((int) fd, data.ptr, data.len);
    return (i64) n;
}

i64 vex_os_file_seek(i32 fd, i64 offset, i32 whence)
{
    if (fd < 0) {
        return -1;
    }
    off_t r = lseek((int) fd, (off_t) offset, (int) whence);
    return (i64) r;
}

i64 vex_os_file_size(string path)
{
    if (!path) {
        return -1;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    return (i64) st.st_size;
}

bool vex_os_file_exists(string path)
{
    if (!path) {
        return false;
    }
    return access(path, F_OK) == 0;
}

bool vex_os_file_remove(string path)
{
    if (!path) {
        return false;
    }
    return unlink(path) == 0;
}

fn vex_os_file_close(i32 fd)
{
    if (fd >= 0) {
        close((int) fd);
    }
}

i32 vex_os_platform_id(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return 1;
#elif defined(__APPLE__) && defined(__x86_64__)
    return 2;
#elif defined(__linux__) && defined(__x86_64__)
    return 3;
#elif defined(__linux__) && defined(__aarch64__)
    return 4;
#elif defined(_WIN32) && defined(_M_X64)
    return 5;
#elif defined(_WIN32) && defined(_M_ARM64)
    return 6;
#else
    return 0;
#endif
}

string vex_os_platform_name(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
    return "VEX_PLATFORM_APPLE_SILICON";
#elif defined(__APPLE__) && defined(__x86_64__)
    return "VEX_PLATFORM_APPLE_X86_64";
#elif defined(__linux__) && defined(__x86_64__)
    return "VEX_PLATFORM_LINUX_X86_64";
#elif defined(__linux__) && defined(__aarch64__)
    return "VEX_PLATFORM_LINUX_ARM64";
#elif defined(_WIN32) && defined(_M_X64)
    return "VEX_PLATFORM_WINDOWS_X86_64";
#elif defined(_WIN32) && defined(_M_ARM64)
    return "VEX_PLATFORM_WINDOWS_ARM64";
#else
    return "VEX_PLATFORM_UNKNOWN";
#endif
}

bytes vex_os_page_size(void)
{
    return (bytes) VEX_PAGE_SIZE;
}

u32 vex_os_cpu_count(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (u32) n : 1u;
}

u64 vex_os_random_u64(void)
{
    u64 val = 0u;
#if defined(__APPLE__)
    arc4random_buf(&val, sizeof(val));
#else
    val = 0x9E3779B97F4A7C15ULL;
#endif
    return val;
}
