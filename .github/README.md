# RenkuWebKit

RenkuWebKit is a fork of [WebKit](https://github.com/WebKit/WebKit) that carries the WebKit2 (multi-process) port for RenkuOS and Haiku. It tracks upstream WebKit main and adds the Haiku port (`PORT=Haiku`: UI process API, `WebProcess`, `NetworkProcess`) on top of it. The browser that uses it is Kite, the RenkuOS web browser: https://github.com/DruSatori/Kite

## Branches

- `renku/main` is the default branch: upstream WebKit main merged with the Haiku port (the `haiku-webkit2` branch of https://codeberg.org/haiku/haikuwebkit) and the RenkuOS fixes on top. It was last merged with upstream main at `cc3435889706` (2026-12-06).
- `main` is an untouched mirror of upstream WebKit main. Nothing is committed to it directly.

## Building and packaging

The Haiku port is selected with `-DPORT=Haiku` and configured in `Source/cmake/OptionsHaiku.cmake`. It builds with CMake and Ninja. WebKitLegacy is not built on Haiku (`ENABLE_WEBKIT_LEGACY` is off), and WTF and bmalloc are linked once into `libJavaScriptCore`, as on PlayStation. The Haiku `netservices` private headers must be installed.

The package is built by the `haikuwebkit2` recipe in RenkuOSPorts (`haiku-libs/haikuwebkit2`). The recipe calls `cmake -S . -B WebKitBuild/Release -G Ninja -DPORT=Haiku -DCMAKE_BUILD_TYPE=Release`, with the LLInt and the baseline and DFG JITs enabled and the FTL JIT, the sampling profiler and WebAssembly disabled. It installs everything into a private directory (`apps/HaikuWebKit2`), so it can sit next to the legacy `haikuwebkit` package, whose `libJavaScriptCore` has the same soname. The recipe builds `?x86_64 ?arm64`. x86_64 is also built and tested on real hardware: RenkuOS x86_64 on an AMD Ryzen box.

## Status and known limits

- This is an early port, packaged for testing.
- There is no accelerated compositing or tile painting engine on Haiku yet. `ENABLE_GRAPHICS_CONTEXT_GL` and `USE_GRAPHICS_LAYER_TEXTURE_MAPPER` are off.
- WebKitLegacy is not built.
- Not enabled: FTL JIT, WebAssembly, the sampling profiler, MediaSource, MediaStream, EME and geolocation (see `Source/cmake/OptionsHaiku.cmake` and the recipe).

## Issues

Report problems with this fork in this repository's issue tracker. Problems that also happen on upstream WebKit belong at https://bugs.webkit.org.

## Authorship

The Haiku port was written by the Haiku WebKit contributors. The Haiku-specific changes added in this fork were written with assistance from Claude (an AI model) and tested on RenkuOS. See [RENKU-LICENSE.md](../RENKU-LICENSE.md) for licensing.
