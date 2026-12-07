/*
 * Copyright (C) 2019 Haiku, Inc. All rights reserved.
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

#include "PageClientImplHaiku.h"

#include "APIOpenPanelParameters.h"
#include "WebOpenPanelResultListenerProxy.h"

#include "DrawingAreaProxy.h"
#include "WebContextMenuProxyHaiku.h"
#include "WebProcessProxy.h"
#include "WebColorPicker.h"
#include "WebColorPickerHaiku.h"
#include "WebDataListSuggestionsDropdown.h"
#include "WebDateTimePickerHaiku.h"
#include "WebPopupMenuProxyHaiku.h"
#include "WebViewBase.h"
#include "WebViewConstants.h"

#include <WebCore/Cursor.h>
#include <WebCore/FocusDirection.h>
#include "WebCore/Region.h"

#include <InterfaceDefs.h>

#include <Entry.h>
#include <FilePanel.h>
#include <Messenger.h>
#include <Path.h>
#include <View.h>
#include <Window.h>

#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
#include "DrawingAreaProxyCoordinatedGraphics.h"
#endif

namespace WebKit {

using namespace WebCore;

class FilePanelHandler : public BHandler {
public:
    FilePanelHandler(WebOpenPanelResultListenerProxy& listener)
        : BHandler("FilePanelHandler")
        , m_listener(listener)
    {
    }

    void SetPanel(BFilePanel* panel) { m_panel = panel; }

    void MessageReceived(BMessage* message) override
    {
        switch (message->what) {
        case B_REFS_RECEIVED: {
            Vector<String> paths;
            entry_ref ref;
            for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
                BPath path(&ref);
                if (path.InitCheck() == B_OK)
                    paths.append(String::fromUTF8(path.Path()));
            }
            if (!paths.isEmpty())
                m_listener->chooseFiles(paths);
            else
                m_listener->cancel();
            cleanup();
            break;
        }
        case B_CANCEL:
            m_listener->cancel();
            cleanup();
            break;
        default:
            BHandler::MessageReceived(message);
        }
    }

private:
    void cleanup()
    {
        delete m_panel;
        m_panel = nullptr;
        if (Looper())
            Looper()->RemoveHandler(this);
        delete this;
    }

    RefPtr<WebOpenPanelResultListenerProxy> m_listener;
    BFilePanel* m_panel { nullptr };
};

PageClientImpl::PageClientImpl(WebViewBase& view)
    : fWebView(view)
{
}

WTF::Ref<DrawingAreaProxy> PageClientImpl::createDrawingAreaProxy(WebKit::WebProcessProxy& processProxy)
{
#if USE(COORDINATED_GRAPHICS) || USE(TEXTURE_MAPPER)
    return DrawingAreaProxyCoordinatedGraphics::create(*fWebView.page(), processProxy);
#else
    RELEASE_ASSERT_NOT_REACHED();
#endif
}

void PageClientImpl::setViewNeedsDisplay(const WebCore::Region& region)
{
    if (fWebView.LockLooper()) {
        fWebView.Invalidate(region.bounds());
        fWebView.UnlockLooper();
    }
}

void PageClientImpl::requestScroll(const WebCore::FloatPoint&, const WebCore::IntPoint&, WebCore::ScrollIsAnimated, WebCore::InterruptScrollAnimation)
{
    notImplemented();
}

WebCore::FloatPoint PageClientImpl::viewScrollPosition()
{
    notImplemented();
    return { };
}

WebCore::IntSize PageClientImpl::viewSize()
{
    // Case where fWebView isn't attached to a BWindow (its BLooper)
    if (!fWebView.LockLooper())
        return IntSize();
    BRect rect = fWebView.Frame();
    fWebView.UnlockLooper();
    // BRect is inclusive: a view of N pixels has right - left == N - 1.
    return IntSize(rect.IntegerWidth() + 1, rect.IntegerHeight() + 1);
}

bool PageClientImpl::isViewWindowActive()
{
    return m_isWindowActive;
}

bool PageClientImpl::isViewFocused()
{
    return m_isViewFocused;
}

bool PageClientImpl::isActiveViewVisible()
{
    return !fWebView.IsHidden();
}

bool PageClientImpl::isViewInWindow()
{
    return fWebView.Window() != nullptr;
}

void PageClientImpl::processDidExit()
{
    notImplemented();
}

void PageClientImpl::didRelaunchProcess()
{
    notImplemented();
}

void PageClientImpl::toolTipChanged(const String&, const String& newToolTip)
{
    // The tip belongs to the window thread; never wait for a busy window.
    // shortcut: dropped if the window's port is full, fine for a hover hint.
    BMessage message(kMsgWebViewSetToolTip);
    message.AddString("text", makeUTF8CString(newToolTip).legacyCStringPointer());
    BMessenger(&fWebView).SendMessage(&message, static_cast<BHandler*>(nullptr), 0);
}

void PageClientImpl::setCursor(const WebCore::Cursor& cursor)
{
    if (fWebView.LockLooper()) {
        fWebView.SetViewCursor(cursor.platformCursor());
        fWebView.UnlockLooper();
    }
}

void PageClientImpl::setCursorHiddenUntilMouseMoves(bool hiddenUntilMouseMoves)
{
    if (!hiddenUntilMouseMoves)
        return;
    // Restore cursor automatically when mouse moves
    setCursor(WebCore::noneCursor());
}

void PageClientImpl::registerEditCommand(Ref<WebEditCommandProxy>&& command, UndoOrRedo undoOrRedo)
{
    fUndoController.registerEditCommand(std::move(command), undoOrRedo);
}

void PageClientImpl::clearAllEditCommands()
{
    fUndoController.clearAllEditCommands();
}

bool PageClientImpl::canUndoRedo(UndoOrRedo undoOrRedo)
{
    return fUndoController.canUndoRedo(undoOrRedo);
}

void PageClientImpl::executeUndoRedo(UndoOrRedo undoOrRedo)
{
    fUndoController.executeUndoRedo(undoOrRedo);
}

FloatRect PageClientImpl::convertToDeviceSpace(const FloatRect& viewRect)
{
    notImplemented();
    return viewRect;
}

FloatRect PageClientImpl::convertToUserSpace(const FloatRect& viewRect)
{
    notImplemented();
    return viewRect;
}

IntPoint PageClientImpl::screenToRootView(const IntPoint& point)
{
    return IntPoint();
}

IntRect PageClientImpl::rootViewToScreen(const IntRect& rect)
{
    return rect;
}

IntPoint PageClientImpl::rootViewToScreen(const IntPoint& point)
{
    return point;
}

void PageClientImpl::doneWithKeyEvent(const NativeWebKeyboardEvent& event, bool wasEventHandled)
{
    notImplemented();
}

// User tabbed out of the last/first focusable element; hand focus to native browser window
void PageClientImpl::takeFocus(WebCore::FocusDirection direction)
{
    if (!fWebView.LockLooper())
        return;

    BWindow* window = fWebView.Window();
    if (!window) {
        fWebView.UnlockLooper();
        return;
    }

    fWebView.UnlockLooper();
    // Report the direction and let BrowserWindow decide where focus lands (URL bar, find bar, etc.)
    BMessage msg(PAGE_TAB_OUT);
    msg.AddInt32("direction",
        direction == WebCore::FocusDirection::Backward ? 1 : 0);
    window->PostMessage(&msg);
}

RefPtr<WebPopupMenuProxy> PageClientImpl::createPopupMenuProxy(WebPageProxy& page)
{
    return WebPopupMenuProxyHaiku::create(fWebView, page.popupMenuClient());
}

#if ENABLE(CONTEXT_MENUS)
Ref<WebContextMenuProxy> PageClientImpl::createContextMenuProxy(WebPageProxy& page, FrameInfoData&& frameInfo, ContextMenuContextData&& context, const UserData& userData)
{
    return WebContextMenuProxyHaiku::create(fWebView, page, WTF::move(frameInfo), WTF::move(context), userData);
}
#endif

RefPtr<WebColorPicker> PageClientImpl::createColorPicker(WebPageProxy& page, const WebCore::Color& initialColor, const WebCore::IntRect& rect, ColorControlSupportsAlpha,
    Vector<WebCore::Color>&& suggestions, std::optional<WebCore::FrameIdentifier>)
{
    return WebColorPickerHaiku::create(protect(page.colorPickerClient()).ptr(), initialColor, rect,
        WTF::move(suggestions), &fWebView);
}

WTF::RefPtr<WebKit::WebDataListSuggestionsDropdown> PageClientImpl::createDataListSuggestionsDropdown(WebKit::WebPageProxy&)
{
    return nullptr;
}

void PageClientImpl::enterAcceleratedCompositingMode(const LayerTreeContext& layerTreeContext)
{
    notImplemented();
}

void PageClientImpl::exitAcceleratedCompositingMode()
{
    notImplemented();
}

void PageClientImpl::updateAcceleratedCompositingMode(const LayerTreeContext& layerTreeContext)
{
    notImplemented();
}

void PageClientImpl::pageClosed()
{
    notImplemented();
}

void PageClientImpl::preferencesDidChange()
{
    notImplemented();
}

void PageClientImpl::didChangeContentSize(const IntSize& size)
{
    notImplemented();
}

void PageClientImpl::didCommitLoadForMainFrame(const String& /* mimeType */, bool /* useCustomContentProvider */ )
{
    notImplemented();
}

