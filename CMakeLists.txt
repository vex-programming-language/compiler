cmake_minimum_required(VERSION 3.20)
project(vex C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_executable(vexc
    compiler/vex_diag_gen.c
    compiler/vex_lex.c
    compiler/vex_parse.c
    compiler/vex_overseer.c
    compiler/vex_doctor.c
    compiler/vex_check.c
    compiler/vex_emit_c.c
    compiler/main.c
)

target_include_directories(vexc PRIVATE compiler runtime)
target_compile_options(vexc PRIVATE -Wall -Wextra -Wpedantic)
