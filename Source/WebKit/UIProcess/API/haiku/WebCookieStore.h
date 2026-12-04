/*
 * Copyright 2026 RenkuOS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _WEB_COOKIE_STORE_H_
#define _WEB_COOKIE_STORE_H_

#include <String.h>

class BMessage;
class BMessenger;

/*!
 * \brief The cookies of the data store every BWebView shares.
 *
 * The cookies live in the NetworkProcess (in cookie.jar.db under the
 * BWebSettings::SetPersistentStoragePath() directory). Every call returns at
 * once and may be made from any thread; the work runs on the BApplication
 * thread. Calls reach the NetworkProcess in the order they were made, so
 * GetCookies() after a delete sees the deletion.
 */
class __attribute__ ((visibility ("default"))) BWebCookieStore {
public:
	/*!
	 * \brief Sends every unexpired cookie to \a target.
	 *
	 * The reply is a copy of \a reply with one "cookie" BMessage per cookie:
	 * - "name", "value", "domain", "path" (string). A "domain" starting with
	 *   '.' is a domain cookie, valid for subdomains too; otherwise the
	 *   cookie is host-only.
	 * - "expires" (int64): seconds since the epoch, or -1 for a session
	 *   cookie.
	 * - "secure", "http only" (bool).
	 */
	static	void				GetCookies(const BMessenger& target,
									const BMessage& reply);

	/*!
	 * \brief Deletes one cookie, given as GetCookies() reported it.
	 */
	static	void				DeleteCookie(const BString& domain,
									const BString& path, const BString& name);

	/*!
	 * \brief Deletes the host-only and domain cookies of \a domain.
	 *
	 * \param domain A host name without a leading '.'. Cookies of its
	 *        subdomains are kept.
	 */
	static	void				DeleteCookiesForDomain(const BString& domain);

	/*! \brief Deletes every cookie. */
	static	void				DeleteAllCookies();

private:
								BWebCookieStore();
};

#endif // _WEB_COOKIE_STORE_H_
