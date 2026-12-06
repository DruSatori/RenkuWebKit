/*
 * Copyright (C) 2014 Haiku, Inc.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE INC. AND ITS CONTRIBUTORS ``AS IS''
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO,
 * THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL APPLE INC. OR ITS CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF
 * THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "ShareableBitmap.h"

#include "BitmapImage.h"
#include "GraphicsContext.h"
#include "GraphicsContextHaiku.h"
#include "IntRect.h"
#include "NotImplemented.h"

#include <Bitmap.h>
#include <View.h>

namespace WebCore {

// Creates a BBitmap (actually BitmapRef) that reads image data from the
// address given by data(). This address is in shared memory. The idea is
// that multiple processes can point to the same underlying bitmap data.
// One can draw, and the other can display.
// Only a bitmap that is drawn into should accept views: app_server then makes an offscreen window
// for it, which costs several round trips to create and to delete.
static PlatformImagePtr createBitmapOnSharedMemory(ShareableBitmap& shareable, uint32 flags)
{
    status_t status;

    // Get area id of shared memory
    const void* address = shareable.span().data();
    area_id area = area_for((void*)address);
    ASSERT(area >= B_OK);

    // Get offset in area to put our BBitmap
    area_info areaInfo;
    status = get_area_info(area, &areaInfo);
    ASSERT(status == B_OK);
    ptrdiff_t offset = (ptrdiff_t)address - (ptrdiff_t)areaInfo.address;

#if USE(UNIX_DOMAIN_SOCKETS)
    // We are on UNIX's implementation of shared memory. UNIX's shared memory
    // doesn't have B_CLONEABLE_AREA by default. We need it enabled so that the
    // app server can clone it and manipulate the bitmap.
    status = set_area_protection(area, B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
    ASSERT(status == B_OK);
#endif

    // Create the BBitmap
    PlatformImagePtr image = adoptRef(new BitmapRef(
        area, offset, shareable.bounds(), flags,
        /*m_configuration.platformColorSpace()*/ B_RGBA32, shareable.bytesPerRow()));
    ASSERT(image->InitCheck() == B_OK);

    // The bitmap needs to hold a reference to our shared memory.
    shareable.ref();
    image->onDestroy = [protectedShareable = &shareable]() {
        protectedShareable->deref();
    };

    return image;
}

std::unique_ptr<GraphicsContext> ShareableBitmap::createGraphicsContext()
{
    PlatformImagePtr bitmap = createBitmapOnSharedMemory(*this, B_BITMAP_ACCEPTS_VIEWS);

    BView* surface = new BView(bitmap->Bounds(), "Shareable", 0, 0);
    bitmap->AddChild(surface);
    surface->LockLooper();

    return makeUnique<GraphicsContextHaiku>(surface, bitmap, true);
}

void ShareableBitmap::paint(GraphicsContext& context, const IntPoint& dstPoint, const IntRect& srcRect)
{
    PlatformImagePtr bitmap = createPlatformImage(DontCopyBackingStore);

    BView* viewSurface = context.platformContext();

    viewSurface->DrawBitmap(bitmap.get()); // waits for app_server itself
}

void ShareableBitmap::paint(GraphicsContext& context, float scaleFactor, const IntPoint& dstPoint, const IntRect& srcRect)
{
    FloatRect destRect(dstPoint, srcRect.size());
    FloatRect srcRectScaled(srcRect);
    srcRectScaled.scale(scaleFactor);
    notImplemented();
}

WebCore::PlatformImagePtr ShareableBitmap::createPlatformImage(WebCore::BackingStoreCopy, WebCore::ShouldInterpolate)
{
    // Read only: drawn from, never into.
    return createBitmapOnSharedMemory(*this, 0);
}

RefPtr<Image> ShareableBitmap::createImage()
{
    WebCore::PlatformImagePtr surface = createPlatformImage();
    if (!surface)
        return nullptr;

    return BitmapImage::create(std::move(surface));
}

CheckedUint32 ShareableBitmapConfiguration::calculateBitsPerComponent(WebCore::PixelFormat fmt, const DestinationColorSpace& colorSpace)
{
    return (calculateBytesPerPixel(fmt, colorSpace) / 4) * 8;
}

CheckedUint32 ShareableBitmapConfiguration::calculateBytesPerRow(const WebCore::IntSize& size,
    WebCore::PixelFormat, const WebCore::DestinationColorSpace& config)
{
    return 4 * size.width();
}

CheckedUint32 ShareableBitmapConfiguration::calculateBytesPerPixel(WebCore::PixelFormat, const WebCore::DestinationColorSpace&)
{
    return 4;
}

DestinationColorSpace ShareableBitmapConfiguration::validateColorSpace(WebCore::DestinationColorSpace const& space)
{
    return space;
}

void ShareableBitmap::setOwnershipOfMemory(const ProcessIdentity&)
{
}

}
