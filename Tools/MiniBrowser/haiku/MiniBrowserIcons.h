/*
 * Copyright 2026, DigitalBox98. All rights reserved.
 * Distributed under the terms of the MIT license.
 *
 * Vector-icon byte streams copied verbatim from Haiku's WebPositive.rdef
 * Kept as raw arrays so MiniBrowser needs no .rdef/resource-compilation
 * step in its CMake build.
 */
 
#ifndef MiniBrowserIcons_H
#define MiniBrowserIcons_H

#include <SupportDefs.h>

// VICN (Haiku Vector Icon Format) byte streams copied from WebPositive.rdef
extern const uint8 kIconBack[];
extern const size_t kIconBackSize;
extern const uint8 kIconForward[];
extern const size_t kIconForwardSize;
extern const uint8 kIconStop[];
extern const size_t kIconStopSize;

#endif
