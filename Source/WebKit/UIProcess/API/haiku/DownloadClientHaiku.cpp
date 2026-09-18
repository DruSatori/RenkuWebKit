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

#include "config.h"
#include "DownloadClientHaiku.h"

#include "DownloadID.h"
#include "DownloadListenerHaiku.h"
#include "DownloadProxy.h"
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceResponse.h>

#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Node.h>
#include <Path.h>

namespace {

BMessenger s_downloadListener;

BPath downloadsDirectory()
{
    // TODO: make this configurable via a settings hook.
    BPath path;
    if (find_directory(B_DESKTOP_DIRECTORY, &path) != B_OK) {
        if (find_directory(B_USER_DIRECTORY, &path) != B_OK)
            path.SetTo("/boot/home");
        path.Append("Desktop");
    }
    return path;
}

BPath findAvailableFilename(const BPath& dir, const BString& suggested)
{
    BPath filePath = dir;
    BString fileName = suggested;
    filePath.Append(fileName.String());

    BEntry entry(filePath.Path());
    for (int32 i = 0; entry.InitCheck() == B_OK && entry.Exists(); i++) {
        BString baseName = suggested;

        int32 extensionStart = baseName.FindLast('.');
        BString extension("");
        if (extensionStart > 0)
            baseName.MoveInto(extension, extensionStart, baseName.CountChars() - extensionStart);

        char num[12];
        snprintf(num, sizeof(num), "-%" B_PRId32, i);
        baseName.Append(num).Append(extension);
        fileName = baseName;
        filePath = dir; // reset before the Append() below, or it would keep growing across loop iterations.
        filePath.Append(fileName);
        entry.SetTo(filePath.Path());
    }
    return filePath;
}

void sendToListener(BMessage& message, WebKit::DownloadProxy& download)
{
    if (!s_downloadListener.IsValid())
        return;
    message.AddInt64("id", download.downloadID().toUInt64());
    s_downloadListener.SendMessage(&message);
}

} // namespace

namespace WebKit {

void setDownloadListener(const BMessenger& listener)
{
    s_downloadListener = listener;
}

} // namespace WebKit

void DownloadClientHaiku::decideDestinationWithSuggestedFilename(WebKit::DownloadProxy&, const WebCore::ResourceResponse& response, const WTF::String& suggestedFilename, CompletionHandler<void(WebKit::AllowOverwrite, WTF::String)>&& completionHandler)
{
    BString filename;
    if (!suggestedFilename.isEmpty())
        filename = BString(suggestedFilename.utf8().data());
    else
        filename = "download";

    BPath destination = findAvailableFilename(downloadsDirectory(), filename);
    m_displayFilename = destination.Leaf();
    m_sourceURL = BString(response.url().string().utf8().data());

    completionHandler(WebKit::AllowOverwrite::No, WTF::String::fromUTF8(destination.Path()));
}

void DownloadClientHaiku::didCreateDestination(WebKit::DownloadProxy& download, const WTF::String& path)
{
    m_destinationPath = BString(path.utf8().data());

    BMessage message(B_WEBKIT_DOWNLOAD_ADDED);
    message.AddString("url", m_sourceURL);
    message.AddString("path", m_destinationPath);
    message.AddString("filename", m_displayFilename);
    sendToListener(message, download);

    // TODO: resume-on-restart.
    // Reuse WK1's approach with BFS file attributes
}

void DownloadClientHaiku::didReceiveData(WebKit::DownloadProxy& download, uint64_t, uint64_t totalBytesWritten, uint64_t totalBytesExpectedToWrite)
{
    BMessage message(B_WEBKIT_DOWNLOAD_PROGRESS);
    message.AddInt64("bytes_written", totalBytesWritten);
    message.AddInt64("bytes_total", totalBytesExpectedToWrite);
    sendToListener(message, download);
}

void DownloadClientHaiku::didFinish(WebKit::DownloadProxy& download)
{
    if (m_destinationPath.Length() > 0) {
        BNode node(m_destinationPath.String());
        if (node.InitCheck() == B_OK && m_sourceURL.Length() > 0)
            node.WriteAttrString("META:url", &m_sourceURL);
    }

    BMessage message(B_WEBKIT_DOWNLOAD_FINISHED);
    message.AddString("path", m_destinationPath);
    sendToListener(message, download);
}

void DownloadClientHaiku::didFail(WebKit::DownloadProxy& download, const WebCore::ResourceError& error, API::Data*)
{
    // TODO: dialog on 401/403 or resume for unfinished downloads.
    BString reason;
    if (!error.localizedDescription().isEmpty())
        reason = error.localizedDescription().utf8().data();

    BMessage message(B_WEBKIT_DOWNLOAD_FAILED);
    message.AddString("path", m_destinationPath);
    message.AddString("filename", m_displayFilename);
    message.AddString("url", m_sourceURL);
    message.AddString("error", reason);
    sendToListener(message, download);
}

void DownloadClientHaiku::legacyDidCancel(WebKit::DownloadProxy& download)
{
    BMessage message(B_WEBKIT_DOWNLOAD_CANCELLED);
    message.AddString("filename", m_displayFilename);
    sendToListener(message, download);
}

void DownloadClientHaiku::processDidCrash(WebKit::DownloadProxy& download)
{
    BMessage message(B_WEBKIT_DOWNLOAD_CANCELLED);
    message.AddString("filename", m_displayFilename);
    message.AddBool("crashed", true);
    sendToListener(message, download);
}
