# Independent verification tests for Stage RN-A (contract
# docs/RUNTIME_NATIVE_VALUE_TYPES_CONTRACT.md section 7). This directory is
# self-contained: it compiles the repository implementation sources directly
# and never modifies the root CMakeLists.txt.
cmake_minimum_required(VERSION 3.20)
project(jadeer_rt_independent C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

enable_testing()

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8)
endif()

set(RT_SOURCES
    ../../src/value.c
    ../../src/bigint.c
    ../../src/string.c
    ../../src/value_hash.c
    ../../src/tuple.c
    ../../src/dict.c
    ../../src/set.c
    ../../src/gc.c
    ../../src/array.c
    ../../src/class.c
    ../../src/object.c
    ../../src/function.c
    ../../src/vm.c
    ../../src/throwable.c
    ../../src/task.c
    ../../src/platform.c
    ../../src/lang_ops.c
    ../../src/intern.c
    ../../src/bc_format.c
../../src/host_builtins.c
../../src/signal.c
../../src/rtf_process.c
../../src/rtf_path.c
../../src/rtf_fs_ext.c
../../src/rtf_log.c
../../src/rtf_random.c
)

add_library(jadeer_rt_ind STATIC ${RT_SOURCES})
target_include_directories(jadeer_rt_ind PUBLIC ../../include)

# ---- JADEER_AUTO_GC_CONTRACT v1: swept-node free lists (R-PERF-1/R-PERF-2)
# Same default as the root project: ON except Debug configurations.
option(JADEER_GC_REUSE
    "GC core: recycle swept object nodes through per-kind free lists (R-PERF-1). Default ON except Debug configurations (R-PERF-2)."
    ON)
if(JADEER_GC_REUSE)
    set(JADEER_GC_REUSE_DEF $<IF:$<CONFIG:Debug>,0,1>)
else()
    set(JADEER_GC_REUSE_DEF 0)
endif()
target_compile_definitions(jadeer_rt_ind PRIVATE JADEER_GC_REUSE=${JADEER_GC_REUSE_DEF})


foreach(t test_rna_value test_rna_bigint test_rna_string test_rna_gc
          test_rnb_hash test_rnb_array test_rnb_tuple test_rnb_dict
          test_rnb_set test_rnb_gc
          test_rnc_class test_rnc_object test_rnc_function
          test_rnc_callable test_rnc_gc
          test_vm0_value test_vm0_exec test_vm0_call
          test_vm0_error test_vm0_gc
          test_rnd_throwable test_rnd_exec test_rnd_finally
          test_rnd_error test_rnd_gc
          test_rne_task test_rne_sched test_rne_exc test_rne_gc
          test_rnf_await test_rnf_yield test_rnf_snapshot
          test_rnf_error test_rnf_gc
          test_rng_file test_rng_dir test_rng_stdio
          test_rng_process test_rng_error test_rng_gc
          test_rnh_divmod test_rnh_pow test_rnh_bits
          test_rnh_shift test_rnh_i64 test_rnh_errors test_rnh_gc
          test_rnia_containers test_rnia_object test_rnia_method
          test_rnia_global test_rnia_arith test_rnia_error test_rnia_gc
          test_rnib_format test_rnib_roundtrip test_rnib_validate
          test_rnib_file test_rnib_gc test_rnib_deep
          test_rnj_registry test_rnj_call test_rnj_format
          test_rnj_error test_rnj_gc)
    add_executable(${t} ${t}.c)
    target_link_libraries(${t} PRIVATE jadeer_rt_ind)
    # White-box ABI checks use the frozen internal layouts (contract 2.1/3.1).
    target_include_directories(${t} PRIVATE ../../src)
    add_test(NAME ${t} COMMAND $<TARGET_FILE:${t}>)
endforeach()
