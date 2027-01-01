/*
 * Copyright (c) 2027 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once
#include <SoundPlayer.h>

class BBufferGroup {
public:
    BBufferGroup(size_t, int count)
        : m_wanted(count)
        , m_count(SoundBuffers::take(count))
    {
    }
    ~BBufferGroup() { SoundBuffers::used -= m_count; }
    status_t InitCheck() { return m_count == m_wanted ? B_OK : B_ERROR; }

private:
    const int m_wanted;
    const int m_count;
};
