/*
 * Copyright (C) 2010 Stephan Aßmus <superstippi@gmx.de>
 * Copyright (C) 2026 Dru Satori @ Druware Software Designs
 *
 * All rights reserved.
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
 * THIS SOFTWARE IS PROVIDED BY APPLE COMPUTER, INC. ``AS IS'' AND ANY
 * EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL APPLE COMPUTER, INC. OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 * PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 * OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "config.h"
#include "WebDownload.h"

#include "DownloadClientHaiku.h"

#include <Application.h>
#include <Messenger.h>

// Created and deleted on the main run loop (the BApplication thread), as a
// handler of be_app so calls from the application's threads reach
// DownloadClientHaiku there. Messages to a deleted handler are dropped.

BWebDownload::BWebDownload(DownloadClientHaiku* data)
    : fData(data)
{
    fData->ref();
    if (be_app->Lock()) {
        be_app->AddHandler(this);
        be_app->Unlock();
    }
}

BWebDownload::~BWebDownload()
{
    if (be_app->Lock()) {
        be_app->RemoveHandler(this);
        be_app->Unlock();
    }
    fData->deref();
}

void BWebDownload::Start(const BPath& path)
{
    // The path is chosen here so Path() is valid when Start() returns.
    if (fData->setDestinationDirectory(path))
        be_app->PostMessage(kWebDownloadStart, this);
}

void BWebDownload::Cancel()
{
    be_app->PostMessage(kWebDownloadCancel, this);
}

void BWebDownload::HasMovedTo(const BPath& path)
{
    fData->hasMovedTo(path);
}

void BWebDownload::SetProgressListener(const BMessenger& listener)
{
    BMessage message(kWebDownloadSetProgressListener);
    message.AddMessenger("listener", listener);
    be_app->PostMessage(&message, this);
}

const BString& BWebDownload::URL() const
{
    return fData->m_url;
}

const BPath& BWebDownload::Path() const
{
    // Only the application's threads change it (Start(), HasMovedTo()).
    return fData->m_path;
}

const BString& BWebDownload::Filename() const
{
    return fData->m_filename;
}

off_t BWebDownload::CurrentSize() const
{
    return fData->m_currentSize;
}

off_t BWebDownload::ExpectedSize() const
{
    return fData->m_expectedSize;
}

void BWebDownload::MessageReceived(BMessage* message)
{
    switch (message->what) {
    case kWebDownloadStart:
        fData->start();
        break;
    case kWebDownloadCancel:
        fData->cancel();
        break;
    case kWebDownloadSetProgressListener: {
        BMessenger listener;
        message->FindMessenger("listener", &listener);
        fData->setProgressListener(listener);
        break;
    }
    case kWebDownloadDelete:
        delete this;
        break;
    default:
        BHandler::MessageReceived(message);
    }
}