void PageClientImpl::wheelEventWasNotHandledByWebCore(const NativeWebWheelEvent& event)
{
    notImplemented();
}

void PageClientImpl::didFinishLoadingDataForCustomContentProvider(const String&, std::span<const unsigned char>)
{
    notImplemented();
}

void PageClientImpl::navigationGestureDidBegin()
{
    notImplemented();
}

void PageClientImpl::navigationGestureWillEnd(bool, WebBackForwardListItem&)
{
    notImplemented();
}

void PageClientImpl::navigationGestureDidEnd(bool, WebBackForwardListItem&)
{
    notImplemented();
}

void PageClientImpl::navigationGestureDidEnd()
{
    notImplemented();
}

void PageClientImpl::willRecordNavigationSnapshot(WebBackForwardListItem&)
{
    notImplemented();
}

void PageClientImpl::didRemoveNavigationGestureSnapshot()
{
    notImplemented();
}

void PageClientImpl::didFirstVisuallyNonEmptyLayoutForMainFrame()
{
    notImplemented();
}

void PageClientImpl::didFinishNavigation(API::Navigation*)
{
}

void PageClientImpl::didFailNavigation(API::Navigation*)
{
}

void PageClientImpl::didSameDocumentNavigationForMainFrame(SameDocumentNavigationType)
{
    notImplemented();
}

