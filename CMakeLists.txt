cmake_minimum_required(VERSION 3.20)
project(vex C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_executable(vexc
    compiler/c23/base/base.c
    compiler/c23/instance/instance.c
    compiler/c23/diag/diag.c
    compiler/c23/ast/ast.c
    compiler/c23/lex/lex.c
    compiler/c23/parse/parse.c
    compiler/c23/parse/parse_expr.c
    compiler/c23/parse/parse_stmt.c
    compiler/c23/overseer/overseer.c
    compiler/c23/mir/mir.c
    compiler/c23/doctor/doctor_cfg.c
    compiler/c23/doctor/doctor_proof.c
    compiler/c23/doctor/doctor.c
    compiler/c23/check/check_types.c
    compiler/c23/check/check_expr.c
    compiler/c23/check/check.c
    compiler/c23/substrate/substrate.c
    compiler/c23/compactor/compactor_write.c
    compiler/c23/compactor/compactor_read.c
    compiler/c23/compactor/compactor_emit.c
    compiler/c23/compactor/vex_emit_arm64_macos.c
    compiler/c23/emit/emit_gpu.c
    compiler/c23/emit/emit_c_types.c
    compiler/c23/emit/emit_c_expr.c
    compiler/c23/emit/emit_c.c
    compiler/c23/cli/cli.c
    compiler/c23/main.c
)

target_include_directories(vexc PRIVATE compiler/c23 runtime)
target_compile_options(vexc PRIVATE -Wall -Wextra -Wpedantic)
