<!-- Copyright 2026 RenkuOS contributors. Distributed under the terms of the MIT License. -->

# Building HaikuWebKit2 with clang

How to build the Haiku WebKit2 port (libWebKit, libJavaScriptCore, WebProcess, NetworkProcess, MiniBrowser, jsc) with clang 19 and lld, natively on x86_64 Haiku or cross-compiled for arm64 Haiku on an x86_64 Haiku host. The GCC build (the haikuwebkit2 recipe) is unchanged by any of this.

## What lives where

In the build system, applied automatically when the compiler is clang, so nothing of it reaches a GCC build:

- `Source/cmake/WebKitHeaderMap.cmake`: `USE_HEADER_MAPS` defaults to OFF for the Haiku port. With a header map, `#include <Node.h>` in Haiku's own headers (storage kit `BNode`) resolves to WebCore's `dom/Node.h`.
- `Source/cmake/OptionsHaiku.cmake`, `if (COMPILER_IS_CLANG)`: `-U__WINT_TYPE__` (both arches) and `-Xclang -fwchar-type=int -Xclang -fsigned-wchar` (arm64), so `wint_t`/`wchar_t` have GCC's types and C++ symbols that use them mangle the same as in GCC-built libraries (libstdc++). Plus `-Wno-error=undefined-inline -Wno-error=c++11-narrowing`: GCC only warns about these in Haiku port files.
- `Source/WTF/wtf/haiku/Muloti4Haiku.cpp`, built for clang on arm64 only: a hidden `__muloti4`. clang lowers 128-bit `__builtin_mul_overflow` (JSC Temporal) to this compiler-rt call; libgcc has no such function and Haiku has no compiler-rt. On x86_64 clang expands it inline, so the file is not built there.

In `Tools/haiku/`, used only when you pass them:

