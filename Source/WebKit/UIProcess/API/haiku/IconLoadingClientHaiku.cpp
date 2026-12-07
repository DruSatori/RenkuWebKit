/*
 * Copyright (C) 2026 Haiku, Inc. All rights reserved.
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
#include "IconLoadingClientHaiku.h"

#include "APIData.h"
#include "WebView.h"
#include "WebViewConstants.h"
#include <WebCore/BitmapImage.h>
#include <WebCore/NativeImage.h>
#include <WebCore/SharedBuffer.h>
#include <wtf/NeverDestroyed.h>

#include <Bitmap.h>
#include <Message.h>
#include <View.h>

#include <algorithm>
#include <limits>
#include <memory>

using namespace WebCore;
using namespace WebKit;

// Larger icons are not decoded: the page controls them, and they are decoded
// on the main run loop.
static constexpr size_t kMaxIconBytes = 1024 * 1024;
static constexpr float kMaxIconSide = 1024;
static constexpr unsigned kMaxIconFrames = 16;
// The size WebKitLegacy's icon database gave BWebWindow::IconReceived().
static constexpr unsigned kIconSize = 16;
static constexpr unsigned kMaxCachedIcons = 128;

// Main run loop only. Archived 16x16 icons by icon URL.
static HashMap<String, std::unique_ptr<BMessage>>& iconCache()
{
    static NeverDestroyed<HashMap<String, std::unique_ptr<BMessage>>> cache;
    return cache;
}

static bool isSVG(const LinkIcon& icon)
{
    // WebCore's image decoders have no SVG.
    return equalLettersIgnoringASCIICase(icon.mimeType, "image/svg+xml"_s)
        || icon.url.path().endsWithIgnoringASCIICase(".svg"_s);
}

// Lower is better: the smallest icon of at least kIconSize, then icons of
// unknown size (favicon.ico usually has several), then smaller ones.
static unsigned rank(const LinkIcon& icon)
{
    if (!icon.size)
        return std::numeric_limits<unsigned>::max() / 2;
    if (*icon.size >= kIconSize)
        return *icon.size;
    return std::numeric_limits<unsigned>::max() - *icon.size;
}

void IconLoadingClientHaiku::getLoadDecisionForIcons(const Vector<std::pair<CallbackID, LinkIcon>>& icons, CompletionHandler<void(HashSet<CallbackID>&&)>&& completionHandler)
{
    std::optional<CallbackID> best;
    const LinkIcon* bestIcon = nullptr;
    for (const auto& [identifier, icon] : icons) {
        if (icon.type != LinkIconType::Favicon || isSVG(icon))
            continue;
        if (!bestIcon || rank(icon) < rank(*bestIcon)) {
            best = identifier;
            bestIcon = &icon;
        }
    }

    if (!best) {
        sendIcon(nullptr);
        completionHandler({ });
        return;
    }

    if (auto* cached = iconCache().get(bestIcon->url.string())) {
        sendIcon(cached);
        completionHandler({ });
        return;
    }

    completionHandler({ *best });
}

// The frame closest to kIconSize: favicon.ico files hold several sizes.
static RefPtr<NativeImage> bestFrame(BitmapImage& image)
{
    RefPtr<NativeImage> best;
    unsigned frameCount = std::min(image.frameCount(), kMaxIconFrames);
    for (unsigned i = 0; i < frameCount; i++) {
        RefPtr frame = image.nativeImageAtIndex(i);
        if (!frame)
            continue;
        unsigned side = std::max(frame->size().width(), frame->size().height());
        if (!best) {
            best = frame;
            continue;
        }
        unsigned bestSide = std::max(best->size().width(), best->size().height());
        if ((side >= kIconSize && (side < bestSide || bestSide < kIconSize)) || (bestSide < kIconSize && side > bestSide))
            best = frame;
    }
    return best;
}

// Decodes \a data and scales it to kIconSize. Returns the archived BBitmap,
// or null if \a data is not an image WebCore can decode.
static std::unique_ptr<BMessage> decodeIcon(std::span<const uint8_t> data)
{
    if (data.empty() || data.size() > kMaxIconBytes)
        return nullptr;

    Ref image = BitmapImage::create();
    if (image->setData(SharedBuffer::create(data), true) < EncodedDataStatus::SizeAvailable)
        return nullptr;
    FloatSize size = image->size();
    if (size.isEmpty() || size.width() > kMaxIconSide || size.height() > kMaxIconSide)
        return nullptr;

    RefPtr frame = bestFrame(image.get());
    if (!frame || !frame->platformImage())
        return nullptr;
    BBitmap* source = frame->platformImage().get();

    BRect bounds(0, 0, kIconSize - 1, kIconSize - 1);
    BBitmap scaled(bounds, B_BITMAP_ACCEPTS_VIEWS, B_RGBA32);
    if (scaled.InitCheck() != B_OK)
        return nullptr;
    memset(scaled.Bits(), 0, scaled.BitsLength());
    BView view(bounds, "icon", B_FOLLOW_NONE, 0);
    scaled.AddChild(&view);
    if (scaled.Lock()) {
        // Composite onto transparent pixels, so the result keeps the
        // icon's alpha.
        view.SetDrawingMode(B_OP_ALPHA);
        view.SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE);
        view.DrawBitmap(source, source->Bounds(), bounds, B_FILTER_BITMAP_BILINEAR);
        view.Sync();
        scaled.RemoveChild(&view);
        scaled.Unlock();
    } else
        scaled.RemoveChild(&view);

    // A plain copy: an archived B_BITMAP_ACCEPTS_VIEWS bitmap would make the
    // window create an offscreen server window when it unarchives it.
    BBitmap icon(bounds, B_RGBA32);
    if (icon.InitCheck() != B_OK || icon.ImportBits(&scaled) != B_OK)
        return nullptr;
    auto archive = std::make_unique<BMessage>();
    if (icon.Archive(archive.get()) != B_OK)
        return nullptr;
    return archive;
}

void IconLoadingClientHaiku::iconLoaded(const CallbackID&, const LinkIcon& icon, API::Data* data)
{
    auto archive = data ? decodeIcon(data->span()) : nullptr;
    sendIcon(archive.get());
    if (!archive)
        return;

    // shortcut: drops the whole cache when full; use an LRU if browsing
    // sessions with many sites make icons reload noticeably.
    if (iconCache().size() >= kMaxCachedIcons)
        iconCache().clear();
    iconCache().set(icon.url.string(), WTF::move(archive));
}

void IconLoadingClientHaiku::sendIcon(const BMessage* archive)
{
    BMessage message(ICON_RECEIVED);
    if (archive)
        message.AddMessage("icon", archive);
    m_webView->_Notify(message);
}
