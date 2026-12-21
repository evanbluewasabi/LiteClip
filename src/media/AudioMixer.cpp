#include "media/AudioMixer.h"

#include <algorithm>
#include <cmath>

namespace lc {

AudioTimelineMixer::AudioTimelineMixer(uint32_t sampleRate, uint32_t channels, size_t sources, uint32_t maxBufferedMs)
    : rate_(sampleRate), channels_(channels),
      capacityFrames_(static_cast<size_t>(sampleRate) * maxBufferedMs / 1000),
      tolerance_(sampleRate / 100),  // 10 ms
      sources_(sources) {
    for (auto& s : sources_) s.ring.assign(capacityFrames_ * channels_, 0.0f);
}

void AudioTimelineMixer::Reset(int64_t frame) {
    outPos_ = frame;
    for (auto& s : sources_) {
        s.head = 0;
        s.count = 0;
        s.writePos = frame;
    }
}

size_t AudioTimelineMixer::AddSource() {
    Source s;
    s.ring.assign(capacityFrames_ * channels_, 0.0f);
    s.writePos = outPos_;
    sources_.push_back(std::move(s));
    return sources_.size() - 1;
}

void AudioTimelineMixer::ClearSource(size_t source) {
    if (source >= sources_.size()) return;
    Source& s = sources_[source];
    s.head = 0;
    s.count = 0;
    s.writePos = outPos_;
    s.stats = MixerSourceStats{};
}

void AudioTimelineMixer::Append(Source& s, const float* data, size_t frames) {
    while (frames > 0) {
        if (s.count == capacityFrames_) {
            // Bounded: the consumer stalled for longer than the ring holds. Drop the incoming frames;
            // writePos stays at the end of the stored data, so later pushes are re-aligned as a gap.
            s.stats.framesDropped += frames;
            return;
        }
        const size_t tail = (s.head + s.count) % capacityFrames_;
        const size_t n = std::min({frames, capacityFrames_ - s.count, capacityFrames_ - tail});
        if (data) std::copy(data, data + n * channels_, s.ring.begin() + static_cast<ptrdiff_t>(tail * channels_));
        else std::fill(s.ring.begin() + static_cast<ptrdiff_t>(tail * channels_),
                       s.ring.begin() + static_cast<ptrdiff_t>((tail + n) * channels_), 0.0f);
        s.count += n;
        s.writePos += static_cast<int64_t>(n);
        frames -= n;
        if (data) data += n * channels_;
    }
}

void AudioTimelineMixer::AppendSilence(Source& s, size_t frames) { Append(s, nullptr, frames); }

void AudioTimelineMixer::Push(size_t source, int64_t frame, const float* data, size_t frames) {
    if (source >= sources_.size() || frames == 0) return;
    Source& s = sources_[source];
    s.stats.framesPushed += frames;
    const int64_t tol = tolerance_;
    if (frame > s.writePos + tol) {
        // Gap (silence or a discontinuity): pad so this data lands at its true position. Pull()
        // keeps writePos close to the output position, so gaps stay well below the ring size;
        // Append() drops (and counts) anything beyond capacity.
        const size_t pad = static_cast<size_t>(frame - s.writePos);
        AppendSilence(s, pad);
        s.stats.framesPadded += pad;
    } else if (frame < s.writePos - tol) {
        // Overlap: these frames (partly) cover time we already have or already mixed.
        const int64_t overlap = s.writePos - frame;
        if (overlap >= static_cast<int64_t>(frames)) { s.stats.framesDropped += frames; return; }
        data += static_cast<size_t>(overlap) * channels_;
        frames -= static_cast<size_t>(overlap);
        s.stats.framesDropped += static_cast<uint64_t>(overlap);
    }
    Append(s, data, frames);
}

size_t AudioTimelineMixer::Pull(int64_t until, std::vector<float>& out, std::vector<std::vector<float>>* perSource) {
    if (until <= outPos_) {
        out.clear();
        if (perSource) perSource->assign(sources_.size(), {});
        return 0;
    }
    const size_t n = static_cast<size_t>(until - outPos_);
    out.assign(n * channels_, 0.0f);
    if (perSource) {
        perSource->resize(sources_.size());
        for (auto& v : *perSource) v.assign(n * channels_, 0.0f);
    }
    for (size_t si = 0; si < sources_.size(); ++si) {
        Source& s = sources_[si];
        float* own = perSource ? (*perSource)[si].data() : nullptr;
        const size_t take = std::min(n, s.count);
        for (size_t i = 0; i < take; ++i) {
            const size_t idx = ((s.head + i) % capacityFrames_) * channels_;
            for (uint32_t c = 0; c < channels_; ++c) {
                out[i * channels_ + c] += s.ring[idx + c];
                if (own) own[i * channels_ + c] = s.ring[idx + c];
            }
        }
        s.head = (s.head + take) % capacityFrames_;
        s.count -= take;
        if (take < n) {
            // The source has nothing for the rest of the range: it was silent there. Anything that
            // arrives later for this range is dropped as overlap.
            s.writePos = until;
            s.count = 0;
            s.head = 0;
        }
    }
    for (float& v : out) v = std::clamp(v, -1.0f, 1.0f);
    outPos_ = until;
    return n;
}

void FloatToPcm16(const float* in, int16_t* out, size_t samples) {
    for (size_t i = 0; i < samples; ++i) {
        const float v = std::clamp(in[i], -1.0f, 1.0f);
        out[i] = static_cast<int16_t>(std::lrintf(v * 32767.0f));
    }
}

}  // namespace lc