- `clang-x86_64.cmake`, `clang-arm64-cross.cmake` (both include `clang-common.cmake`): CMake toolchain files. Compiler and llvm tool paths from `HAIKU_CLANG_ROOT`, for arm64 the target triple and sysroot from `HAIKU_SYSROOT`, and the lld flags `-fuse-ld=lld -Wl,--no-rosegment,-z,norelro,-z,noseparate-code` (the segment layout Haiku's own build asks lld for). Each variable can be given as `-D` or in the environment; configure stops with an error naming the variable if it is unset or wrong.
- `extract-hpkgs.sh MANIFEST HPKG_DIR DEST`: checks the sha256 of every package listed in MANIFEST, then `package extract`s them into DEST. Stops before extracting anything if a package is missing or does not match.
- `llvm19-x86_64.sha256`: the clang/lld packages. `sysroot-arm64.sha256`: the 55 packages of the arm64 sysroot.

## Requirements

- An x86_64 Haiku (RenkuOS) host with the haikuwebkit2 recipe's `BUILD_PREREQUIRES` installed (cmake >= 4.3, ninja, perl, python3, ruby, gperf, bison, flex, m4, pkg_config, ...). For the native x86_64 build also the recipe's `BUILD_REQUIRES` (the `_devel` packages); the arm64 build takes those from the sysroot instead.
- About 25 GB of disk for one build tree and 28 GB of RAM at `-j12`. On a box that resets under full load, use a lower `-j`; ninja resumes where it stopped.
- Nothing is installed system-wide: clang and the sysroot are extracted into a work directory.

Below, `W` is the work directory and `SRC` the WebKit source tree:

```sh
W=/boot/home/wk2-build      # any directory
SRC=$W/src                  # this repository (a checkout or a git archive)
```

## 1. clang 19 and lld (both arches)

The compiler is HaikuPorts' llvm19 19.1.7, extracted rather than installed: `pkgman install llvm19_clang` would also upgrade gcc and gcc_syslibs (llvm19_libs needs libstdc++ 6.0.34 from gcc_syslibs 15, and gcc 13 pins gcc_syslibs 13), which changes the system's GCC.

Get the five packages listed in `llvm19-x86_64.sha256` from the HaikuPorts x86_64 repository (or copy them from any machine that has them), then check and extract them:

```sh
mkdir -p $W/hpkgs-llvm && cd $W/hpkgs-llvm
for f in $(grep -v '^#' $SRC/Tools/haiku/llvm19-x86_64.sha256 | awk '{print $2}'); do
	curl -fLO https://eu.hpkg.haiku-os.org/haikuports/master/x86_64/current/packages/$f
done
$SRC/Tools/haiku/extract-hpkgs.sh $SRC/Tools/haiku/llvm19-x86_64.sha256 $W/hpkgs-llvm $W/llvm
ln -s ../lib $W/llvm/bin/lib
export HAIKU_CLANG_ROOT=$W/llvm
$HAIKU_CLANG_ROOT/bin/clang --version
```

The `bin/lib -> ../lib` link is the lib-path trick: runtime_loader looks for libraries in `%A/lib` (next to the executable), so clang finds libLLVM and the extracted gcc_syslibs 15 libstdc++ in `$W/llvm/lib` without `LIBRARY_PATH`, which clang would also turn into `-L` link paths. clang itself uses the system's GCC for crtbegin, libgcc and the libstdc++ headers (native), or the sysroot's (arm64). The same `$W/llvm` serves both arches: its LLVM has the aarch64 target.

## 2. arm64 sysroot (arm64 only)

The 55 packages in `sysroot-arm64.sha256` are the runtime and devel packages of haiku, gcc_syslibs and every library the recipe build-requires (with their pkg-config dependencies), plus the arm64 gcc package (clang takes crtbeginS.o, crtendS.o, libgcc.a and the libstdc++ headers from it). They come from the RenkuOS arm64 package repository, https://renkuos.freemyip.com/repo/arm64/packages/, which today has 46 of them. The other nine (haiku and haiku_devel hrev60072_1704, lcms 2.19.1, and the older devel versions brotli_devel 1.2.0, libavif1.0_devel 1.4.2-1, libexecinfo_devel, libgpg_error_devel, libunistring_devel 1.3, woff2_devel) are only in the RenkuOS-build VM's package tree: `/boot/system/packages` and `/boot/home/rkmain/hp1212/RenkuOSPorts/packages`. Copy all 55 into one directory, then:

```sh
$SRC/Tools/haiku/extract-hpkgs.sh $SRC/Tools/haiku/sysroot-arm64.sha256 $W/hpkgs-arm64 $W/sysroot/boot/system
export HAIKU_SYSROOT=$W/sysroot
```

If a package is updated, update the manifest line (`sha256sum <file>`) in the same change.

## 3. Configure

The options are the recipe's `BUILD()` options without its GCC-only `CMAKE_CXX_FLAGS` (`-ftrack-macro-expansion=0 --param ggc-min-expand=10`). `HAIKU_CLANG_ROOT` (and for arm64 `HAIKU_SYSROOT`) must be set as above.

```sh
export DISABLE_ASLR=1
OPTS="-DPORT=Haiku -DCMAKE_BUILD_TYPE=Release
	-DCMAKE_INSTALL_PREFIX=/boot/system/apps/HaikuWebKit2
	-DCMAKE_INSTALL_RPATH=\$ORIGIN/../lib -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON
	-DENABLE_C_LOOP=OFF -DENABLE_JIT=ON -DENABLE_DFG_JIT=ON
	-DENABLE_FTL_JIT=OFF -DENABLE_SAMPLING_PROFILER=OFF -DENABLE_WEBASSEMBLY=OFF"
```

x86_64, native:

```sh
export PKG_CONFIG_LIBDIR=/boot/system/develop/lib/pkgconfig
cmake -S $SRC -B $W/out -G Ninja -DCMAKE_TOOLCHAIN_FILE=$SRC/Tools/haiku/clang-x86_64.cmake $OPTS
```

arm64, cross (the toolchain file points pkg-config at the sysroot):

```sh
cmake -S $SRC -B $W/out -G Ninja -DCMAKE_TOOLCHAIN_FILE=$SRC/Tools/haiku/clang-arm64-cross.cmake $OPTS
```

Configure prints `Linker variant in use: LLD`. Changing compiler flags needs a fresh build directory.

## 4. Build

```sh
ninja -C $W/out -j12
```

On a 16-thread Ryzen 9 8945HS a clean build of either arch takes about 14 minutes at `-j12` and 17 minutes at `-j8` (7588 steps on x86_64, 7589 on arm64; the -j12 figures are from the 2026-12-12 out-of-tree builds). Expect about 11300 warnings from clang (mostly `-Wignored-attributes` on WebKit's `[[clang::noescape]]`); none of them stop the build.

## 5. Install

As the recipe's `INSTALL()`, into a staging directory:

```sh
DESTDIR=$W/inst ninja -C $W/out install
cp $W/out/bin/MiniBrowser $W/inst/boot/system/apps/HaikuWebKit2/bin/
```

The recipe also types the Web Inspector files with `addattr` (see its `INSTALL()`); do the same if the inspector is needed. The result in `$W/inst/boot/system/apps/HaikuWebKit2` (bin, lib, data) is self-contained and runs from any directory, since the rpath is `$ORIGIN/../lib`. For arm64, copy it to an arm64 system.

## ABI notes

- Never mix GCC- and clang-built WebKit libraries (for example a clang libJavaScriptCore with a GCC libWebKit). Inside one build everything is consistent, but the two compilers choose different constructor variants and inline different functions, so the imports between WebKit's own libraries differ. Against system libraries (libroot, libbe, libstdc++, libgcc_s) both builds are compatible.
- arm64: clang uses TLS descriptors (`R_AARCH64_TLSDESC`), GCC uses `__tls_get_addr`. A clang arm64 build only loads on a RenkuOS whose runtime_loader supports TLSDESC (commit ff2012cefa, 2026-11-25). Older RenkuOS and upstream Haiku cannot load it.
- x86_64: clang uses the same general-dynamic TLS model as GCC (`R_X86_64_DTPMOD64`/`DTPOFF64`), so the clang build loads wherever the GCC build does. Do not add `-mtls-dialect=gnu2`: x86_64 runtime_loader has no TLSDESC support.
- The wchar flags above are what keeps `wint_t`/`wchar_t` mangling equal to GCC's. If they were lost, C++ symbols using those types would silently fail to bind against libstdc++.
- clang links the 128-bit division helpers (`__divti3` and friends) statically from libgcc.a, where GCC imports them from libgcc_s. No runtime difference.

## Known gaps

- `__muloti4` is a private copy of one compiler-rt builtin. The proper fix is compiler-rt builtins for Haiku, linked by clang's Haiku driver.
- The wchar flags belong in clang's Haiku target (LLVM) itself.
- clang builds are about 10% slower than GCC builds on Speedometer 3.1 on x86_64 (measured 2026-12-12); not investigated.
