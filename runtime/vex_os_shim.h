#ifndef VEX_OS_SHIM_H
#define VEX_OS_SHIM_H

#include "vex_runtime.h"

u64 vex_os_arena_create(bytes byteBudget, bytes maxPages);
fn vex_os_arena_destroy(u64 raw);
fn vex_os_arena_reset(u64 raw);
bytes vex_os_arena_active_bytes(u64 raw);
bytes vex_os_arena_total_allocated(u64 raw);
u64 vex_os_arena_exhaustions(u64 raw);

u64 vex_os_temp_mark(void);
fn vex_os_temp_leave(u64 markRaw);
fn vex_os_temp_reset(void);

u64 vex_os_atomic_load_u64(u64 rawAddr);
fn vex_os_atomic_store_u64(u64 rawAddr, u64 val);
bool vex_os_atomic_cas_u32(u64 rawAddr, u32 expected, u32 desired);

i32 vex_os_file_open(string path, i32 mode);
i64 vex_os_file_read(i32 fd, VexChars buf, bytes maxBytes);
i64 vex_os_file_write_str(i32 fd, string data, bytes len);
i64 vex_os_file_write_chars(i32 fd, VexChars data);
i64 vex_os_file_seek(i32 fd, i64 offset, i32 whence);
i64 vex_os_file_size(string path);
bool vex_os_file_exists(string path);
bool vex_os_file_remove(string path);
fn vex_os_file_close(i32 fd);

i32 vex_os_platform_id(void);
string vex_os_platform_name(void);
bytes vex_os_page_size(void);
u32 vex_os_cpu_count(void);
u64 vex_os_random_u64(void);

#endif
