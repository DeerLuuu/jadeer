# Independent verification tests for the A2 inspector tool (jadeer-jbc),
# contract docs/JADEER_JBC_TOOL_CONTRACT.md section 13.3.
#
# Self-contained: compiles the repository runtime sources into a private
# static library and compiles the tool sources from ../../tools/ read-only.
# Never modifies src/, include/, tools/, the root CMakeLists.txt, or docs.
# Judgment sources: the frozen A2 contract and the public API only; the t6
# self-test (tests/test_jbc_tool.c) is not read.
cmake_minimum_required(VERSION 3.20)
project(jadeer_jbc_tool_independent C)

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
    # RN-J: the tool gate injects j_host_builtins_set(CORE) and
    # bc_format.c performs load-time binding (verifier adds the source).
../../src/host_builtins.c
../../src/signal.c
../../src/rtf_process.c
../../src/rtf_path.c
../../src/rtf_fs_ext.c
../../src/rtf_log.c
../../src/rtf_random.c
)

add_library(jadeer_rt_jci STATIC ${RT_SOURCES})
target_include_directories(jadeer_rt_jci PUBLIC ../../include)

# The tool itself, compiled read-only from ../../tools/ (no source edits).
file(GLOB JCI_TOOLS_SOURCES CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/jbc_tool.c")
add_executable(jadeer-jbc ${JCI_TOOLS_SOURCES})
target_link_libraries(jadeer-jbc PRIVATE jadeer_rt_jci)
if(NOT MSVC)
    # POSIX: the runtime's math helpers resolve against libm.
    target_link_libraries(jadeer-jbc PRIVATE m)
    target_compile_options(jadeer-jbc PRIVATE -Wall -Wextra -Wpedantic)
endif()

foreach(t test_jci_cli test_jci_info test_jci_dump test_jci_validate
          test_jci_gc)
    add_executable(${t} ${t}.c)
    target_link_libraries(${t} PRIVATE jadeer_rt_jci)
    if(NOT MSVC)
        target_link_libraries(${t} PRIVATE m)
        target_compile_options(${t} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    # argv[1] of every test executable is the private tool path.
    add_test(NAME ${t} COMMAND $<TARGET_FILE:${t}> $<TARGET_FILE:jadeer-jbc>)
endforeach()
