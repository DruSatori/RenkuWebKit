/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

// Stand-in for WebKit's config.h, so that MediaSourceDemuxerHaiku.cpp builds on its own (it uses no WTF).

#pragma once

#define ENABLE(WTF_FEATURE) (ENABLE_##WTF_FEATURE)
#define ENABLE_MEDIA_SOURCE 1
