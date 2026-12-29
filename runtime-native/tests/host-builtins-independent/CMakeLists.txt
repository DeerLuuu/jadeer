# Independent verification tests for RN-J host builtins / native call ABI,
# contract docs/JADEER_HOST_BUILTINS_CONTRACT.md sections 12/13.
#
# Self-contained: this directory compiles the repository runtime sources
# (including the RN-J src/host_builtins.c) directly into a private static
# library and compiles both tools from ../../tools/ read-only into private
# executables.  It never modifies src/, include/, tools/, the root
# CMakeLists.txt, or any doc.  Judgment sources: the frozen RN-J contract,
# the public include/jadeer_rt.h API and the contract-mandated internal
# anchors (src/host_builtins.h core table / exact u64 split).  The t2
# self-test (tests/test_host_builtins.c) is not read.
#
# A1 Errata-C3 lesson: the tool sources are pinned as single files --
# tools/*.c glob here would pull both tools into both executables.
cmake_minimum_required(VERSION 3.20)
project(jadeer_host_builtins_independent C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

enable_testing()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
endif()

set(RT_SOURCES
    ../../src/gc.c
    ../../src/value.c
    ../../src/array.c
    ../../src/bigint.c
    ../../src/string.c
    ../../src/value_hash.c
    ../../src/tuple.c
    ../../src/dict.c
    ../../src/set.c
    ../../src/class.c
    ../../src/object.c
    ../../src/function.c
    ../../src/throwable.c
    ../../src/task.c
    ../../src/vm.c
../../src/lang_ops.c
../../src/intern.c
    ../../src/bc_format.c
    ../../src/platform.c
../../src/host_builtins.c
../../src/signal.c
../../src/rtf_process.c
../../src/rtf_path.c
../../src/rtf_fs_ext.c
../../src/rtf_log.c
../../src/rtf_random.c
)

add_library(jadeer_rt_hbi STATIC ${RT_SOURCES})
target_include_directories(jadeer_rt_hbi PUBLIC ../../include)
# Internal anchor header (contract 2.1/2.3/12: frozen core table per-field
# assertions and the exact u64 -> BigInt split helper).
target_include_directories(jadeer_rt_hbi PUBLIC ../../src)

# The tools, compiled read-only from pinned single sources.
add_executable(jadeer-vm "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/vm_runner.c")
add_executable(jadeer-jbc "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/jbc_tool.c")
foreach(t jadeer-vm jadeer-jbc)
    target_link_libraries(${t} PRIVATE jadeer_rt_hbi)
    if(NOT MSVC)
        # POSIX: the runtime's math helpers resolve against libm.
        target_link_libraries(${t} PRIVATE m)
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

foreach(t test_hbi_runner test_hbi_tool test_hbi_smoke test_hbi_gc)
    add_executable(${t} ${t}.c)
    target_link_libraries(${t} PRIVATE jadeer_rt_hbi)
    if(NOT MSVC)
        target_link_libraries(${t} PRIVATE m)
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    # argv[1] of every test executable is the private runner path and
    # argv[2] the private jbc tool path.
    add_test(NAME ${t} COMMAND $<TARGET_FILE:${t}>
             $<TARGET_FILE:jadeer-vm> $<TARGET_FILE:jadeer-jbc>)
endforeach()
