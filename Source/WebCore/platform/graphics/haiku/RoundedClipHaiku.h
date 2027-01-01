/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

namespace WebCore {

/** @brief A rounded rectangle that BView::ClipToShape() clips to, in the view's pixels. All are edges, not last pixels. */
struct RoundedClipHaiku {
    struct Corner {
        double width { 0 };
        double height { 0 };
    };
    double left { 0 };
    double top { 0 };
    double right { 0 };
    double bottom { 0 };
    Corner topLeft { };
    Corner topRight { };
    Corner bottomLeft { };
    Corner bottomRight { };
};

} // namespace WebCore
