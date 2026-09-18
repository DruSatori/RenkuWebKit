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

#include <String.h>

namespace WebKit {
class DownloadProxy;
}

namespace WebCore {
class ResourceError;
class ResourceResponse;
}

// Pure relay: every callback forwards to the embedder-installed BMessenger
// If no listener is installed, downloads still complete on disk but no events are dispatched 
class DownloadClientHaiku final : public API::DownloadClient {
public:
    static Ref<DownloadClientHaiku> create() { return adoptRef(*new DownloadClientHaiku); }
    ~DownloadClientHaiku() override = default;

private:
    DownloadClientHaiku() = default;

    void decideDestinationWithSuggestedFilename(WebKit::DownloadProxy&, const WebCore::ResourceResponse&, const WTF::String&, CompletionHandler<void(WebKit::AllowOverwrite, WTF::String)>&&) override;
    void didCreateDestination(WebKit::DownloadProxy&, const WTF::String& path) override;
    void didReceiveData(WebKit::DownloadProxy&, uint64_t, uint64_t, uint64_t) override;
    void didFinish(WebKit::DownloadProxy&) override;
    void didFail(WebKit::DownloadProxy&, const WebCore::ResourceError&, API::Data* resumeData) override;
    void legacyDidCancel(WebKit::DownloadProxy&) override;
    void processDidCrash(WebKit::DownloadProxy&) override;

    BString m_destinationPath;
    BString m_displayFilename;
    BString m_sourceURL;
};