void PageClientImpl::didChangeBackgroundColor()
{
    notImplemented();
}

void PageClientImpl::isPlayingAudioWillChange()
{
    notImplemented();
}

void PageClientImpl::isPlayingAudioDidChange()
{
    notImplemented();
}

void PageClientImpl::refView()
{
    notImplemented();
}

void PageClientImpl::derefView()
{
    notImplemented();
}

WebViewBase* PageClientImpl::viewWidget()
{
    return &fWebView;
}

RefPtr<WebDateTimePicker> PageClientImpl::createDateTimePicker(WebPageProxy& page)
{
    return WebDateTimePickerHaiku::create(page, &fWebView);
}

#if ENABLE(FULLSCREEN_API)
WebFullScreenManagerProxyClient& PageClientImpl::fullScreenManagerProxyClient()
{
    if (m_fullscreenClientForTesting)
        return *m_fullscreenClientForTesting;

    return *this;
}

void PageClientImpl::setFullScreenClientForTesting(std::unique_ptr<WebFullScreenManagerProxyClient>&& client)
{
    m_fullscreenClientForTesting = std::move(client);
}

void PageClientImpl::closeFullScreenManager()
{
    // The page closed or its process went away while fullscreen.
    if (!m_isFullScreen)
        return;
    m_isFullScreen = false;
    BMessage message(EXIT_FULLSCREEN);
    fWebView._Notify(message);
}

bool PageClientImpl::isFullScreen()
{
    return m_isFullScreen;
}

// The window does the transition when it gets the notification; WebKit only
// needs to know the request was accepted.
void PageClientImpl::enterFullScreen(WebCore::FloatSize, CompletionHandler<void(bool)>&& completionHandler)
{
    if (m_isFullScreen)
        return completionHandler(false);

    m_isFullScreen = true;
    BMessage message(ENTER_FULLSCREEN);
    fWebView._Notify(message);
    completionHandler(true);
}

void PageClientImpl::exitFullScreen(CompletionHandler<void()>&& completionHandler)
{
    if (m_isFullScreen) {
        m_isFullScreen = false;
        BMessage message(EXIT_FULLSCREEN);
        fWebView._Notify(message);
    }
    completionHandler();
}

void PageClientImpl::beganEnterFullScreen(const IntRect& /* initialFrame */, const IntRect& /* finalFrame */, CompletionHandler<void(bool)>&& completionHandler)
{
    completionHandler(true);
}

void PageClientImpl::beganExitFullScreen(const IntRect& /* initialFrame */, const IntRect& /* finalFrame */, CompletionHandler<void()>&& completionHandler)
{
    completionHandler();
}
#endif

bool PageClientImpl::handleRunOpenPanel(const WebPageProxy&, const WebFrameProxy&,
    const FrameInfoData&, API::OpenPanelParameters& parameters,
    WebOpenPanelResultListenerProxy& listener)
{
    auto* handler = new FilePanelHandler(listener);
    be_app->AddHandler(handler);

    BMessenger messenger(handler);
    BFilePanel* panel = new BFilePanel(
        B_OPEN_PANEL,
        &messenger,
        nullptr,
        B_FILE_NODE,
        parameters.allowMultipleFiles()
    );
    handler->SetPanel(panel);
    panel->Show();
    return true;  // indicate panel is well handled
}


}
