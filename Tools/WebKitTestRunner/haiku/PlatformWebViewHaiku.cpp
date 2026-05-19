/*
 * Copyright (C) 2012 Samsung Electronics
 * Copyright (C) 2012 Intel Corporation. All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * along with this program; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 */

#include "config.h"
#include "PlatformWebView.h"

#include <WebView.h>
#include <Window.h>

using namespace WebKit;

namespace WTR {

PlatformWebView::PlatformWebView(WKPageConfigurationRef configuration, const WTR::TestOptions& options)
    : m_options(options)
{
    m_window = new BWindow(BRect(0, 0, 800, 600), "WebKitTestRunner",
        B_DOCUMENT_WINDOW, 0);

    // TODO create m_view
    m_view = new BWebView(BRect(0, 0, 800, 600), m_window);

    m_windowIsKey = false;
}

PlatformWebView::~PlatformWebView()
{
    delete m_window; // The window owns the view
}

void PlatformWebView::resizeTo(unsigned width, unsigned height, WebViewSizingMode)
{
}

WKPageRef PlatformWebView::page()
{
}

void PlatformWebView::focus()
{
}

WKRect PlatformWebView::windowFrame()
{
    BRect r = m_window->Frame();
    return WKRectMake(r.left, r.top, r.Width(), r.Height());
}

void PlatformWebView::setWindowFrame(WKRect frame, WebViewSizingMode)
{
    m_window->MoveTo(frame.origin.x, frame.origin.y);
    m_window->ResizeTo(frame.size.width, frame.size.height);
}

void PlatformWebView::didInitializeClients()
{
}

void PlatformWebView::addChromeInputField()
{
}

void PlatformWebView::removeChromeInputField()
{
}

void PlatformWebView::setTextInChromeInputField(const String&)
{
}

void PlatformWebView::selectChromeInputField()
{
}

String PlatformWebView::getSelectedTextInChromeInputField()
{
    return { };
}

void PlatformWebView::addToWindow()
{
}


void PlatformWebView::setWindowIsKey(bool windowIsKey)
{
    m_windowIsKey = windowIsKey;
}

void PlatformWebView::makeWebViewFirstResponder()
{
}

void PlatformWebView::changeWindowScaleIfNeeded(float)
{
}

void PlatformWebView::setNavigationGesturesEnabled(bool)
{
}

void PlatformWebView::forceWindowFramesChanged()
{
}

bool PlatformWebView::drawsBackground() const
{
    return false;
}

void PlatformWebView::setDrawsBackground(bool)
{
}

void PlatformWebView::setEditable(bool)
{
}

bool PlatformWebView::isSecureEventInputEnabled() const
{
    return false;
}

}
