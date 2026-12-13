# Copyright 2026 RenkuOS contributors.
# Distributed under the terms of the MIT License.
#
# CMake toolchain file: arm64 Haiku build of WebKit with clang 19 + lld, cross-compiled
# on an x86_64 Haiku host. Needs HAIKU_CLANG_ROOT and HAIKU_SYSROOT. See README-clang.md.

include(${CMAKE_CURRENT_LIST_DIR}/clang-common.cmake)

# Sysroot made by extract-hpkgs.sh (holds boot/system/develop/...), from
# -DHAIKU_SYSROOT=... or the environment.
if (NOT HAIKU_SYSROOT)
    set(HAIKU_SYSROOT "$ENV{HAIKU_SYSROOT}")
endif ()
# (Without the NOT HAIKU_SYSROOT test, an empty value would check the host's /boot/system.)
if (NOT HAIKU_SYSROOT OR NOT IS_DIRECTORY "${HAIKU_SYSROOT}/boot/system/develop/tools/lib/gcc/aarch64-unknown-haiku")
    message(FATAL_ERROR "HAIKU_SYSROOT must name the arm64 sysroot (with "
        "boot/system/develop/tools/lib/gcc/aarch64-unknown-haiku), as -DHAIKU_SYSROOT=... or in the "
        "environment; got '${HAIKU_SYSROOT}'. See Tools/haiku/README-clang.md.")
endif ()
set(HAIKU_SYSROOT "${HAIKU_SYSROOT}" CACHE PATH "arm64 Haiku sysroot")
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES HAIKU_SYSROOT)

set(CMAKE_SYSTEM_NAME Haiku)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_SYSROOT "${HAIKU_SYSROOT}")
set(CMAKE_C_COMPILER_TARGET aarch64-unknown-haiku)
set(CMAKE_CXX_COMPILER_TARGET aarch64-unknown-haiku)
set(CMAKE_ASM_COMPILER_TARGET aarch64-unknown-haiku)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# pkg-config must read the sysroot's .pc files, not the host's.
set(ENV{PKG_CONFIG_LIBDIR} "${HAIKU_SYSROOT}/boot/system/develop/lib/pkgconfig")
set(ENV{PKG_CONFIG_SYSROOT_DIR} "${HAIKU_SYSROOT}")
