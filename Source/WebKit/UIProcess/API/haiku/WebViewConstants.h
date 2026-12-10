/*
 * Copyright (C) 2009 Maxime Simon <simon.maxime@gmail.com>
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
#pragma once

// Notification ids of the Haiku WebKit API. The first groups mirror
// WebKitLegacy/haiku/API/WebViewConstants.h (same values, same message keys),
// so BWebWindow subclasses written for WebKitLegacy work unchanged. Every
// notification carries the sending BWebView as pointer "view".
enum {
    LOAD_ONLOAD_HANDLE =                                300,
    LOAD_NEGOTIATING =                                  301,
    TITLE_CHANGED =                                     302,
    LOAD_COMMITTED =                                    303,
    LOAD_PROGRESS =                                     304,
    LOAD_DOC_COMPLETED =                                305,
    LOAD_DL_COMPLETED =                                 306,
    LOAD_FAILED =                                       307,
    LOAD_FINISHED =                                     308,
    NEW_WINDOW_REQUESTED =                              309,
    NEW_PAGE_CREATED =                                  310,
    NAVIGATION_REQUESTED =                              311,
    JAVASCRIPT_WINDOW_OBJECT_CLEARED =                  312,
    UPDATE_HISTORY =                                    313,
    UPDATE_NAVIGATION_INTERFACE =                       314,
    AUTHENTICATION_CHALLENGE =                          315,
    ICON_RECEIVED =                                     316,
    CLOSE_WINDOW_REQUESTED =                            317,
    MAIN_DOCUMENT_ERROR =                               318,
    LOAD_STARTED =                                      319,
    RESPONSE_RECEIVED =                                 320,
    ICON_CHANGED =                                      321,
    SSL_CERT_ERROR =                                    322,
    CONTENT_BLOCKED =                                   323
};

enum {
    WebKitErrorCannotShowMIMEType =                     100,
    WebKitErrorCannotShowURL =                          101,
    WebKitErrorFrameLoadInterruptedByPolicyChange =     102,
    WebKitErrorCannotUseRestrictedPort =                103,
    WebKitErrorCannotFindPlugIn =                       200,
    WebKitErrorPlugInWillHandleLoad =                   201,
    WebKitErrorJavaUnavailable =                        202
};

enum {
    TOOLBARS_VISIBILITY =                               401,
    STATUSBAR_VISIBILITY =                              402,
    MENUBAR_VISIBILITY =                                403,
    SET_RESIZABLE =                                     405,
    SET_STATUS_TEXT =                                   406,
    RESIZING_REQUESTED =                                407,
    ADD_CONSOLE_MESSAGE =                               408,
    SHOW_JS_ALERT =                                     409,
    SHOW_JS_CONFIRM =                                   410,
    // WebKit2 additions in the same range, handled inside BWebWindow.
    SHOW_JS_PROMPT =                                    411,
    SHOW_BEFORE_UNLOAD_CONFIRM =                        412,
};

enum {
    EDITOR_DELETE_RANGE =                               500,
    EDITOR_BEGIN_EDITING =                              501,
    EDITOR_EDITING_BEGAN =                              502,
    EDITOR_EDITING_ENDED =                              503,
    EDITOR_END_EDITING =                                504,
    EDITOR_INSERT_NODE =                                505,
    EDITOR_INSERT_TEXT =                                506,
    EDITOR_CHANGE_SELECTED_RANGE =                      507,
    EDITOR_APPLY_STYLE =                                508,
    EDITOR_SELECTION_CHANGED =                          509,
    EDITOR_CONTENTS_CHANGED =                           510
};

// WebKit2-only notifications (no WebKitLegacy equivalent).
enum {
    INSPECTOR_PANE_SHOW = 'ipsh',
    INSPECTOR_PANE_HIDE = 'ipnh',
    ZOOM_REQUESTED = 'zmrq',
    DID_UPDATE_FIND_MATCHES = 'dufm',
    PAGE_TAB_OUT = 'ptof',
    // The page entered or left HTML fullscreen (Element.requestFullscreen(),
    // exitFullscreen(), Esc). The window shows the view alone on the whole
    // screen, or restores itself; BWebView::exitFullScreen() asks the page
    // to leave.
    ENTER_FULLSCREEN = 'wFSe',
    EXIT_FULLSCREEN = 'wFSx',
    // The page's WebProcess ended: int32 "reason" (WEB_PROCESS_* below),
    // string "url" (what BWebView::Reload() reloads, or else the URL that was
    // being loaded), string "title" (of that page, if known; the view's title
    // is already reset) and bool "reloadable" (Reload() would reload "url";
    // otherwise use LoadURL()). The view stays empty until the next load.
    // Except for WEB_PROCESS_TERMINATED_BY_CLIENT, WebKit then reloads the
    // page by itself once (WebPageProxy::tryReloadAfterProcessTermination);
    // a second termination before the page finished loading and stayed
    // up 30 seconds is not reloaded, so the window should offer a reload.
    WEB_PROCESS_TERMINATED = 'wPTe'
};

// "reason" of WEB_PROCESS_TERMINATED.
enum {
    WEB_PROCESS_CRASHED = 0,
    WEB_PROCESS_EXCEEDED_MEMORY_LIMIT = 1,
    WEB_PROCESS_TERMINATED_BY_CLIENT = 2,
    WEB_PROCESS_TERMINATED_OTHER = 3
};
