# Runtime Foundations std.process helper (t3), built as a plain child process.
#
# t6 V-F2: rtf_proc_helper is spawned by test_rtf_process with a fully
# replaced environment (contract 4.3 / P-07 minimal-env cases) and is also
# copied into scratch directories by the Windows extension-probe test.  An
# AddressSanitizer-instrumented helper cannot start in those cases (the MSVC
# ASan runtime is a DLL that the loader can only find through PATH / the
# application directory).  The helper is a test fixture only, so build it
# from a directory scope whose compiler and linker flags carry no
# -fsanitize=address; every other target keeps its ASan instrumentation.
foreach(_rtf_flag_var
        CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE
        CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL
        CMAKE_EXE_LINKER_FLAGS CMAKE_EXE_LINKER_FLAGS_DEBUG
        CMAKE_EXE_LINKER_FLAGS_RELEASE
        CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO
        CMAKE_EXE_LINKER_FLAGS_MINSIZEREL)
    if(DEFINED ${_rtf_flag_var})
        string(REGEX REPLACE "[-/]fsanitize=address" ""
               _rtf_stripped "${${_rtf_flag_var}}")
        set(${_rtf_flag_var} "${_rtf_stripped}")
    endif()
endforeach()
unset(_rtf_flag_var)
unset(_rtf_stripped)

add_executable(rtf_proc_helper ${CMAKE_CURRENT_SOURCE_DIR}/../rtf_proc_helper.c)
if (WIN32)
    target_link_libraries(rtf_proc_helper PRIVATE shell32)
endif()
if (MSVC)
    target_compile_options(rtf_proc_helper PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(rtf_proc_helper PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Keep the executable next to the other test binaries (the CTest environment
# RTF_PROC_HELPER=$<TARGET_FILE:...> and the t6 harness both use the usual
# directory).  RUNTIME_OUTPUT_DIRECTORY alone keeps single-config generators
# (Ninja) at <build>/ and lets multi-config generators (VS) append their
# <Config>/ subdirectory, exactly like every other target.
set_target_properties(rtf_proc_helper PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
