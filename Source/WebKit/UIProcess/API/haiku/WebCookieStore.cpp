/*
 * Copyright 2026 RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "config.h"
#include "WebCookieStore.h"

#include "APIHTTPCookieStore.h"
#include "WebsiteDataStore.h"
#include "public/WebPage.h"
#include <WebCore/Cookie.h>
#include <wtf/MainThread.h>
#include <wtf/WallTime.h>
#include <wtf/text/MakeString.h>

#include <Message.h>
#include <Messenger.h>

using namespace WebKit;

void BWebCookieStore::GetCookies(const BMessenger& target, const BMessage& reply)
{
    callOnMainRunLoop([target, reply = BMessage(reply)] () mutable {
        BWebPage::sharedDataStore().cookieStore().cookies([target, reply = WTF::move(reply)] (Vector<WebCore::Cookie>&& cookies) mutable {
            // The curl store keeps expired cookies until a request for their
            // host purges them.
            double now = WallTime::now().secondsSinceEpoch().milliseconds();
            for (auto& cookie : cookies) {
                bool session = cookie.session || !cookie.expires;
                if (!session && *cookie.expires <= now)
                    continue;

                BMessage item;
                item.AddString("name", cookie.name.utf8().data());
                item.AddString("value", cookie.value.utf8().data());
                item.AddString("domain", cookie.domain.utf8().data());
                item.AddString("path", cookie.path.utf8().data());
                item.AddInt64("expires", session ? -1 : static_cast<int64>(*cookie.expires / 1000));
                item.AddBool("secure", cookie.secure);
                item.AddBool("http only", cookie.httpOnly);
                reply.AddMessage("cookie", &item);
            }
            target.SendMessage(&reply);
        });
    });
}

void BWebCookieStore::DeleteCookie(const BString& domain, const BString& path, const BString& name)
{
    callOnMainRunLoop([domain, path, name] {
        WebCore::Cookie cookie;
        cookie.domain = String::fromUTF8(domain.String());
        cookie.path = String::fromUTF8(path.String());
        cookie.name = String::fromUTF8(name.String());
        BWebPage::sharedDataStore().cookieStore().deleteCookie(cookie, [] { });
    });
}

void BWebCookieStore::DeleteCookiesForDomain(const BString& domain)
{
    callOnMainRunLoop([domain] {
        String host = String::fromUTF8(domain.String());
        // Domain cookies are stored with a leading '.', host-only ones without.
        BWebPage::sharedDataStore().cookieStore().deleteCookiesForHostnames({ host, makeString('.', host) }, [] { });
    });
}

void BWebCookieStore::DeleteAllCookies()
{
    callOnMainRunLoop([] {
        BWebPage::sharedDataStore().cookieStore().deleteAllCookies([] { });
    });
}
