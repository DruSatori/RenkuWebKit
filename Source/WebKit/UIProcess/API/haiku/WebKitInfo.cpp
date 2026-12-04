/*
 * Copyright 2012, Alexandre Deckner, alexandre.deckner@uzzl.com.
 * Distributed under the terms of the MIT License.
 */

#include "config.h"
#include "WebKitInfo.h"

#include <String.h>

#include <stdio.h>

// HAIKU_WEBKIT_VERSION comes from cmake/OptionsHaiku.cmake, WEBKIT_VERSION_STRING
// from Configurations/Version.xcconfig (PlatformHaiku.cmake).

static int versionComponent(int index)
{
	int components[3] = { 0, 0, 0 };
	sscanf(WEBKIT_VERSION_STRING, "%d.%d.%d", &components[0], &components[1],
		&components[2]);
	return components[index];
}


/*static*/ BString
WebKitInfo::HaikuWebKitVersion()
{
	return HAIKU_WEBKIT_VERSION;
}


/*static*/ BString
WebKitInfo::WebKitVersion()
{
	return WEBKIT_VERSION_STRING;
}


/*static*/ int
WebKitInfo::WebKitMajorVersion()
{
	return versionComponent(0);
}


/*static*/ int
WebKitInfo::WebKitMinorVersion()
{
	return versionComponent(1);
}


/*static*/ int
WebKitInfo::WebKitTinyVersion()
{
	return versionComponent(2);
}
