cmake_minimum_required(VERSION 3.20)
project(jadeer_runtime C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(jadeer_rt STATIC
    src/gc.c
    src/value.c
    src/array.c
    src/bigint.c
    src/string.c
    src/value_hash.c
    src/tuple.c
    src/dict.c
    src/set.c
    src/class.c
    src/object.c
    src/function.c
    src/throwable.c
    src/task.c
    src/vm.c
    src/lang_ops.c
    src/bc_format.c
    src/platform.c
    src/host_builtins.c
)

target_include_directories(jadeer_rt
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if (MSVC)
    target_compile_options(jadeer_rt PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jadeer_rt PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(test_gc tests/test_gc.c)
target_link_libraries(test_gc PRIVATE jadeer_rt)
add_test(NAME test_gc COMMAND test_gc)

add_executable(test_values tests/test_values.c)
target_link_libraries(test_values PRIVATE jadeer_rt)
add_test(NAME test_values COMMAND test_values)

add_executable(test_bigint tests/test_bigint.c)
target_link_libraries(test_bigint PRIVATE jadeer_rt)
add_test(NAME test_bigint COMMAND test_bigint)

add_executable(test_bigint_arithmetic tests/test_bigint_arithmetic.c)
target_link_libraries(test_bigint_arithmetic PRIVATE jadeer_rt)
target_include_directories(test_bigint_arithmetic PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_bigint_arithmetic COMMAND test_bigint_arithmetic)

add_executable(test_collections tests/test_collections.c)
target_link_libraries(test_collections PRIVATE jadeer_rt)
add_test(NAME test_collections COMMAND test_collections)

add_executable(test_objects tests/test_objects.c)
target_link_libraries(test_objects PRIVATE jadeer_rt)
target_include_directories(test_objects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_objects COMMAND test_objects)

add_executable(test_callable tests/test_callable.c)
target_link_libraries(test_callable PRIVATE jadeer_rt)
target_include_directories(test_callable PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_callable COMMAND test_callable)

add_executable(test_vm tests/test_vm.c)
target_link_libraries(test_vm PRIVATE jadeer_rt)
target_include_directories(test_vm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_vm COMMAND test_vm)

add_executable(test_exceptions tests/test_exceptions.c)
target_link_libraries(test_exceptions PRIVATE jadeer_rt)
target_include_directories(test_exceptions PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_exceptions COMMAND test_exceptions)

add_executable(test_exceptions_v1 tests/test_exceptions_v1.c)
target_link_libraries(test_exceptions_v1 PRIVATE jadeer_rt)
target_include_directories(test_exceptions_v1 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_exceptions_v1 COMMAND test_exceptions_v1)

add_executable(test_tasks tests/test_tasks.c)
target_link_libraries(test_tasks PRIVATE jadeer_rt)
target_include_directories(test_tasks PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_tasks COMMAND test_tasks)

add_executable(test_suspend tests/test_suspend.c)
target_link_libraries(test_suspend PRIVATE jadeer_rt)
target_include_directories(test_suspend PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_suspend COMMAND test_suspend)

add_executable(test_platform tests/test_platform.c)
target_link_libraries(test_platform PRIVATE jadeer_rt)
target_include_directories(test_platform PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_platform COMMAND test_platform)

add_executable(test_vm_language tests/test_vm_language.c)
target_link_libraries(test_vm_language PRIVATE jadeer_rt)
target_include_directories(test_vm_language PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_vm_language COMMAND test_vm_language)

add_executable(test_bytecode_format tests/test_bytecode_format.c)
target_link_libraries(test_bytecode_format PRIVATE jadeer_rt)
target_include_directories(test_bytecode_format PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_bytecode_format COMMAND test_bytecode_format)

add_executable(test_tuple_from_array tests/test_tuple_from_array.c)
target_link_libraries(test_tuple_from_array PRIVATE jadeer_rt)
target_include_directories(test_tuple_from_array PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_tuple_from_array COMMAND test_tuple_from_array)

add_executable(test_is_tag tests/test_is_tag.c)
target_link_libraries(test_is_tag PRIVATE jadeer_rt)
target_include_directories(test_is_tag PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_is_tag COMMAND test_is_tag)

add_executable(test_get_pending tests/test_get_pending.c)
target_link_libraries(test_get_pending PRIVATE jadeer_rt)
target_include_directories(test_get_pending PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_get_pending COMMAND test_get_pending)

if (MSVC)
    target_compile_options(test_values PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bigint PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bigint_arithmetic PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_collections PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_objects PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_callable PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_vm PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_exceptions PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_exceptions_v1 PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_tasks PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_suspend PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_platform PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_vm_language PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bytecode_format PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_tuple_from_array PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_is_tag PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_get_pending PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_values PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bigint PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bigint_arithmetic PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_collections PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_objects PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_callable PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_vm PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_exceptions PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_exceptions_v1 PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_tasks PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_suspend PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_platform PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_vm_language PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bytecode_format PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_tuple_from_array PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_is_tag PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_get_pending PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- A1: native .jbc runner (jadeer-vm) ------------------------------------

add_executable(jadeer-vm tools/vm_runner.c)
target_link_libraries(jadeer-vm PRIVATE jadeer_rt)
if (NOT MSVC)
    # POSIX: the runtime's math helpers resolve against libm.
    target_link_libraries(jadeer-vm PRIVATE m)
endif()
if (MSVC)
    target_compile_options(jadeer-vm PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jadeer-vm PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(test_vm_runner tests/test_vm_runner.c)
target_link_libraries(test_vm_runner PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_vm_runner PRIVATE m)
endif()
target_include_directories(test_vm_runner PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_vm_runner COMMAND test_vm_runner $<TARGET_FILE:jadeer-vm>)
if (MSVC)
    target_compile_options(test_vm_runner PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_vm_runner PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- A2: .jbc inspection tool (jadeer-jbc) ---------------------------------

add_executable(jadeer-jbc tools/jbc_tool.c)
target_link_libraries(jadeer-jbc PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(jadeer-jbc PRIVATE m)
endif()
if (MSVC)
    target_compile_options(jadeer-jbc PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jadeer-jbc PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(test_jbc_tool tests/test_jbc_tool.c)
target_link_libraries(test_jbc_tool PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_jbc_tool PRIVATE m)
endif()
target_include_directories(test_jbc_tool PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_jbc_tool COMMAND test_jbc_tool $<TARGET_FILE:jadeer-jbc>)
if (MSVC)
    target_compile_options(test_jbc_tool PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_jbc_tool PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- RN-J: host builtins / native call ABI (17th ctest target) --------------

add_executable(test_host_builtins tests/test_host_builtins.c)
target_link_libraries(test_host_builtins PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_host_builtins PRIVATE m)
endif()
target_include_directories(test_host_builtins PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_host_builtins COMMAND test_host_builtins)
if (MSVC)
    target_compile_options(test_host_builtins PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_host_builtins PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Unified native CLI (jadeer): build / run / check -----------------------
# Self-contained C11 front-end for the self-hosted compiler (stage1.jbc) and the
# native jadeer-vm.  It intentionally does not link jadeer_rt.

add_executable(jadeer tools/jadeer.c)
if (MSVC)
    target_compile_options(jadeer PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jadeer PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- jadeer CLI tests -------------------------------------------------------

add_executable(test_jadeer_cli tests/test_jadeer_cli.c)
add_test(NAME test_jadeer_cli COMMAND test_jadeer_cli)

add_executable(test_jadeer_fake_vm tests/fake_vm_for_cli.c)

add_executable(test_jadeer_cli_integration tests/test_jadeer_cli_integration.c)
add_test(NAME test_jadeer_cli_integration COMMAND test_jadeer_cli_integration $<TARGET_FILE:jadeer> $<TARGET_FILE:test_jadeer_fake_vm>)

if (MSVC)
    target_compile_options(test_jadeer_cli PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_fake_vm PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_cli_integration PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_jadeer_cli PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_fake_vm PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_cli_integration PRIVATE -Wall -Wextra -Wpedantic)
endif()
