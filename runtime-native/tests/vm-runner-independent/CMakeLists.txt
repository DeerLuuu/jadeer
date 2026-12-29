# Independent verification tests for the A1 native runner (jadeer-vm),
# contract docs/JADEER_VM_RUNNER_CONTRACT.md section 13.3.
#
# Self-contained: this directory compiles the repository runtime sources
# directly into a private static library and compiles the runner sources
# from ../../tools/ read-only into a private jadeer-vm executable.  It never
# modifies src/, include/, tools/, the root CMakeLists.txt, or any doc.
# Judgments come only from the frozen contract and the public API.
cmake_minimum_required(VERSION 3.20)
project(jadeer_vm_runner_independent C)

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
    # RN-J: bc_format.c's load-time builtin binding check requires the
    # host builtin registry (t2 note: verifier adds host_builtins.c).
../../src/host_builtins.c
../../src/signal.c
../../src/rtf_process.c
../../src/rtf_path.c
../../src/rtf_fs_ext.c
../../src/rtf_log.c
../../src/rtf_random.c
)

add_library(jadeer_rt_vmri STATIC ${RT_SOURCES})
target_include_directories(jadeer_rt_vmri PUBLIC ../../include)

# The runner itself, compiled read-only from ../../tools/vm_runner.c (the
# file is pinned; a tools/*.c glob would also pull t6's jbc_tool.c into
# this executable once A2 lands; no source edits).
add_executable(jadeer-vm "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/vm_runner.c")
target_link_libraries(jadeer-vm PRIVATE jadeer_rt_vmri)
if(NOT MSVC)
    # POSIX: the runtime's math helpers resolve against libm.
    target_link_libraries(jadeer-vm PRIVATE m)
endif()
if(NOT MSVC)
    target_compile_options(jadeer-vm PRIVATE -Wall -Wextra -Wpedantic)
endif()

foreach(t test_vmri_cli test_vmri_entry test_vmri_load test_vmri_errors
          test_vmri_gc)
    add_executable(${t} ${t}.c)
    target_link_libraries(${t} PRIVATE jadeer_rt_vmri)
    if(NOT MSVC)
        target_link_libraries(${t} PRIVATE m)
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    # argv[1] of every test executable is the private runner path.
    add_test(NAME ${t} COMMAND $<TARGET_FILE:${t}> $<TARGET_FILE:jadeer-vm>)
endforeach()
