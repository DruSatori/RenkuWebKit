/*
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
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
 * THIS SOFTWARE IS PROVIDED BY APPLE COMPUTER, INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE COMPUTER, INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "ImageBufferHaikuSurfaceBackend.h"

#include "BitmapImage.h"
#include "ColorUtilities.h"
#include "GraphicsContextHaiku.h"
#include "ImageData.h"
#include "IntRect.h"
#include "MIMETypeRegistry.h"
#include "NotImplemented.h"
#include "JavaScriptCore/JSCInlines.h"
#include "JavaScriptCore/TypedArrayInlines.h"

#include <wtf/text/Base64.h>
#include <wtf/text/CString.h>
#include <wtf/FastMalloc.h>
#include <wtf/MainThread.h>
#include <wtf/NeverDestroyed.h>
#include <BitmapStream.h>
#include <Picture.h>
#include <String.h>
#include <TranslatorRoster.h>
#include <stdio.h>


namespace WebCore {


// A bitmap that accepts views costs app_server several round trips to create (about 250 us for
// 400x300) and to delete, and ShadowBlur makes a buffer of the same size on every paint, so the
// bitmaps of dead buffers are kept for the next buffer of their size (main thread only: they stay
// locked by the thread that created them).
static constexpr size_t bufferPoolSize = 4;
static constexpr size_t bufferPoolMaxBytes = 4 * 1024 * 1024; // per bitmap
static Vector<PlatformImagePtr>& bufferPool()
{
    static NeverDestroyed<Vector<PlatformImagePtr>> pool;
    return pool;
}

ImageBufferData::ImageBufferData(const IntSize& size)
    : m_view(NULL)
    , m_context(NULL)
{
    BRect bounds(0, 0, size.width() - 1, size.height() - 1);
    if (!size.isEmpty() && isMainThread()) {
        auto& pool = bufferPool();
        for (size_t i = 0; i < pool.size(); ++i) {
            if (pool[i]->Bounds() == bounds) {
                m_image = pool[i];
                pool.removeAt(i);
                break;
            }
        }
    }

    if (!m_image) {
        m_image = adoptRef(new BitmapRef(bounds, B_RGBA32, true));
        // Always keep the bitmap locked, we are the only client.
        m_image->Lock();
        if(size.isEmpty())
            return;

        if (!m_image->IsLocked() || !m_image->IsValid())
            return;

        m_image->AddChild(new BView(m_image->Bounds(), "WebKit ImageBufferData", 0, 0));
    }
    m_view = m_image->ChildAt(0);
    m_view->PushState(); // popped when the bitmap goes back to the pool, so a reused view starts clean

    // Fill with completely transparent color, once a pooled bitmap's last reader is done with it.
    syncAsyncReader(*m_image);
    memset(m_image->Bits(), 0, m_image->BitsLength());

    // Since ImageBuffer is used mainly for Canvas, explicitly initialize
    // its view's graphics state with the corresponding canvas defaults
    // NOTE: keep in sync with CanvasRenderingContext2D::State
    m_view->SetLineMode(B_BUTT_CAP, B_MITER_JOIN, 10);
    m_view->SetDrawingMode(B_OP_ALPHA);
    m_view->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
    m_context = new GraphicsContextHaiku(m_view, m_image, true);
    m_context->setIsForImageBuffer();
}


ImageBufferData::~ImageBufferData()
{
    // Reusable unless a NativeImage still refers to the bitmap or the context left states pushed.
    bool reuse = m_context && isMainThread() && !m_context->stackSize() && m_context->m_layers.isEmpty();
    if (reuse && m_context->takePendingDrawing())
        m_context->syncDrawing(); // the next buffer clears the bits itself; covers the context's async reads
    delete m_context;
    m_context = nullptr;
    if (reuse && m_image->hasOneRef() && m_image->BitsLength() <= bufferPoolMaxBytes) {
        m_view->PopState();
        auto& pool = bufferPool();
        if (pool.size() == bufferPoolSize)
            pool.removeAt(0);
        pool.append(WTF::move(m_image));
    }
    m_view = nullptr;
        // m_image owns m_view and deletes it with itself.
    m_image = nullptr;
}


WTF::RefPtr<WebCore::NativeImage> ImageBufferHaikuSurfaceBackend::copyNativeImage()
{
    flushContext();

    // This actually creates a new BBitmap and copies the data
    BitmapRef* ref = new BitmapRef(*(BBitmap*)m_data.m_image.get());
    return NativeImage::create(ref);
}


WTF::RefPtr<WebCore::NativeImage> ImageBufferHaikuSurfaceBackend::createNativeImageReference()
{
    // The image is drawn through another BView, whose app_server thread would not wait for this one.
    flushContext();

    // This just creates a new reference to the existing BBitmap
    PlatformImagePtr ref = m_data.m_image;
    return NativeImage::create(std::move(ref));
}


std::unique_ptr<ImageBufferHaikuSurfaceBackend>
ImageBufferHaikuSurfaceBackend::create(const ImageBufferParameters& parameters,
    const ImageBufferCreationContext&)
{
    if (parameters.backendSize().isEmpty())
        return nullptr;

    return std::unique_ptr<ImageBufferHaikuSurfaceBackend>(
        new ImageBufferHaikuSurfaceBackend(parameters, parameters.backendSize()));
}


std::unique_ptr<ImageBufferHaikuSurfaceBackend>
ImageBufferHaikuSurfaceBackend::create(const ImageBufferParameters& parameters,
    const GraphicsContext&)
{
    return create(parameters, ImageBufferCreationContext());
}


ImageBufferHaikuSurfaceBackend::ImageBufferHaikuSurfaceBackend(
    const ImageBufferParameters& parameters, const IntSize& backendSize)
    : ImageBufferBackend(parameters)
    , m_data(backendSize)
{
}

ImageBufferHaikuSurfaceBackend::ImageBufferHaikuSurfaceBackend(
    const ImageBufferParameters& parameters)
    : ImageBufferBackend(parameters)
    , m_data({0, 0})
{
}

ImageBufferHaikuSurfaceBackend::~ImageBufferHaikuSurfaceBackend()
{
}

GraphicsContext& ImageBufferHaikuSurfaceBackend::context()
{
    return *m_data.m_context;
}


void ImageBufferHaikuSurfaceBackend::flushContext()
{
    // app_server draws into the bitmap asynchronously; wait for it before the bits are read
    // (the Cairo backend does cairo_surface_flush here). Nothing to wait for when nothing was drawn
    // since the last wait, as between getPixelBuffer and putPixelBuffer in ShadowBlur.
    if (m_data.m_view && m_data.m_context->takePendingDrawing())
        m_data.m_context->syncDrawing();
}

void ImageBufferHaikuSurfaceBackend::getPixelBuffer(
    const IntRect& srcRect, PixelBuffer& destination)
{
    flushContext();
    // B_RGBA32 bitmaps hold straight (unpremultiplied) alpha.
    ImageBufferBackend::getPixelBuffer(srcRect, std::span<const unsigned char>(reinterpret_cast<const unsigned char*>(m_data.m_image->Bits()), m_data.m_image->BitsLength()), destination, AlphaPremultiplication::Unpremultiplied);
}

void ImageBufferHaikuSurfaceBackend::putPixelBuffer(const PixelBufferSourceView& imageData, const IntRect& sourceRect, const IntPoint& destPoint, AlphaPremultiplication)
{
    // Pending drawing must land before we overwrite the bits, or it would paint over them later,
    // and so must the draws of the bitmap into other contexts.
    flushContext();
    syncAsyncReader(*m_data.m_image);
    // The bitmap stores straight alpha whatever the caller prefers.
    ImageBufferBackend::putPixelBuffer(imageData, sourceRect, destPoint, AlphaPremultiplication::Unpremultiplied,
        std::span<unsigned char>(reinterpret_cast<unsigned char*>(m_data.m_image->Bits()), m_data.m_image->BitsLength()));
}

unsigned ImageBufferHaikuSurfaceBackend::bytesPerRow() const
{
    return m_data.m_image->BytesPerRow();
}


// TODO: quality
Vector<uint8_t> platformEncodeData(const NativeImage& image, const String& mimeType, std::optional<double> /*quality*/)
{
    auto* bitmap = image.platformImage().get();
    if (!bitmap)
        return { };

    BString mimeTypeString(mimeType);

    uint32 translatorType = 0;

    BTranslatorRoster* roster = BTranslatorRoster::Default();
    translator_id* translators = NULL;
    int32 translatorCount;
    roster->GetAllTranslators(&translators, &translatorCount);
    for (int32 i = 0; i < translatorCount; i++) {
        // Skip translators that don't support archived BBitmaps as input data.
        const translation_format* inputFormats;
        int32 formatCount;
        roster->GetInputFormats(translators[i], &inputFormats, &formatCount);
        bool supportsBitmaps = false;
        for (int32 j = 0; j < formatCount; j++) {
            if (inputFormats[j].type == B_TRANSLATOR_BITMAP) {
                supportsBitmaps = true;
                break;
            }
        }
        if (!supportsBitmaps)
            continue;

        const translation_format* outputFormats;
        roster->GetOutputFormats(translators[i], &outputFormats, &formatCount);
        for (int32 j = 0; j < formatCount; j++) {
            if (outputFormats[j].group == B_TRANSLATOR_BITMAP
                && mimeTypeString == outputFormats[j].MIME) {
                translatorType = outputFormats[j].type;
            }
        }
        if (translatorType)
            break;
    }
    delete[] translators;


    BMallocIO translatedStream;
    BBitmapStream bitmapStream(bitmap);
    BBitmap* tmp = NULL;
    if (roster->Translate(&bitmapStream, 0, 0, &translatedStream, translatorType,
                          B_TRANSLATOR_BITMAP, makeUTF8CString(mimeType).legacyCStringPointer()) != B_OK) {
        bitmapStream.DetachBitmap(&tmp);
        return Vector<uint8_t>();
    }

    bitmapStream.DetachBitmap(&tmp);

    // FIXME we could use a BVectorIO to avoid an extra copy here
    Vector<uint8_t> result;
    off_t size;
    translatedStream.GetSize(&size);
    result.append(std::span<uint8_t>((uint8_t*)translatedStream.Buffer(), size));

    return result;
}

size_t ImageBufferHaikuSurfaceBackend::calculateMemoryCost(const ImageBufferParameters& parameters)
{
    int bytesPerRow = parameters.backendSize().width() * 4;
    return ImageBufferBackend::calculateMemoryCost(parameters.backendSize(), bytesPerRow);
}

} // namespace WebCore

