/*
 * Copyright (C) 2011 Apple Inc. All rights reserved.
 * Copyright (C) 2013 Nokia Corporation and/or its subsidiary(-ies).
 * Copyright (C) 2019 Igalia S.L.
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
#include "DrawingAreaCoordinatedGraphics.h"

#include "DrawingAreaProxyMessages.h"
#include "MessageSenderInlines.h"
#include "UpdateInfo.h"
#include "WebDisplayRefreshMonitor.h"
#include "WebPage.h"
#include "WebPageCreationParameters.h"
#include "WebPageInlines.h"
#include "WebPreferencesKeys.h"
#include "WebProcess.h"
#include <WebCore/GraphicsContext.h>
#include <WebCore/LocalFrameInlines.h>
#include <WebCore/LocalFrameView.h>
#include <WebCore/Page.h>
#include <WebCore/PageOverlayController.h>
#include <WebCore/Region.h>
#include <WebCore/Settings.h>
#include <WebCore/ShareableBitmap.h>
#include <wtf/SetForScope.h>

#if PLATFORM(PLAYSTATION)
#include "LayerTreeHostPlayStation.h"
#elif PLATFORM(HAIKU)
#include "LayerTreeHostHaiku.h"
#include <View.h>
#include <WebCore/GraphicsContextHaiku.h>
#endif

#if USE(GLIB_EVENT_LOOP)
#include <wtf/glib/RunLoopSourcePriority.h>
#endif

#if USE(GRAPHICS_LAYER_TEXTURE_MAPPER)
#include "LayerTreeHostTextureMapper.h"
#endif

namespace WebKit {
using namespace WebCore;

DrawingAreaCoordinatedGraphics::DrawingAreaCoordinatedGraphics(WebPage& webPage, const WebPageCreationParameters& parameters)
    : DrawingArea(parameters.drawingAreaIdentifier, webPage)
    , m_isPaintingSuspended(!(parameters.activityState & ActivityState::IsVisible))
    , m_exitCompositingTimer(RunLoop::mainSingleton(), "DrawingAreaCoordinatedGraphics::ExitCompositingTimer"_s, this, &DrawingAreaCoordinatedGraphics::exitAcceleratedCompositingMode)
#if PLATFORM(HAIKU)
    , m_sendUpdateTimer(RunLoop::mainSingleton(), "DrawingAreaCoordinatedGraphics::SendUpdateTimer"_s, this, &DrawingAreaCoordinatedGraphics::sendPendingUpdate)
#endif
    , m_displayTimer(RunLoop::mainSingleton(), "DrawingAreaCoordinatedGraphics::DisplayTimer"_s, this, &DrawingAreaCoordinatedGraphics::displayTimerFired)
{
}

DrawingAreaCoordinatedGraphics::~DrawingAreaCoordinatedGraphics() = default;

void DrawingAreaCoordinatedGraphics::setNeedsDisplay()
{
    if (m_layerTreeHost) {
        ASSERT(m_dirtyRegion.isEmpty());
        return;
    }

    setNeedsDisplayInRect(m_webPage->bounds());
}

void DrawingAreaCoordinatedGraphics::setNeedsDisplayInRect(const IntRect& rect)
{
    if (m_layerTreeHost) {
        ASSERT(m_dirtyRegion.isEmpty());
#if USE(GRAPHICS_LAYER_TEXTURE_MAPPER)
        m_layerTreeHost->setNonCompositedContentsNeedDisplay(rect);
#endif
        return;
    }

    IntRect dirtyRect = rect;
    dirtyRect.intersect(m_webPage->bounds());
    if (dirtyRect.isEmpty())
        return;

    m_dirtyRegion.unite(dirtyRect);
    scheduleDisplay();
}

void DrawingAreaCoordinatedGraphics::scroll(const IntRect& scrollRect, const IntSize& scrollDelta)
{
    if (m_layerTreeHost) {
        ASSERT(m_scrollRect.isEmpty());
        ASSERT(m_scrollOffset.isEmpty());
        ASSERT(m_dirtyRegion.isEmpty());
        return;
    }

    if (scrollRect.isEmpty())
        return;

    if (!m_scrollRect.isEmpty() && scrollRect != m_scrollRect) {
        unsigned scrollArea = scrollRect.width() * scrollRect.height();
        unsigned currentScrollArea = m_scrollRect.width() * m_scrollRect.height();

        if (currentScrollArea >= scrollArea) {
            // The rect being scrolled is at least as large as the rect we'd like to scroll.
            // Go ahead and just invalidate the scroll rect.
            setNeedsDisplayInRect(scrollRect);
            return;
        }

        // Just repaint the entire current scroll rect, we'll scroll the new rect instead.
        setNeedsDisplayInRect(m_scrollRect);
        m_scrollRect = IntRect();
        m_scrollOffset = IntSize();
    }

    // Get the part of the dirty region that is in the scroll rect.
    WebCore::Region dirtyRegionInScrollRect = intersect(scrollRect, m_dirtyRegion);
    if (!dirtyRegionInScrollRect.isEmpty()) {
        // There are parts of the dirty region that are inside the scroll rect.
        // We need to subtract them from the region, move them and re-add them.
        m_dirtyRegion.subtract(scrollRect);

        // Move the dirty parts.
        WebCore::Region movedDirtyRegionInScrollRect = intersect(translate(dirtyRegionInScrollRect, scrollDelta), scrollRect);

        // And add them back.
        m_dirtyRegion.unite(movedDirtyRegionInScrollRect);
    }

    // Compute the scroll repaint region.
    WebCore::Region scrollRepaintRegion = subtract(scrollRect, translate(scrollRect, scrollDelta));

    m_dirtyRegion.unite(scrollRepaintRegion);
    scheduleDisplay();

    m_scrollRect = scrollRect;
    m_scrollOffset += scrollDelta;
}

void DrawingAreaCoordinatedGraphics::updateRenderingWithForcedRepaint()
{
    if (!m_layerTreeHost) {
        m_isWaitingForDidUpdate = false;
        m_dirtyRegion = m_webPage->bounds();
        display();
        return;
    }

    if (!m_layerTreeStateIsFrozen)
        m_layerTreeHost->updateRenderingWithForcedRepaint();
}

void DrawingAreaCoordinatedGraphics::updateRenderingWithForcedRepaintAsync(WebPage& page, CompletionHandler<void()>&& completionHandler)
{
    if (!m_layerTreeHost) {
        updateRenderingWithForcedRepaint();
        return completionHandler();
    }

    if (m_layerTreeStateIsFrozen)
        return completionHandler();

    m_layerTreeHost->updateRenderingWithForcedRepaintAsync(WTF::move(completionHandler));
}

void DrawingAreaCoordinatedGraphics::setLayerTreeStateIsFrozen(bool isFrozen)
{
    if (m_layerTreeStateIsFrozen == isFrozen)
        return;

    m_layerTreeStateIsFrozen = isFrozen;

    if (m_layerTreeHost)
        m_layerTreeHost->setLayerTreeStateIsFrozen(isFrozen);

    if (isFrozen)
        m_exitCompositingTimer.stop();
    else if (m_wantsToExitAcceleratedCompositingMode)
        exitAcceleratedCompositingModeSoon();
    else if (!m_layerTreeHost)
        scheduleDisplay();
}

void DrawingAreaCoordinatedGraphics::updatePreferences(const WebPreferencesStore& store)
{
    Settings& settings = m_webPage->corePage()->settings();
    settings.setForceCompositingMode(store.getBoolValueForKey(WebPreferencesKey::forceCompositingModeKey()));
    // Fixed position elements need to be composited and create stacking contexts
    // in order to be scrolled by the ScrollingCoordinator.
    settings.setAcceleratedCompositingForFixedPositionEnabled(settings.acceleratedCompositingEnabled());

    m_alwaysUseCompositing = settings.acceleratedCompositingEnabled() && settings.forceCompositingMode();

    m_supportsAsyncScrolling = store.getBoolValueForKey(WebPreferencesKey::threadedScrollingEnabledKey());
#if ENABLE(DEVELOPER_MODE)
    if (m_supportsAsyncScrolling) {
        auto* disableAsyncScrolling = getenv("WEBKIT_DISABLE_ASYNC_SCROLLING");
        IGNORE_CLANG_WARNINGS_BEGIN("unsafe-buffer-usage-in-libc-call")
        if (disableAsyncScrolling && strcmp(disableAsyncScrolling, "0"))
            m_supportsAsyncScrolling = false;
        IGNORE_CLANG_WARNINGS_END
    }
#endif

    // If async scrolling is disabled, we have to force-disable async frame and overflow scrolling
    // to keep the non-async scrolling on those elements working.
    if (!m_supportsAsyncScrolling) {
        settings.setAsyncFrameScrollingEnabled(false);
        settings.setAsyncOverflowScrollingEnabled(false);
    }
}

#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
bool DrawingAreaCoordinatedGraphics::enterAcceleratedCompositingModeIfNeeded()
{
    ASSERT(!m_layerTreeHost);
    if (!m_alwaysUseCompositing)
        return false;

    enterAcceleratedCompositingMode(nullptr);
    return true;
}

void DrawingAreaCoordinatedGraphics::backgroundColorDidChange()
{
    if (m_layerTreeHost)
        m_layerTreeHost->backgroundColorDidChange();
}
#endif

void DrawingAreaCoordinatedGraphics::setDeviceScaleFactor(float deviceScaleFactor, CompletionHandler<void()>&& completionHandler)
{
    Ref webPage = m_webPage.get();
    webPage->setDeviceScaleFactor(deviceScaleFactor);
    if (m_layerTreeHost && !webPage->size().isEmpty())
        m_layerTreeHost->sizeDidChange();
    completionHandler();
}

bool DrawingAreaCoordinatedGraphics::supportsAsyncScrolling() const
{
    return m_supportsAsyncScrolling;
}

void DrawingAreaCoordinatedGraphics::registerScrollingTree()
{
#if ENABLE(ASYNC_SCROLLING) && ENABLE(SCROLLING_THREAD)
    if (m_supportsAsyncScrolling)
        WebProcess::singleton().eventDispatcher().addScrollingTreeForPage(m_webPage);
#endif // ENABLE(ASYNC_SCROLLING) && ENABLE(SCROLLING_THREAD)
}

void DrawingAreaCoordinatedGraphics::unregisterScrollingTree()
{
#if ENABLE(ASYNC_SCROLLING) && ENABLE(SCROLLING_THREAD)
    if (m_supportsAsyncScrolling)
        WebProcess::singleton().eventDispatcher().removeScrollingTreeForPage(m_webPage);
#endif // ENABLE(ASYNC_SCROLLING) && ENABLE(SCROLLING_THREAD)
}

GraphicsLayerFactory* DrawingAreaCoordinatedGraphics::graphicsLayerFactory()
{
    if (!m_layerTreeHost)
        enterAcceleratedCompositingMode(nullptr);
    return m_layerTreeHost ? m_layerTreeHost->graphicsLayerFactory() : nullptr;
}

void DrawingAreaCoordinatedGraphics::setRootCompositingLayer(WebCore::Frame&, GraphicsLayer* graphicsLayer)
{
    if (m_layerTreeHost) {
        if (graphicsLayer) {
            // We're already in accelerated compositing mode, but the root compositing layer changed.
            m_exitCompositingTimer.stop();
            m_wantsToExitAcceleratedCompositingMode = false;
        }
        m_layerTreeHost->setRootCompositingLayer(graphicsLayer);

        if (!graphicsLayer && !m_alwaysUseCompositing) {
            // We'll exit accelerated compositing mode on a timer, to avoid re-entering
            // compositing code via display() and layout.
            // If we're leaving compositing mode because of a setSize, it is safe to
            // exit accelerated compositing mode right away.
            if (m_inUpdateGeometry)
                exitAcceleratedCompositingMode();
            else
                exitAcceleratedCompositingModeSoon();
        }
        return;
    }

    if (!graphicsLayer)
        return;

    // We're actually entering accelerated compositing mode.
    enterAcceleratedCompositingMode(graphicsLayer);
}

void DrawingAreaCoordinatedGraphics::triggerRenderingUpdate()
{
    if (m_layerTreeStateIsFrozen)
        return;

    if (m_layerTreeHost)
        m_layerTreeHost->scheduleRenderingUpdate();
    else
        scheduleDisplay();
}

RefPtr<DisplayRefreshMonitor> DrawingAreaCoordinatedGraphics::createDisplayRefreshMonitor(PlatformDisplayID displayID)
{
#if HAVE(DISPLAY_LINK)
    return WebDisplayRefreshMonitor::create(displayID);
#else
    if (!m_layerTreeHost || m_wantsToExitAcceleratedCompositingMode || exitAcceleratedCompositingModePending())
        return nullptr;
    return m_layerTreeHost->createDisplayRefreshMonitor(displayID);
#endif
}

void DrawingAreaCoordinatedGraphics::activityStateDidChange(OptionSet<ActivityState> changed, ActivityStateChangeID, CompletionHandler<void()>&& completionHandler)
{
    if (changed & ActivityState::IsVisible) {
        if (m_webPage->isVisible())
            resumePainting();
        else
            suspendPainting();
    }
    completionHandler();
}

void DrawingAreaCoordinatedGraphics::attachViewOverlayGraphicsLayer(WebCore::FrameIdentifier, GraphicsLayer* viewOverlayRootLayer)
{
    if (m_layerTreeHost)
        m_layerTreeHost->setViewOverlayRootLayer(viewOverlayRootLayer);
}

void DrawingAreaCoordinatedGraphics::updateGeometry(const IntSize& size, CompletionHandler<void()>&& completionHandler)
{
    SetForScope inUpdateGeometry(m_inUpdateGeometry, true);
    Ref webPage = m_webPage.get();
    webPage->setSize(size);
    webPage->layoutIfNeeded();

    if (m_layerTreeHost)
        m_layerTreeHost->sizeDidChange();
    else {
        m_dirtyRegion = IntRect(IntPoint(), size);
#if PLATFORM(HAIKU)
        // The bitmap only grows. Let it go once more than half of it cannot be needed any more.
        if (m_updateBitmap) {
            IntSize largest = size;
            largest.scale(webPage->corePage()->deviceScaleFactor());
            if (m_updateBitmap->size().unclampedArea() > 2 * largest.unclampedArea())
                releaseUpdateBitmap();
        }
#endif
        UpdateInfo updateInfo;
        if (m_isPaintingSuspended) {
#if PLATFORM(HAIKU)
            sendPendingUpdate(); // a deferred frame must not reach the UI process after this one
#endif
            updateInfo.viewSize = webPage->size();
            updateInfo.deviceScaleFactor = webPage->corePage()->deviceScaleFactor();
        } else
            display(updateInfo);
        if (!m_layerTreeHost)
            send(Messages::DrawingAreaProxy::Update(geometryUpdateID, WTF::move(updateInfo)));
    }

    completionHandler();
}

void DrawingAreaCoordinatedGraphics::displayDidRefresh(MonotonicTime)
{
    // We might get didUpdate messages from the UI process even after we've
    // entered accelerated compositing mode. Ignore them.
    if (m_layerTreeHost)
        return;

#if PLATFORM(HAIKU)
    // Acknowledges an update sent before the pending one, whose bitmap the UI process has not read yet.
    if (m_pendingUpdate)
        return;
#endif
    m_isWaitingForDidUpdate = false;
#if PLATFORM(HAIKU)
    m_updateBitmapInFlight = false;
#endif

    if (!m_scheduledWhileWaitingForDidUpdate)
        return;
    m_scheduledWhileWaitingForDidUpdate = false;

    // Display if needed. We call displayTimerFired here since it will throttle updates to 60fps.
    displayTimerFired();
}

void DrawingAreaCoordinatedGraphics::exitAcceleratedCompositingModeSoon()
{
    if (m_layerTreeStateIsFrozen) {
        m_wantsToExitAcceleratedCompositingMode = true;
        return;
    }

    if (exitAcceleratedCompositingModePending())
        return;

    m_exitCompositingTimer.startOneShot(0_s);
}

void DrawingAreaCoordinatedGraphics::suspendPainting()
{
    ASSERT(!m_isPaintingSuspended);

    if (m_layerTreeHost)
        m_layerTreeHost->pauseRendering();
    else
        m_displayTimer.stop();

    m_isPaintingSuspended = true;

    m_webPage->corePage()->suspendScriptedAnimations();
}

void DrawingAreaCoordinatedGraphics::resumePainting()
{
    if (!m_isPaintingSuspended) {
        // FIXME: We can get a call to resumePainting when painting is not suspended.
        // This happens when sending a synchronous message to create a new page. See <rdar://problem/8976531>.
        return;
    }

    if (m_layerTreeHost)
        m_layerTreeHost->resumeRendering();

    m_isPaintingSuspended = false;

    // FIXME: We shouldn't always repaint everything here.
    setNeedsDisplay();

    m_webPage->corePage()->resumeScriptedAnimations();
}

void DrawingAreaCoordinatedGraphics::enterAcceleratedCompositingMode(GraphicsLayer* graphicsLayer)
{
    // Respect Settings::acceleratedCompositingEnabled() — without this, promoted layers
    // (e.g. cross-origin iframes) are handed to a compositor that never paints when
    // accelerated compositing is disabled at the port level. Matches the pattern in
    // DrawingAreaCoordinatedGraphicsGlib.cpp and DrawingAreaWC.cpp
    if (!m_webPage->corePage()->settings().acceleratedCompositingEnabled()) {
        UNUSED_PARAM(graphicsLayer);
        return;
    }

#if PLATFORM(HAIKU)
    sendPendingUpdate(); // the UI process takes updates only outside compositing mode
#endif

    m_exitCompositingTimer.stop();
    m_wantsToExitAcceleratedCompositingMode = false;

    ASSERT(!m_layerTreeHost);
#if USE(GRAPHICS_LAYER_TEXTURE_MAPPER) || HAVE(DISPLAY_LINK)
    m_layerTreeHost = makeUnique<LayerTreeHost>(m_webPage);
#elif USE(COORDINATED_GRAPHICS)
    m_layerTreeHost = makeUnique<LayerTreeHost>(m_webPage, std::numeric_limits<uint32_t>::max() - m_identifier.toUInt64());
#else
    m_layerTreeHost = nullptr;
    return;
#endif

#if !HAVE(DISPLAY_LINK)
    // In order to ensure that we get a unique DisplayRefreshMonitor per-DrawingArea (necessary because ThreadedDisplayRefreshMonitor
    // is driven by the ThreadedCompositor of the drawing area), give each page a unique DisplayID derived from DrawingArea's unique ID.
    Ref { m_webPage.get() }->windowScreenDidChange(m_layerTreeHost->displayID(), std::nullopt);
#endif
    if (m_layerTreeStateIsFrozen)
        m_layerTreeHost->setLayerTreeStateIsFrozen(true);
    if (m_isPaintingSuspended)
        m_layerTreeHost->pauseRendering();

    m_layerTreeHost->setRootCompositingLayer(graphicsLayer);

    if (m_shouldSendEnterAcceleratedCompositingMode)
        sendEnterAcceleratedCompositingModeIfNeeded();

    // Non-composited content will now be handled exclusively by the layer tree host.
    m_dirtyRegion = WebCore::Region();
    m_scrollRect = IntRect();
    m_scrollOffset = IntSize();
    m_displayTimer.stop();
    m_isWaitingForDidUpdate = false;
}

void DrawingAreaCoordinatedGraphics::sendEnterAcceleratedCompositingModeIfNeeded()
{
    if (m_compositingAccordingToProxyMessages)
        return;

    if (!m_layerTreeHost) {
        m_shouldSendEnterAcceleratedCompositingMode = true;
        return;
    }

    send(Messages::DrawingAreaProxy::EnterAcceleratedCompositingMode(0, m_layerTreeHost->layerTreeContext()));
    m_compositingAccordingToProxyMessages = true;
}

void DrawingAreaCoordinatedGraphics::exitAcceleratedCompositingMode()
{
    if (m_alwaysUseCompositing)
        return;

    ASSERT(!m_layerTreeStateIsFrozen);

    m_exitCompositingTimer.stop();
    m_wantsToExitAcceleratedCompositingMode = false;

    ASSERT(m_layerTreeHost);
    m_layerTreeHost = nullptr;

    Ref webPage = m_webPage.get();
#if !HAVE(DISPLAY_LINK)
    // Always use the primary display ID (0) when not in accelerated compositing mode.
    webPage->windowScreenDidChange(0, std::nullopt);
#endif

    m_dirtyRegion = webPage->bounds();

    if (m_inUpdateGeometry)
        return;

    UpdateInfo updateInfo;
    if (m_isPaintingSuspended) {
#if PLATFORM(HAIKU)
        sendPendingUpdate(); // as in updateGeometry; display() does it otherwise
#endif
        updateInfo.viewSize = webPage->size();
        updateInfo.deviceScaleFactor = webPage->corePage()->deviceScaleFactor();
    } else
        display(updateInfo);

    // Send along a complete update of the page so we can paint the contents right after we exit the
    // accelerated compositing mode, eliminiating flicker.
    if (m_compositingAccordingToProxyMessages) {
        send(Messages::DrawingAreaProxy::ExitAcceleratedCompositingMode(0, WTF::move(updateInfo)));
        m_compositingAccordingToProxyMessages = false;
    } else {
        // If we left accelerated compositing mode before we sent an EnterAcceleratedCompositingMode message to the
        // UI process, we still need to let it know about the new contents, so send an Update message.
        send(Messages::DrawingAreaProxy::Update(displayUpdateID, WTF::move(updateInfo)));
    }
}

void DrawingAreaCoordinatedGraphics::scheduleDisplay()
{
    ASSERT(!m_layerTreeHost);

    if (m_isWaitingForDidUpdate) {
        m_scheduledWhileWaitingForDidUpdate = true;
        return;
    }

    if (m_isPaintingSuspended)
        return;

    if (m_displayTimer.isActive())
        return;

    m_displayTimer.startOneShot(0_s);
}

void DrawingAreaCoordinatedGraphics::displayTimerFired()
{
#if PLATFORM(HAIKU)
    SetForScope deferUpdateSync(m_deferUpdateSync, true);
#endif
    display();
}

void DrawingAreaCoordinatedGraphics::display()
{
    ASSERT(!m_layerTreeHost);
    ASSERT(!m_isWaitingForDidUpdate);
    ASSERT(!m_inUpdateGeometry);

    if (m_layerTreeStateIsFrozen)
        return;

    if (m_isPaintingSuspended)
        return;

    UpdateInfo updateInfo;
    display(updateInfo);

    if (updateInfo.updateRectBounds.isEmpty())
        return;

    if (m_layerTreeHost) {
        // The call to update caused layout which turned on accelerated compositing.
        // Don't send an Update message in this case.
        return;
    }

#if PLATFORM(HAIKU)
    m_pendingUpdate = WTF::move(updateInfo);
    if (m_updateBitmapNeedsSync)
        m_sendUpdateTimer.startOneShot(0_s); // timers and messages already due run first
    else
        sendPendingUpdate();
#else
    if (m_compositingAccordingToProxyMessages) {
        send(Messages::DrawingAreaProxy::ExitAcceleratedCompositingMode(0, WTF::move(updateInfo)));
        m_compositingAccordingToProxyMessages = false;
    } else
        send(Messages::DrawingAreaProxy::Update(displayUpdateID, WTF::move(updateInfo)));
#endif
    m_isWaitingForDidUpdate = true;
    m_scheduledWhileWaitingForDidUpdate = false;
}

static bool shouldPaintBoundsRect(const IntRect& bounds, const Vector<IntRect, 1>& rects)
{
    const size_t rectThreshold = 10;
    const double wastedSpaceThreshold = 0.75;

    if (rects.size() <= 1 || rects.size() > rectThreshold)
        return true;

    // Attempt to guess whether or not we should use the region bounds rect or the individual rects.
    // We do this by computing the percentage of "wasted space" in the bounds. If that wasted space
    // is too large, then we will do individual rect painting instead.
    unsigned boundsArea = bounds.width() * bounds.height();
    unsigned rectsArea = 0;
    for (size_t i = 0; i < rects.size(); ++i)
        rectsArea += rects[i].width() * rects[i].height();

    double wastedSpace = 1 - (static_cast<double>(rectsArea) / boundsArea);

    return wastedSpace <= wastedSpaceThreshold;
}

// Which rectangles to paint for those that changed. Each is a pass of its own through the page, which has a price, and so has each pixel.
// So two are put together if the pixels between them cost less than another pass.
static Vector<IntRect, 1> rectsToPaint(const IntRect& bounds, Vector<IntRect, 1>&& rects, uint64_t renderers)
{
    // Measured with software painting. A pass takes longer the more elements there are, but those far from the window cost it nothing and
    // are counted, too: so there is an upper limit, and where each was always painted by itself the number doesn't matter.
    constexpr int64_t pixelsWorthSmallestPass = 20000;
    constexpr int64_t pixelsForEachRenderer = 70;
    constexpr int64_t pixelsWorthLargestPass = 200000;
    int64_t pixelsWorthOnePass = pixelsWorthSmallestPass;
    if (shouldPaintBoundsRect(bounds, rects))
        pixelsWorthOnePass = std::min<uint64_t>(pixelsWorthSmallestPass + pixelsForEachRenderer * renderers, pixelsWorthLargestPass);

    constexpr size_t mostPasses = 10;
    constexpr size_t mostRects = 64; // to put together; the time for that grows with the square and more
    auto area = [](const IntRect& rect) { return static_cast<int64_t>(rect.width()) * rect.height(); };
    if (rects.size() > mostRects)
        return { bounds };
    auto cost = [&](auto& rects) {
        int64_t sum = 0;
        for (auto& rect : rects)
            sum += area(rect) + pixelsWorthOnePass;
        return sum;
    };
    const auto original = rects;
    while (rects.size() > 1) {
        size_t first = 0, second = 0;
        // What it saves has to be more than nothing, unless there are too many passes left.
        int64_t most = rects.size() > mostPasses ? std::numeric_limits<int64_t>::min() : 0;
        const int64_t least = most;
        for (size_t i = 0; i < rects.size(); i++) {
            for (size_t j = i + 1; j < rects.size(); j++) {
                int64_t saved = area(rects[i]) + area(rects[j]) + pixelsWorthOnePass - area(unionRect(rects[i], rects[j]));
                if (saved > most) {
                    most = saved;
                    first = i;
                    second = j;
                }
            }
        }
        if (most == least)
            break;
        IntRect both = unionRect(rects[first], rects[second]);
        rects.removeAt(second);
        rects.removeAt(first);
        // It can reach into others now: no pixel is painted twice.
        for (bool grows = true; std::exchange(grows, false);) {
            rects.removeAllMatching([&](auto& rect) {
                if (!rect.intersects(both))
                    return false;
                both.unite(rect);
                return grows = true;
            });
        }
        rects.append(both);
    }
    // What a rectangle reached into can have made it dearer again, and all of the bounds can be cheaper than many that are far apart.
    if (original.size() <= mostPasses && cost(original) <= cost(rects))
        rects = original;
    if (area(bounds) + pixelsWorthOnePass <= cost(rects))
        return { bounds };
    return WTF::move(rects);
}

void DrawingAreaCoordinatedGraphics::display(UpdateInfo& updateInfo)
{
    ASSERT(!m_isPaintingSuspended || m_inUpdateGeometry);
    ASSERT(!m_layerTreeHost);

#if PLATFORM(HAIKU)
    sendPendingUpdate(); // updates reach the UI process in order
    bool deferSync = std::exchange(m_deferUpdateSync, false); // not for a display nested in updateRendering
#endif

    Ref webPage = m_webPage.get();
    webPage->updateRendering();
    webPage->finalizeRenderingUpdate({ });
    webPage->flushPendingEditorStateUpdate();

    // The layout may have put the page into accelerated compositing mode. If the LayerTreeHost is
    // in charge of displaying, we have nothing more to do.
    if (m_layerTreeHost)
        return;

    if (m_dirtyRegion.isEmpty())
        return;

    updateInfo.viewSize = webPage->size();
    updateInfo.deviceScaleFactor = webPage->corePage()->deviceScaleFactor();

    IntRect bounds = m_dirtyRegion.bounds();
    ASSERT(webPage->bounds().contains(bounds));

    IntRect bitmapBounds = bounds;
#if PLATFORM(HAIKU)
    // app_server fills the first column of a bitmap only in part if a clip to a shape begins left of it, such as that of a rounded box:
    // white lines stay where something has moved. So there is a column more, which is neither painted nor shown.
    // Not for a bitmap that begins with the page's first pixel: nothing is moved there, and only then does app_server draw frames sharply.
    // Can go once app_server is repaired and no system without that is supported (RenkuOS issue 20).
    if (!bounds.location().isZero())
        bitmapBounds.shiftXEdgeBy(-1);
#endif
    IntSize bitmapSize = bitmapBounds.size();
    float deviceScaleFactor = webPage->corePage()->deviceScaleFactor();
    bitmapSize.scale(deviceScaleFactor);
#if PLATFORM(HAIKU)
    RefPtr<ShareableBitmap> bitmap;
    if (m_updateBitmapInFlight)
        bitmap = ShareableBitmap::create({ bitmapSize }); // the UI process may still be reading the kept one
    else {
        if (!m_updateBitmap || m_updateBitmap->size().width() < bitmapSize.width() || m_updateBitmap->size().height() < bitmapSize.height()) {
            IntSize size = m_updateBitmap ? bitmapSize.expandedTo(m_updateBitmap->size()) : bitmapSize;
            m_updateContext = nullptr;
            m_updateBitmap = ShareableBitmap::create({ size });
            m_updateBitmapIdentifier = WTF::UUID::createVersion4();
        }
        bitmap = m_updateBitmap;
    }
#else
    auto bitmap = ShareableBitmap::create({ bitmapSize });
#endif
    if (!bitmap)
        return;

    if (auto handle = bitmap->createHandle())
        updateInfo.bitmapHandle = WTF::move(*handle);
    else
        return;

    auto rects = rectsToPaint(bounds, m_dirtyRegion.rects(), webPage->corePage()->renderTreeSize());

    updateInfo.scrollRect = m_scrollRect;
    updateInfo.scrollOffset = m_scrollOffset;

    m_dirtyRegion = WebCore::Region();
    m_scrollRect = IntRect();
    m_scrollOffset = IntSize();

#if PLATFORM(HAIKU)
    std::unique_ptr<GraphicsContext> ownedContext;
    GraphicsContext* graphicsContext = nullptr;
    if (bitmap == m_updateBitmap) {
        if (!m_updateContext)
            m_updateContext = bitmap->createGraphicsContext();
        graphicsContext = m_updateContext.get();
        m_updateBitmapInFlight = true;
        updateInfo.keptBitmapIdentifier = m_updateBitmapIdentifier;
    } else {
        ownedContext = bitmap->createGraphicsContext();
        graphicsContext = ownedContext.get();
    }
    if (graphicsContext) {
        graphicsContext->save(); // the context is used again next frame
        graphicsContext->applyDeviceScaleFactor(deviceScaleFactor);
        graphicsContext->translate(-bitmapBounds.x(), -bitmapBounds.y());
    }
#else
    auto graphicsContext = bitmap->createGraphicsContext();
    if (graphicsContext) {
        graphicsContext->applyDeviceScaleFactor(deviceScaleFactor);
        graphicsContext->translate(-bounds.x(), -bounds.y());
    }
#endif

    updateInfo.updateRectBounds = bitmapBounds;

    for (const auto& rect : rects) {
        if (graphicsContext) {
#if PLATFORM(HAIKU)
            graphicsContext->clearRect(rect); // a reused bitmap holds the last frame, a new one is transparent
#endif
            webPage->drawRect(*graphicsContext, rect);
        }
        updateInfo.updateRects.append(rect);
    }

#if PLATFORM(HAIKU)
    if (graphicsContext) {
        graphicsContext->restore();
        // app_server draws asynchronously; the UI process reads the bitmap as soon as it gets it.
        // (Deleting a context's bitmap used to wait as a side effect.) Only a kept context can wait
        // for later: sendPendingUpdate syncs it.
        if (deferSync && graphicsContext == m_updateContext.get())
            m_updateBitmapNeedsSync = true;
        else
            static_cast<GraphicsContextHaiku*>(graphicsContext)->syncDrawing();
    }
#endif

    webPage->didUpdateRendering();

    // Layout can trigger more calls to setNeedsDisplay and we don't want to process them
    // until the UI process has painted the update, so we stop the timer here.
    m_displayTimer.stop();
}

#if PLATFORM(HAIKU)
void DrawingAreaCoordinatedGraphics::sendPendingUpdate()
{
    m_sendUpdateTimer.stop();
    if (!m_pendingUpdate)
        return;
    UpdateInfo updateInfo = WTF::move(*m_pendingUpdate);
    m_pendingUpdate = std::nullopt;

    // The UI process reads the bitmap as soon as it gets the update: app_server must be done with it.
    if (std::exchange(m_updateBitmapNeedsSync, false))
        static_cast<GraphicsContextHaiku&>(*m_updateContext).syncDrawing();

    if (m_compositingAccordingToProxyMessages) {
        send(Messages::DrawingAreaProxy::ExitAcceleratedCompositingMode(0, WTF::move(updateInfo)));
        m_compositingAccordingToProxyMessages = false;
    } else
        send(Messages::DrawingAreaProxy::Update(displayUpdateID, WTF::move(updateInfo)));
}
#endif

#if PLATFORM(HAIKU)
/** Lets go of the kept bitmap; the next update makes a new one. */
void DrawingAreaCoordinatedGraphics::releaseUpdateBitmap()
{
    sendPendingUpdate(); // which still has to wait for app_server to draw into it
    m_updateContext = nullptr;
    m_updateBitmap = nullptr;
    // m_updateBitmapInFlight stays: the answer to an update on its way would otherwise be taken for that to the first one
    // with the new bitmap.
}
#endif

void DrawingAreaCoordinatedGraphics::forceUpdate()
{
    if (m_isWaitingForDidUpdate || m_layerTreeHost)
        return;

    m_dirtyRegion = m_webPage->bounds();
    display();
}

void DrawingAreaCoordinatedGraphics::didDiscardBackingStore()
{
    // Ensure the next update will cover the entire view, since the UI process discarded its backing store.
    m_dirtyRegion = m_webPage->bounds();
#if PLATFORM(HAIKU)
    releaseUpdateBitmap(); // the page has been hidden for a while
#endif
}

#if ENABLE(DAMAGE_TESTING)
void DrawingAreaCoordinatedGraphics::resetDamageHistoryForTesting()
{
    if (m_layerTreeHost)
        m_layerTreeHost->resetDamageHistoryForTesting();
}

void DrawingAreaCoordinatedGraphics::foreachRegionInDamageHistoryForTesting(NOESCAPE const Function<void(const Region&)>& callback) const
{
    if (m_layerTreeHost)
        m_layerTreeHost->foreachRegionInDamageHistoryForTesting(callback);
}
#endif

} // namespace WebKit
