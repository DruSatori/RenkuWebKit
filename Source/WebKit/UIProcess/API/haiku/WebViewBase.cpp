/*
 * Copyright (C) 2019, 2024 Haiku, Inc. All rights reserved.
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
#include "WebViewBase.h"

#include "APIPageConfiguration.h"
#include "DrawingAreaProxy.h"

#include "NativeWebMouseEvent.h"
#include "NativeWebKeyboardEvent.h"
#include "NativeWebWheelEvent.h"

#include "Logging.h"
#include "PageClientImplHaiku.h"
#include "PageLoadState.h"
#include "ProcessTerminationReason.h"
#include "WebPageGroup.h"
#include "WebPageProxy.h"
#include "WebProcessPool.h"
#include "WebProcessProxy.h"
#include "WebsiteDataStore.h"
#include "WebViewConstants.h"
#include <WebCore/ActivityState.h>
#include "WebCore/IntRect.h"
#include "WebCore/Region.h"
#include "wtf/MainThread.h"

#include <LayoutUtils.h>
#include <Window.h>

#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
#include "DrawingAreaProxyCoordinatedGraphics.h"
#endif

using namespace WebKit;
using namespace WebCore;

WebViewBase::WebViewBase(const char* name, BRect rect, BWindow* parentWindow,
    const API::PageConfiguration& pageConfig)
    : BView(name, B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE | B_NAVIGABLE)
    , fPageClient(makeUniqueWithoutRefCountedCheck<PageClientImpl>(*this))
{
    auto config = pageConfig.copy();

    WebProcessPool& processPool = config->processPool();
    fPage = processPool.createWebPage(*fPageClient, std::move(config));
    fPage->initializeWebPage(Site(aboutBlankURL()), {}, {});

    // BRect is inclusive: a view of N pixels has right - left == N - 1.
    IntSize initialSize(rect.IntegerWidth() + 1, rect.IntegerHeight() + 1);
    if (fPage->drawingArea())
        fPage->drawingArea()->setSize(initialSize);

    SetViewColor(B_TRANSPARENT_COLOR);
}

void WebViewBase::MouseDown(BPoint where)
{
    MakeFocus(true);
    BView::MouseDown(where);
}

const char* WebViewBase::currentURL() const
{
    return fCachedURL.String();
}

void WebViewBase::setCurrentURL(const char* url)
{
    fCachedURL = url;
}

void WebViewBase::cut()
{
    if (fPage)
        fPage->executeEditCommand("Cut"_s);
}

void WebViewBase::copy()
{
    if (fPage)
        fPage->executeEditCommand("Copy"_s);
}

void WebViewBase::paste()
{
    if (fPage)
        fPage->executeEditCommand("Paste"_s);
}

void WebViewBase::FrameResized(float newWidth, float newHeight)
{
#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
    auto drawingArea = static_cast<DrawingAreaProxyCoordinatedGraphics*>(page()->drawingArea());
    if (!drawingArea)
        return;
    // FrameResized gets Bounds().Width()/Height(), one less than the pixel size.
    drawingArea->setSize(IntSize(newWidth + 1, newHeight + 1));
#endif
}

void WebViewBase::MessageReceived(BMessage* message)
{
    switch (message->what)
    {
        case B_MOUSE_WHEEL_CHANGED: {
            // Cmd+wheel is a zoom gesture, not scroll — swallow it. B_MOUSE_WHEEL_CHANGED
            // doesn't populate "modifiers" on Haiku, so read current modifier state instead.
            float deltaY = 0.0f;
            message->FindFloat("be:wheel_delta_y", &deltaY);
            if ((::modifiers() & B_COMMAND_KEY) && deltaY != 0.0f) {
                if (BWindow* window = Window()) {
                    BMessage zoom(ZOOM_REQUESTED);
                    zoom.AddFloat("delta_y", deltaY);
                    window->PostMessage(&zoom);
                }
                break;
            }

            // current cursor location so hit-testing targets the element under the pointer
            BPoint where;
            uint32 buttons;
            GetMouse(&where, &buttons, false);
            message->AddPoint("be:view_where", where);
            message->AddPoint("screen_where", ConvertToScreen(where));
            callOnMainRunLoop([this, message = *message](){
                fPage->handleNativeWheelEvent(NativeWebWheelEvent::create(&message));
            });
            break;
        }
        case B_MOUSE_DOWN:
            // Keep pointer events flowing for the duration of this drag,
            // even after the cursor leaves the view bounds
             SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
            [[fallthrough]];
        case B_MOUSE_UP:
             MakeFocus(true);
            [[fallthrough]];
      case B_MOUSE_MOVED: {
            callOnMainRunLoop([this, message = *message](){
                fPage->handleMouseEvent(NativeWebMouseEvent::create(&message));
            });
            break;
        }
        case B_KEY_DOWN:
        case B_KEY_UP:
        case B_UNMAPPED_KEY_DOWN:
        case B_UNMAPPED_KEY_UP:
            callOnMainRunLoop([this, message = *message](){
                fPage->handleKeyboardEvent(NativeWebKeyboardEvent::create(&message));
            });
            break;
        default:
            BView::MessageReceived(message);
            break;
    }
}

void WebViewBase::MakeFocus(bool focused)
{
    bool wasFocused = IsFocus();
    BView::MakeFocus(focused);
    fPageClient->setViewFocused(focused);
    fPage->setFocus(focused);
    fPage->activityStateDidChange({ WebCore::ActivityState::IsFocused,
        WebCore::ActivityState::WindowIsActive });

    // When focus enters the WebView because of Tab (or Shift+Tab), hand focus
    // to the first (or last) focusable element in the page
    if (focused && !wasFocused && Looper()) {
        BMessage* current = Looper()->CurrentMessage();
        if (current && (current->what == B_KEY_DOWN )) {
            const char* bytes = nullptr;
            if (current->FindString("bytes", &bytes) == B_OK && bytes && bytes[0] == B_TAB) {
                int32 modifiers = 0;
                current->FindInt32("modifiers", &modifiers);
                bool forward = (modifiers & B_SHIFT_KEY) == 0;
                fPage->setInitialFocus(forward, false, nullptr, [] { });
            }
        }
    }
}

void WebViewBase::Draw(BRect update)
{
#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
    auto drawingArea = static_cast<DrawingAreaProxyCoordinatedGraphics*>(page()->drawingArea());
    if (!drawingArea) {
        // No DrawingArea yet: paint solid white so we don't show stale screen content. 
        PushState();
        SetHighColor(255, 255, 255);
        FillRect(update);
        PopState();
        return;
    }

    IntRect updateArea(update);

    callOnMainRunLoop([this, drawingArea, updateArea](){
        // Guard against the view being detached while a paint was in flight.
        if (!LockLooper())
            return;
        WebCore::Region unpainted;

        // TODO: Is it possible to make this not require being called from the
        // main thread?
        drawingArea->paint(this, updateArea, unpainted);

        UnlockLooper();
    });
#endif
}

void WebViewBase::paint(const IntRect& dirtyRect)
{
}

void WebViewBase::WindowActivated(bool active)
{
    // Called when window becomes active/inactive
    fPageClient->setWindowActive(active);
    fPage->activityStateDidChange({ WebCore::ActivityState::WindowIsActive });
}

void WebViewBase::AttachedToWindow()
{
    BView::AttachedToWindow();
    // Sync WindowIsActive on attach, since WindowActivated() won't fire if the window was already active.
    BWindow* window = Window();
    bool active = window && window->IsActive();
    fPageClient->setWindowActive(active);
    fPage->activityStateDidChange({ WebCore::ActivityState::WindowIsActive });
}

BSize WebViewBase::MinSize()
{
    return BLayoutUtils::ComposeSize(ExplicitMinSize(), BSize(100, 100));
}

BSize WebViewBase::MaxSize()
{
    return BLayoutUtils::ComposeSize(ExplicitMaxSize(), 
        BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
}

BSize WebViewBase::PreferredSize()
{
    return BLayoutUtils::ComposeSize(ExplicitPreferredSize(), BSize(640, 480));
}

void WebViewBase::close()
{
    if (!fPage || fPage->isClosed())
         return;

    // WebPageProxy::close() must run on the main run loop; hop over since we're
    // called from the BWindow looper thread.
    RefPtr<WebPageProxy> page = fPage;
    callOnMainRunLoop([page = std::move(page)] {
        if (!page->isClosed())
            page->close();
    });
}

void WebViewBase::setInspectorHostView(BView* host)
{
    if (fPageClient)
        fPageClient->setInspectorHostView(host);
}

void WebViewBase::closeNetworkProcess()
{
    if (!fPage)
        return;

    // App-shutdown path: shared NetworkProcess + every WebProcess in the
    // shared pool. Same main-thread constraint as close().
    RefPtr<WebPageProxy> page = fPage;
    callOnMainRunLoop([page = std::move(page)] {
        Ref pool = page->legacyMainFrameProcess().processPool();
        pool->terminateAllWebContentProcesses(ProcessTerminationReason::RequestedByClient);
        page->websiteDataStore().terminateNetworkProcess();
    });
}
