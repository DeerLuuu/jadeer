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
    src/intern.c
    src/bc_format.c
    src/platform.c
    src/host_builtins.c
    src/signal.c
    src/rtf_process.c
    src/rtf_path.c
    src/rtf_fs_ext.c
    src/rtf_log.c
    src/rtf_random.c
    src/extension.c
)

target_include_directories(jadeer_rt
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# ---- JADEER_AUTO_GC_CONTRACT v1: swept-node free lists (R-PERF-1/R-PERF-2)
# Release/RelWithDebInfo/MinSizeRel default to ON; Debug configurations
# default to OFF so the Debug/ASan suites keep full per-node allocator
# visibility.  -DJADEER_GC_REUSE=OFF forces it off in every configuration.
option(JADEER_GC_REUSE
    "GC core: recycle swept object nodes through per-kind free lists (R-PERF-1). Default ON except Debug configurations (R-PERF-2)."
    ON)
if(JADEER_GC_REUSE)
    # Config-aware: Debug configurations compile with reuse disabled unless
    # a multi-config generator builds a non-Debug configuration.
    set(JADEER_GC_REUSE_DEF $<IF:$<CONFIG:Debug>,0,1>)
else()
    set(JADEER_GC_REUSE_DEF 0)
endif()
target_compile_definitions(jadeer_rt PRIVATE JADEER_GC_REUSE=${JADEER_GC_REUSE_DEF})

# ---- VM v3 profiling (Phase 0): per-instruction counter switch ------------
# The profiling counters live in JState and are always compiled in; only the
# per-instruction increment in the dispatch loop follows this option.  ON by
# default (contract section 13.2).  -DJADEER_VM_PROFILE_INST=OFF builds a
# comparison variant with the instruction counter compiled out.
option(JADEER_VM_PROFILE_INST
    "VM profiling: count executed instruction units in the dispatch loop (default ON)."
    ON)
if(JADEER_VM_PROFILE_INST)
    set(JADEER_VM_PROFILE_INST_DEF 1)
else()
    set(JADEER_VM_PROFILE_INST_DEF 0)
endif()
target_compile_definitions(jadeer_rt PRIVATE JADEER_VM_PROFILE_INST=${JADEER_VM_PROFILE_INST_DEF})

if (MSVC)
    target_compile_options(jadeer_rt PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(jadeer_rt PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(test_gc tests/test_gc.c)
target_link_libraries(test_gc PRIVATE jadeer_rt)
add_test(NAME test_gc COMMAND test_gc)

# ---- JADEER_AUTO_GC_CONTRACT v1: automatic GC core tests -------------------

add_executable(test_gc_auto tests/test_gc_auto.c)
target_link_libraries(test_gc_auto PRIVATE jadeer_rt)
target_include_directories(test_gc_auto PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# The test asserts free-list reuse behavior only when the library was built
# with it, mirroring the library's effective switch.
target_compile_definitions(test_gc_auto PRIVATE JADEER_TEST_GC_REUSE=${JADEER_GC_REUSE_DEF})
add_test(NAME test_gc_auto COMMAND test_gc_auto)

# ---- JADEER_AUTO_GC_CONTRACT v1: VM / allocation-path integration (t3) -----

add_executable(test_gc_vm_integration tests/test_gc_vm_integration.c)
target_link_libraries(test_gc_vm_integration PRIVATE jadeer_rt)
target_include_directories(test_gc_vm_integration PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_gc_vm_integration COMMAND test_gc_vm_integration)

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

add_executable(test_vm_profile tests/test_vm_profile.c)
target_link_libraries(test_vm_profile PRIVATE jadeer_rt)
target_include_directories(test_vm_profile PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(test_vm_profile PRIVATE JADEER_TEST_VM_PROFILE_INST=${JADEER_VM_PROFILE_INST_DEF})
add_test(NAME test_vm_profile COMMAND test_vm_profile)

add_executable(test_vm_v3_call tests/test_vm_v3_call.c)
target_link_libraries(test_vm_v3_call PRIVATE jadeer_rt)
target_include_directories(test_vm_v3_call PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_vm_v3_call COMMAND test_vm_v3_call)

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

add_executable(test_async_event_loop tests/test_async_event_loop.c)
target_link_libraries(test_async_event_loop PRIVATE jadeer_rt)
target_include_directories(test_async_event_loop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_async_event_loop COMMAND test_async_event_loop)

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

# ---- Closures batch 6: closure object / call dispatch / callable ops --------

add_executable(test_is_callable tests/test_is_callable.c)
target_link_libraries(test_is_callable PRIVATE jadeer_rt)
target_include_directories(test_is_callable PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_is_callable COMMAND test_is_callable)

add_executable(test_make_closure tests/test_make_closure.c)
target_link_libraries(test_make_closure PRIVATE jadeer_rt)
target_include_directories(test_make_closure PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_make_closure COMMAND test_make_closure)

add_executable(test_callable_arity tests/test_callable_arity.c)
target_link_libraries(test_callable_arity PRIVATE jadeer_rt)
target_include_directories(test_callable_arity PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_callable_arity COMMAND test_callable_arity)

add_executable(test_bind_method tests/test_bind_method.c)
target_link_libraries(test_bind_method PRIVATE jadeer_rt)
target_include_directories(test_bind_method PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_bind_method COMMAND test_bind_method)

add_executable(test_closure_call tests/test_closure_call.c)
target_link_libraries(test_closure_call PRIVATE jadeer_rt)
target_include_directories(test_closure_call PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_closure_call COMMAND test_closure_call)

# ---- t3 SI contract: JV_INT immediate + BigInt promotion -------------------

add_executable(test_small_int tests/test_small_int.c)
target_link_libraries(test_small_int PRIVATE jadeer_rt)
target_include_directories(test_small_int PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_small_int COMMAND test_small_int)

add_executable(test_small_int_ops tests/test_small_int_ops.c)
target_link_libraries(test_small_int_ops PRIVATE jadeer_rt)
target_include_directories(test_small_int_ops PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_small_int_ops COMMAND test_small_int_ops)

if (MSVC)
    target_compile_options(test_values PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bigint PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bigint_arithmetic PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_collections PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_objects PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_callable PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_vm PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_gc_vm_integration PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_exceptions PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_exceptions_v1 PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_tasks PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_suspend PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_async_event_loop PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_platform PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_vm_language PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bytecode_format PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_tuple_from_array PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_is_tag PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_get_pending PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_is_callable PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_make_closure PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_callable_arity PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_bind_method PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_closure_call PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_small_int PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_small_int_ops PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_values PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bigint PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bigint_arithmetic PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_collections PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_objects PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_callable PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_vm PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_gc_vm_integration PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_exceptions PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_exceptions_v1 PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_tasks PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_suspend PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_async_event_loop PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_platform PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_vm_language PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bytecode_format PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_tuple_from_array PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_is_tag PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_get_pending PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_is_callable PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_make_closure PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_callable_arity PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_bind_method PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_closure_call PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_small_int PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_small_int_ops PRIVATE -Wall -Wextra -Wpedantic)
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

# ---- async v1 end-to-end CLI (t4): real jadeer + real jadeer-vm -----------
# Compiles small .jde programs with the actual jadeer CLI and runs them on
# the actual jadeer-vm event-loop entry; output is captured through files.
add_executable(test_async_cli_e2e tests/test_async_cli_e2e.c)
add_test(NAME test_async_cli_e2e COMMAND test_async_cli_e2e $<TARGET_FILE:jadeer> $<TARGET_FILE:jadeer-vm>)
set_tests_properties(test_async_cli_e2e PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/..)

# ---- project creation command white-box tests (rollback fault injection) -----
# Separate from the existing CLI tests, which stay untouched.
add_executable(test_jadeer_project_commands ${CMAKE_CURRENT_SOURCE_DIR}/../tests/test_jadeer_project_commands.c)
add_test(NAME test_jadeer_project_commands COMMAND test_jadeer_project_commands)

# ---- generic CLI command extension tests (fake extension executable only) ---
add_executable(test_jadeer_cli_extension_foo tests/cli_extension_foo.c)
add_executable(test_jadeer_cli_extension tests/test_jadeer_cli_extension.c)
add_test(NAME test_jadeer_cli_extension COMMAND test_jadeer_cli_extension $<TARGET_FILE:jadeer> $<TARGET_FILE:test_jadeer_cli_extension_foo>)

if (MSVC)
    target_compile_options(test_jadeer_cli PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_fake_vm PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_cli_integration PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_async_cli_e2e PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_project_commands PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_cli_extension_foo PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(test_jadeer_cli_extension PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_jadeer_cli PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_fake_vm PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_cli_integration PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_async_cli_e2e PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_project_commands PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_cli_extension_foo PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(test_jadeer_cli_extension PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- t4 Range runtime tests (append-only target) ---------------------------

add_executable(test_range tests/test_range.c)
target_link_libraries(test_range PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_range PRIVATE m)
endif()
target_include_directories(test_range PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_range COMMAND test_range)
if (MSVC)
    target_compile_options(test_range PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_range PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- t5 String-method runtime tests (append-only target) -------------------

add_executable(test_string_methods tests/test_string_methods.c)
target_link_libraries(test_string_methods PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_string_methods PRIVATE m)
endif()
target_include_directories(test_string_methods PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_string_methods COMMAND test_string_methods)
if (MSVC)
    target_compile_options(test_string_methods PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_string_methods PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- t6 std.fs / std.env / std.io runtime tests (append-only target) -------

add_executable(test_std_fs_io tests/test_std_fs_io.c)
target_link_libraries(test_std_fs_io PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_std_fs_io PRIVATE m)
endif()
target_include_directories(test_std_fs_io PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_std_fs_io COMMAND test_std_fs_io)
if (MSVC)
    target_compile_options(test_std_fs_io PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_std_fs_io PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- t7 Array/Dictionary method runtime tests (append-only target) ---------

add_executable(test_collection_methods tests/test_collection_methods.c)
target_link_libraries(test_collection_methods PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_collection_methods PRIVATE m)
endif()
target_include_directories(test_collection_methods PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_collection_methods COMMAND test_collection_methods)
if (MSVC)
    target_compile_options(test_collection_methods PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_collection_methods PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- signal batch v1 (t4) runtime tests (append-only target) ---------------

add_executable(test_signal tests/test_signal.c)
target_link_libraries(test_signal PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_signal PRIVATE m)
endif()
target_include_directories(test_signal PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_signal COMMAND test_signal)
if (MSVC)
    target_compile_options(test_signal PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_signal PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.json (t2) runtime tests (append-only target) --

add_executable(test_rtf_json tests/test_rtf_json.c)
target_link_libraries(test_rtf_json PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_rtf_json PRIVATE m)
endif()
target_include_directories(test_rtf_json PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_rtf_json COMMAND test_rtf_json)
if (MSVC)
    target_compile_options(test_rtf_json PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_json PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.process (t3) helper + runtime tests -----------
#
# t6 V-F2: the helper is built from its own directory scope so that an
# AddressSanitizer configuration instruments the test binaries but NOT the
# child helper (an ASan-instrumented helper cannot start when
# test_rtf_process hands it a fully replaced environment without PATH, or
# when the Windows extension-probe test copies it into a scratch directory).
# See tests/rtf_proc_helper_target/CMakeLists.txt.

add_subdirectory(tests/rtf_proc_helper_target)

add_executable(test_rtf_process tests/test_rtf_process.c)
target_link_libraries(test_rtf_process PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_rtf_process PRIVATE m)
endif()
target_include_directories(test_rtf_process PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_dependencies(test_rtf_process rtf_proc_helper)
add_test(NAME test_rtf_process COMMAND test_rtf_process)
set_tests_properties(test_rtf_process PROPERTIES
    ENVIRONMENT "RTF_PROC_HELPER=$<TARGET_FILE:rtf_proc_helper>")
if (MSVC)
    target_compile_options(test_rtf_process PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_process PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.path (t4) runtime tests (append-only target) --

add_executable(test_rtf_path tests/test_rtf_path.c)
target_link_libraries(test_rtf_path PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_rtf_path PRIVATE m)
endif()
target_include_directories(test_rtf_path PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_rtf_path COMMAND test_rtf_path)
if (MSVC)
    target_compile_options(test_rtf_path PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_path PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.fs extensions (t4) runtime tests --------------

add_executable(test_rtf_fs_ext tests/test_rtf_fs_ext.c)
target_link_libraries(test_rtf_fs_ext PRIVATE jadeer_rt)
if (WIN32)
    # t7 R-F1 boundary case: ACL deny helper (GetNamedSecurityInfoW /
    # SetEntriesInAclW / SetNamedSecurityInfoW) is in advapi32.
    target_link_libraries(test_rtf_fs_ext PRIVATE advapi32)
endif()
if (NOT MSVC)
    target_link_libraries(test_rtf_fs_ext PRIVATE m)
endif()
target_include_directories(test_rtf_fs_ext PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_rtf_fs_ext COMMAND test_rtf_fs_ext)
if (MSVC)
    target_compile_options(test_rtf_fs_ext PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_fs_ext PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.log (t5) runtime tests (append-only target) ---

add_executable(test_rtf_log tests/test_rtf_log.c)
target_link_libraries(test_rtf_log PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_rtf_log PRIVATE m)
endif()
target_include_directories(test_rtf_log PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_rtf_log COMMAND test_rtf_log)
if (MSVC)
    target_compile_options(test_rtf_log PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_log PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- Runtime Foundations std.random (t5) runtime tests (append-only) -------

add_executable(test_rtf_random tests/test_rtf_random.c)
target_link_libraries(test_rtf_random PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_rtf_random PRIVATE m)
endif()
target_include_directories(test_rtf_random PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME test_rtf_random COMMAND test_rtf_random)
if (MSVC)
    target_compile_options(test_rtf_random PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_rtf_random PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- generic native extension ABI v1: product-neutral smoke fixture + test --
# The fixture is a plain test DLL (not an adapter, never installed): it exports
# jadeer_extension_v1 and is loaded only by the generic loader in extension.c.

add_library(ext_fixture_smoke SHARED tests/ext_fixture/ext_smoke.c)
target_include_directories(ext_fixture_smoke PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/include)
set_target_properties(ext_fixture_smoke PROPERTIES
    OUTPUT_NAME "ext-smoke"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ext_fixture_smoke"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ext_fixture_smoke"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ext_fixture_smoke")
if (MSVC)
    target_compile_options(ext_fixture_smoke PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(ext_fixture_smoke PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(test_extension tests/test_extension.c)
target_link_libraries(test_extension PRIVATE jadeer_rt)
if (NOT MSVC)
    target_link_libraries(test_extension PRIVATE m)
endif()
target_compile_definitions(test_extension PRIVATE _CRT_SECURE_NO_WARNINGS=1)
target_include_directories(test_extension PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_dependencies(test_extension ext_fixture_smoke)
add_test(NAME test_extension COMMAND test_extension $<TARGET_FILE:ext_fixture_smoke>)
if (MSVC)
    target_compile_options(test_extension PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_extension PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ---- generic native extension ABI v1: CLI end-to-end (Windows) -------------
# Drives the real jadeer.exe (stage1 compiler) and jadeer-vm.exe from fresh
# temp working directories; needs the self-hosted build/selfhost/stage1.jbc in
# the repository root (set up by scripts/selfhost-bootstrap.ps1).
if (WIN32)
    add_test(NAME test_extension_e2e COMMAND powershell -NoProfile -ExecutionPolicy Bypass
        -File "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_extension_e2e.ps1"
        -Jadeer $<TARGET_FILE:jadeer>
        -Vm $<TARGET_FILE:jadeer-vm>
        -Jbc $<TARGET_FILE:jadeer-jbc>
        -FixtureDll $<TARGET_FILE:ext_fixture_smoke>
        -RepoRoot "${CMAKE_CURRENT_SOURCE_DIR}/..")
    set_tests_properties(test_extension_e2e PROPERTIES TIMEOUT 900)
endif()
