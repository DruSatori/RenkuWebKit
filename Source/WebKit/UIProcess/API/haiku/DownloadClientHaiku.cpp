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

#include "DownloadListenerHaiku.h"
#include "DownloadProxy.h"
#include "WebDownload.h"
#include "public/WebPage.h"
#include <WebCore/ResourceError.h>
#include <WebCore/ResourceResponse.h>
#include <wtf/Threading.h>

#include <Autolock.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <MimeType.h>
#include <Node.h>
#include <NodeInfo.h>

namespace {

// Main run loop only.
BMessenger s_webDownloadListener; // BWebPage::SetDownloadListener()
BMessenger s_downloadListener; // WebKit::setDownloadListener()

BPath downloadsDirectory()
{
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
    // As WebKitLegacy: make sure the directory exists.
    create_directory(dir.Path(), 0755);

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

// Same check as WebKitLegacy: no MIME type is better than an invalid one.
BString validMIMEType(const WTF::String& mimeType)
{
    BString type(makeUTF8CString(mimeType).legacyCStringPointer());
    BMimeType mime(type);
    BMimeType superType;
    if (type.Length() && mime.IsValid() && mime.GetSupertype(&superType) == B_OK
        && superType.IsValid() && type.FindFirst('*') < 0)
        return type;
    return BString();
}

} // namespace

namespace WebKit {

void setWebDownloadListener(const BMessenger& listener)
{
    s_webDownloadListener = listener;
}

void setDownloadListener(const BMessenger& listener)
{
    s_downloadListener = listener;
}

} // namespace WebKit

void DownloadClientHaiku::decideDestinationWithSuggestedFilename(WebKit::DownloadProxy& download, const WebCore::ResourceResponse& response, const WTF::String& suggestedFilename, CompletionHandler<void(WebKit::AllowOverwrite, WTF::String&&)>&& completionHandler)
{
    m_download = &download;
    m_downloadID = download.downloadID().toUInt64();
    m_decideDestination = WTF::move(completionHandler);
    m_url = BString(makeUTF8CString(response.url().string()).legacyCStringPointer());
    m_mimeType = validMIMEType(response.mimeType());
    m_filename = suggestedFilename.isEmpty() ? BString("download") : BString(makeUTF8CString(suggestedFilename).legacyCStringPointer());
    m_expectedSize = response.expectedContentLength();

    // As WebKitLegacy, the application gets the download before its
    // destination is known and picks the directory with Start(); without a
    // listener it goes to the Desktop.
    m_webDownload = new BWebDownload(this);
    BMessage added(B_DOWNLOAD_ADDED);
    added.AddPointer("download", m_webDownload);
    m_addedToApplication = s_webDownloadListener.IsValid() && s_webDownloadListener.SendMessage(&added) == B_OK;
    if (!m_addedToApplication)
        m_webDownload->Start(downloadsDirectory());
}

bool DownloadClientHaiku::setDestinationDirectory(const BPath& directory)
{
    BAutolock lock(m_pathLock);
    if (m_path.InitCheck() == B_OK)
        return false; // Start() was already called.

    // Create the file right away: it reserves the name against concurrent
    // downloads, and the listener can watch it from B_DOWNLOAD_STARTED on.
    BPath parent = directory.InitCheck() == B_OK ? directory : downloadsDirectory();
    do
        m_path = findAvailableFilename(parent, m_filename);
    while (BFile(m_path.Path(), B_CREATE_FILE | B_FAIL_IF_EXISTS | B_WRITE_ONLY).InitCheck() == B_FILE_EXISTS);
    m_filename = m_path.Leaf();
    return true;
}

void DownloadClientHaiku::hasMovedTo(const BPath& path)
{
    BAutolock lock(m_pathLock);
    m_path = path;
}

BPath DownloadClientHaiku::path()
{
    BAutolock lock(m_pathLock);
    return m_path;
}

void DownloadClientHaiku::start()
{
    BPath destination = path();
    if (!m_decideDestination) {
        // The download ended before Start(): drop the reserved file.
        BEntry(destination.Path()).Remove();
        return;
    }
    // Overwrite the empty file setDestinationDirectory() created.
    m_decideDestination(WebKit::AllowOverwrite::Yes, WTF::String::fromUTF8(destination.Path()));
    m_started = true;
    if (m_progressListener.IsValid())
        sendStarted();
}

void DownloadClientHaiku::cancel()
{
    if (m_finished)
        return;
    // Not started yet: an empty destination makes the NetworkProcess drop it.
    if (m_decideDestination)
        m_decideDestination(WebKit::AllowOverwrite::No, { });
    // DownloadProxy::cancel() reports to no client callback, only here.
    if (RefPtr download = m_download) {
        download->cancel([protectedThis = Ref { *this }, download](API::Data*) {
            protectedThis->legacyDidCancel(*download);
        });
    } else
        finish();
}

void DownloadClientHaiku::setProgressListener(const BMessenger& listener)
{
    m_progressListener = listener;
    m_progressListenerSet = true;
    if (m_started)
        sendStarted();
    releaseWebDownloadIfDone();
}

void DownloadClientHaiku::sendStarted()
{
    BMessage message(B_DOWNLOAD_STARTED);
    message.AddString("path", path().Path());
    m_progressListener.SendMessage(&message);
}

// B_WEBKIT_DOWNLOAD_* events for WebKit::setDownloadListener().
void DownloadClientHaiku::notify(BMessage&& message)
{
    if (!s_downloadListener.IsValid())
        return;
    message.AddInt64("id", m_downloadID);
    s_downloadListener.SendMessage(&message);
}

void DownloadClientHaiku::didCreateDestination(WebKit::DownloadProxy&, const WTF::String& path)
{
    BMessage added(B_WEBKIT_DOWNLOAD_ADDED);
    added.AddString("url", m_url);
    added.AddString("path", makeUTF8CString(path).legacyCStringPointer());
    added.AddString("filename", BPath(makeUTF8CString(path).legacyCStringPointer()).Leaf());
    notify(WTF::move(added));

    // TODO: resume-on-restart.
    // Reuse WK1's approach with BFS file attributes
}

void DownloadClientHaiku::didReceiveData(WebKit::DownloadProxy&, uint64_t bytesWritten, uint64_t totalBytesWritten, uint64_t totalBytesExpectedToWrite)
{
    // The curl NetworkProcess only reports bytesWritten (totals are 0).
    m_currentSize = totalBytesWritten ? totalBytesWritten : m_currentSize + bytesWritten;
    if (totalBytesExpectedToWrite)
        m_expectedSize = totalBytesExpectedToWrite;

    BMessage progress(B_WEBKIT_DOWNLOAD_PROGRESS);
    progress.AddInt64("bytes_written", totalBytesWritten);
    progress.AddInt64("bytes_total", totalBytesExpectedToWrite);
    notify(WTF::move(progress));

    if (!m_progressListener.IsValid())
        return;

    BMessage message(B_DOWNLOAD_PROGRESS);
    message.AddFloat("progress", m_currentSize * 100.0 / m_expectedSize);
    message.AddInt64("current size", m_currentSize);
    message.AddInt64("expected size", m_expectedSize);
    m_progressListener.SendMessage(&message);
}

void DownloadClientHaiku::didFinish(WebKit::DownloadProxy&)
{
    // The file may have been moved meanwhile (HasMovedTo()).
    BNode node(path().Path());
    if (node.InitCheck() == B_OK) {
        node.WriteAttrString("META:url", &m_url);
        if (m_mimeType.Length())
            BNodeInfo(&node).SetType(m_mimeType.String());
    }

    BMessage finished(B_WEBKIT_DOWNLOAD_FINISHED);
    finished.AddString("path", path().Path());
    notify(WTF::move(finished));
    finish();
}

void DownloadClientHaiku::didFail(WebKit::DownloadProxy&, const WebCore::ResourceError& error, API::Data*)
{
    // TODO: dialog on 401/403 or resume for unfinished downloads.
    BMessage failed(B_WEBKIT_DOWNLOAD_FAILED);
    failed.AddString("path", path().Path());
    failed.AddString("filename", m_filename);
    failed.AddString("url", m_url);
    failed.AddString("error", makeUTF8CString(error.localizedDescription()).legacyCStringPointer());
    notify(WTF::move(failed));
    finish();
}

void DownloadClientHaiku::legacyDidCancel(WebKit::DownloadProxy&)
{
    BMessage cancelled(B_WEBKIT_DOWNLOAD_CANCELLED);
    cancelled.AddString("filename", m_filename);
    notify(WTF::move(cancelled));
    finish();
}

void DownloadClientHaiku::processDidCrash(WebKit::DownloadProxy&)
{
    BMessage cancelled(B_WEBKIT_DOWNLOAD_CANCELLED);
    cancelled.AddString("filename", m_filename);
    cancelled.AddBool("crashed", true);
    notify(WTF::move(cancelled));
    finish();
}

void DownloadClientHaiku::finish()
{
    if (m_finished)
        return;
    m_finished = true;
    m_download = nullptr;
    if (m_decideDestination)
        m_decideDestination(WebKit::AllowOverwrite::No, { });
    releaseWebDownloadIfDone();
}

// Sends B_DOWNLOAD_REMOVED and deletes the BWebDownload once the listener is
// done with it, as WebKitLegacy, but waits for that on a thread of its own
// instead of blocking the main run loop.
void DownloadClientHaiku::releaseWebDownloadIfDone()
{
    if (!m_finished || !m_webDownload)
        return;
    // The application has the pointer but did not attach a listener yet.
    if (m_addedToApplication && !m_progressListenerSet)
        return;

    // The BWebDownload may hold the last reference to this client.
    Ref protectedThis { *this };
    BWebDownload* webDownload = std::exchange(m_webDownload, nullptr);
    if (!m_progressListener.IsValid()) {
        delete webDownload;
        return;
    }

    BMessage removed(B_DOWNLOAD_REMOVED);
    removed.AddPointer("download", webDownload);
    Thread::create("BWebDownload removal"_s, [listener = m_progressListener, removed, owner = BMessenger(webDownload)]() mutable {
        // Returns once the listener has handled (and deleted) the message.
        BMessage reply;
        listener.SendMessage(&removed, &reply);
        owner.SendMessage(kWebDownloadDelete);
    })->detach();
}
