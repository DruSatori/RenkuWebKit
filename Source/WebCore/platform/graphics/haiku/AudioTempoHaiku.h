/*
 * Copyright (c) 2026 Dru Satori @ Druware Software Designs
 * SPDX-License-Identifier: MIT
 * License text: RENKU-LICENSE.md at the repository root.
 */

#pragma once

#if ENABLE(MEDIA_SOURCE)

#include <cstdint>
#include <memory>
#include <vector>

struct AVFilterContext;
struct AVFilterGraph;
struct SwrContext;

namespace WebCore {

/**
 * @brief Makes stereo float faster or slower, with FFmpeg's "atempo" if the pitch is to stay, else by resampling.
 *
 * The number of frames is exact: after finish(), n frames of media have become n / speed() frames, rounded. So the media
 * time of a frame follows from its number. atempo shifts what is heard a little against that, by up to some 30 ms and by
 * less than 15 ms on average, as it joins pieces of the sound where they fit.
 *
 * For one thread.
 */
class AudioTempoHaiku {
public:
    static constexpr double minimumSpeed = .5;
    static constexpr double maximumSpeed = 4;

    /** @brief Null if FFmpeg cannot do it. */
    static std::unique_ptr<AudioTempoHaiku> create(int rate, double speed, bool preservesPitch);
    ~AudioTempoHaiku();

    /** @brief That of resampling is rounded to whole Hz. */
    double speed() const { return m_speed; }

    /** @brief Takes frames of media, silence if @a samples is null, and appends what comes out. @return false after an error. */
    bool process(const float* samples, int64_t frames, std::vector<float>& out);
    /** @brief Appends the rest. It cannot be used any more then. */
    bool finish(std::vector<float>& out);

private:
    AudioTempoHaiku() = default;
    bool openFilter(int rate);
    bool openResampler(int rate);
    bool receive(std::vector<float>& out);

    double m_speed { 1 };
    AVFilterGraph* m_graph { nullptr }; // Either this
    AVFilterContext* m_source { nullptr };
    AVFilterContext* m_sink { nullptr };
    SwrContext* m_resampler { nullptr }; // or this.
    int m_rate { 0 };
    int64_t m_framesIn { 0 };
    int64_t m_framesOut { 0 };
};

} // namespace WebCore

#endif // ENABLE(MEDIA_SOURCE)
