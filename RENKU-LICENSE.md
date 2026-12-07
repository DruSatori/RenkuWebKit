# Licensing of RenkuWebKit

RenkuWebKit is a combination of code under several licenses. No single license covers the whole tree. The license that applies to a file is the one in that file's header or, where the file has none, the one of the directory it is in.

## WebKit

Code that comes from upstream WebKit keeps its original licenses and copyrights. Most of it is under the BSD 2-clause license or the GNU LGPL version 2 or 2.1. The license texts in this tree are:

- `Source/WebCore/LICENSE-APPLE` (the Apple BSD-style license)
- `Source/WebCore/LICENSE-LGPL-2`
- `Source/WebCore/LICENSE-LGPL-2.1`
- `Source/WebKitLegacy/LICENSE`
- `Source/WTF/LICENSE-LLVM.txt`, `LICENSE-libc++.txt`, `LICENSE-simde.txt` and `LICENSE-zmij.txt`, for the third-party code they name

There is no `LICENSE` file at the root of this tree or at the root of `Source/`. Third-party code under `Source/ThirdParty`, `Tools` and `PerformanceTests` carries its own license files and headers, which apply to it.

## Haiku port

The Haiku port comes from HaikuWebKit (https://codeberg.org/haiku/haikuwebkit), written by the Haiku WebKit contributors. That code keeps its authors' copyrights and the license in each file's header. Its history is preserved in this repository.

## Files written for RenkuWebKit

Files written for RenkuWebKit by Dru Satori and Druware Software Designs are under the MIT license below. They carry the header `Copyright (c) 2026 Dru Satori @ Druware Software Designs` with `SPDX-License-Identifier: MIT`. The test pages and images under `Tools/haiku-tests` that have no header are under the MIT license too, as are the documentation files `.github/README.md` and `RENKU-LICENSE.md`.

Files derived from the legacy Haiku WebKit API (`Source/WebKitLegacy/haiku/API`), such as those in `Source/WebKit/UIProcess/API/haiku`, keep their authors' copyrights and license. Our copyright line is added under theirs.

Our changes to existing files are contributed under the MIT license where the original license allows it. The file as a whole stays under its original license, and its existing copyright notices and license header remain.

## MIT license

Copyright (c) 2026 Dru Satori @ Druware Software Designs

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
