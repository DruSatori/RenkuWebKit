# Copyright 2026 RenkuOS contributors.
# Distributed under the terms of the MIT License.
#
# Shared part of clang-x86_64.cmake and clang-arm64-cross.cmake: the llvm19
# tools and the lld flags. See README-clang.md.

# Directory with the extracted llvm19 packages (bin/clang, bin/ld.lld), from
# -DHAIKU_CLANG_ROOT=... or the environment. Cached, so cmake re-runs started
# by ninja find it too.
if (NOT HAIKU_CLANG_ROOT)
    set(HAIKU_CLANG_ROOT "$ENV{HAIKU_CLANG_ROOT}")
endif ()
if (NOT HAIKU_CLANG_ROOT OR NOT EXISTS "${HAIKU_CLANG_ROOT}/bin/clang" OR NOT EXISTS "${HAIKU_CLANG_ROOT}/bin/ld.lld")
    message(FATAL_ERROR "HAIKU_CLANG_ROOT must name the extracted llvm19 directory "
        "(with bin/clang and bin/ld.lld), as -DHAIKU_CLANG_ROOT=... or in the "
        "environment; got '${HAIKU_CLANG_ROOT}'. See Tools/haiku/README-clang.md.")
endif ()
set(HAIKU_CLANG_ROOT "${HAIKU_CLANG_ROOT}" CACHE PATH "Extracted llvm19 directory")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES HAIKU_CLANG_ROOT)

set(CMAKE_C_COMPILER "${HAIKU_CLANG_ROOT}/bin/clang")
set(CMAKE_CXX_COMPILER "${HAIKU_CLANG_ROOT}/bin/clang++")
set(CMAKE_ASM_COMPILER "${HAIKU_CLANG_ROOT}/bin/clang")
set(CMAKE_AR "${HAIKU_CLANG_ROOT}/bin/llvm-ar")
set(CMAKE_RANLIB "${HAIKU_CLANG_ROOT}/bin/llvm-ranlib")
set(CMAKE_NM "${HAIKU_CLANG_ROOT}/bin/llvm-nm")
set(CMAKE_OBJCOPY "${HAIKU_CLANG_ROOT}/bin/llvm-objcopy")
set(CMAKE_STRIP "${HAIKU_CLANG_ROOT}/bin/llvm-strip")

# lld with the segment layout Haiku's own build asks it for (build/jam/ArchitectureRules,
# clang branch). Not CMAKE_LINKER_TYPE: CMake has no linker-type table for Haiku.
set(_haiku_lld_flags "-fuse-ld=lld -Wl,--no-rosegment,-z,norelro,-z,noseparate-code")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${_haiku_lld_flags}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_haiku_lld_flags}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_haiku_lld_flags}")
