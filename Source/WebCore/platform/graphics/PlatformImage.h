/*
 * Copyright (C) 2020 Apple Inc. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#pragma once

#include <wtf/Compiler.h>

#if USE(CG)
#include <wtf/RetainPtr.h>
typedef struct CGImage* CGImageRef;
#elif USE(CAIRO)
#include "RefPtrCairo.h"
#elif USE(HAIKU)
#include <Bitmap.h>
#include <wtf/RefCounted.h>
#include <wtf/ThreadSafeRefCounted.h>
#include <functional>
#elif USE(SKIA)
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_BEGIN
#include <skia/core/SkImage.h>
WTF_IGNORE_WARNINGS_IN_THIRD_PARTY_CODE_END
#endif

namespace WebCore {

#if USE(CG)
using PlatformImagePtr = RetainPtr<CGImageRef>;
#elif USE(CAIRO)
using PlatformImagePtr = RefPtr<cairo_surface_t>;
#elif USE(HAIKU)

class BitmapRef;
class GraphicsContextHaiku;

// Stands for a GraphicsContextHaiku that drew bitmaps with DrawBitmapAsync, as long as it lives.
struct AsyncBitmapReader : ThreadSafeRefCounted<AsyncBitmapReader> {
    GraphicsContextHaiku* context { nullptr };
    uint64_t syncCount { 0 }; // times the context waited for all its async draws (main thread only)
};

// Waits until app_server has done the draws of bitmap sent by its asyncReader (GraphicsContextHaiku.cpp).
void syncAsyncReader(BitmapRef&);
// Whether syncAsyncReader would wait: app_server may not have drawn the bitmap yet.
bool asyncReadPending(const BitmapRef&);

/*
This wrapper class
* Makes BBitmap reference counted
* Allows running an action when it is destroyed
*/
class BitmapRef: public BBitmap, public RefCounted<BitmapRef>
{
public:
    BitmapRef(BRect r, uint32 f, color_space c, int32 b)
        : BBitmap(r, f, c, b)
    {
    }

    BitmapRef(BRect r, color_space c, bool v)
        : BBitmap(r, c, v)
    {
    }

    using BBitmap::BBitmap;

    BitmapRef(const BBitmap& other)
        : BBitmap(other)
    {
    }

    BitmapRef(const BitmapRef& other) = delete;

    ~BitmapRef()
    {
        syncAsyncReader(*this);
        if (onDestroy)
            onDestroy();
    }

    std::function<void()> onDestroy;

    // The context that last drew this bitmap with DrawBitmapAsync. app_server reads the pixels only
    // when it gets to the draw, so whatever changes or deletes the bitmap calls syncAsyncReader first.
    RefPtr<AsyncBitmapReader> asyncReader;
    // asyncReader's syncCount at that draw: once the count has moved on, app_server is done with it.
    uint64_t asyncReadSyncCount { 0 };
};

using PlatformImagePtr = RefPtr<BitmapRef>;
#elif USE(SKIA)
using PlatformImagePtr = sk_sp<SkImage>;
#endif

}
