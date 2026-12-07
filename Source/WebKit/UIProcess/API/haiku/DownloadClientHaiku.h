/*
 * Copyright (C) 2026 DigitalBox98. All rights reserved.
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

#include "APIDownloadClient.h"

#include <Locker.h>
#include <Messenger.h>
#include <Path.h>
#include <String.h>
#include <wtf/CompletionHandler.h>
#include <wtf/RefPtr.h>

class BWebDownload;

// Messages to the BWebDownload handler, which runs on the main run loop.
enum {
    kWebDownloadStart = 'hdls',
    kWebDownloadCancel = 'hdlc',
    kWebDownloadSetProgressListener = 'hdll',
    kWebDownloadDelete = 'hdld'
};

namespace WebKit {
class DownloadProxy;

// BWebPage::SetDownloadListener(): where B_DOWNLOAD_ADDED goes. Not to be
// confused with setDownloadListener() (DownloadListenerHaiku.h, used by
// MiniBrowser), which gets B_WEBKIT_DOWNLOAD_* events for every download.
void setWebDownloadListener(const BMessenger& listener);
}

namespace WebCore {
class ResourceError;
class ResourceResponse;
}

/*!
 * \brief One per DownloadProxy; backs the BWebDownload handed to the
 *        application and translates WebKit's callbacks to the WebKitLegacy
 *        download messages.
 *
 * Runs on the main run loop (the BApplication thread). BWebDownload calls
 * from other threads arrive as messages to the BWebDownload handler, except
 * setDestinationDirectory() and hasMovedTo(), which only touch m_path under
 * m_pathLock.
 *
 * Lifetime: the DownloadProxy owns this client; the BWebDownload holds a
 * reference to it and is deleted after B_DOWNLOAD_REMOVED was handled. Until
 * the download ends, m_download keeps the DownloadProxy for Cancel().
 */
class DownloadClientHaiku final : public API::DownloadClient {
public:
    static Ref<DownloadClientHaiku> create() { return adoptRef(*new DownloadClientHaiku); }
    ~DownloadClientHaiku() override = default;

private:
    friend class BWebDownload;

// Messages to the BWebDownload handler, which runs on the main run loop.
enum {
    kWebDownloadStart = 'hdls',
    kWebDownloadCancel = 'hdlc',
    kWebDownloadSetProgressListener = 'hdll',
    kWebDownloadDelete = 'hdld'
};

    DownloadClientHaiku() = default;

    void decideDestinationWithSuggestedFilename(WebKit::DownloadProxy&, const WebCore::ResourceResponse&, const WTF::String&, CompletionHandler<void(WebKit::AllowOverwrite, WTF::String&&)>&&) override;
    void didCreateDestination(WebKit::DownloadProxy&, const WTF::String& path) override;
    void didReceiveData(WebKit::DownloadProxy&, uint64_t, uint64_t, uint64_t) override;
    void didFinish(WebKit::DownloadProxy&) override;
    void didFail(WebKit::DownloadProxy&, const WebCore::ResourceError&, API::Data* resumeData) override;
    void legacyDidCancel(WebKit::DownloadProxy&) override;
    void processDidCrash(WebKit::DownloadProxy&) override;

    // Any thread. False if the destination was already set.
    bool setDestinationDirectory(const BPath&);
    void hasMovedTo(const BPath&);
    BPath path();

    // Main run loop, from BWebDownload's handler.
    void start();
    void cancel();
    void setProgressListener(const BMessenger&);

    void sendStarted();
    void notify(BMessage&&);
    void finish();
    void releaseWebDownloadIfDone();

    BWebDownload* m_webDownload { nullptr };
    RefPtr<WebKit::DownloadProxy> m_download;
    CompletionHandler<void(WebKit::AllowOverwrite, WTF::String&&)> m_decideDestination;

    // Written before B_DOWNLOAD_ADDED, then read-only.
    BString m_url;
    BString m_mimeType;
    // Written by the application's threads, read here under m_pathLock.
    BLocker m_pathLock { "download path" };
    BPath m_path;
    BString m_filename;
    off_t m_currentSize { 0 };
    off_t m_expectedSize { 0 };

    BMessenger m_progressListener;
    bool m_addedToApplication { false };
    bool m_progressListenerSet { false };
    bool m_started { false };
    bool m_finished { false };
    uint64_t m_downloadID { 0 };
};
