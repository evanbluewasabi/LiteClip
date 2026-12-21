#pragma once
// Waveform overview for the editor timeline: the peak level of one audio track per 10 ms.

#include "core/Util.h"
#include "edit/ClipInfo.h"

#include <atomic>
#include <functional>
#include <vector>

namespace lc::edit {

constexpr uint32_t kPeaksPerSecond = 100;

// Decodes the whole track. `progress(peaksSoFar)` is called about four times a second (and once at
// the end) so the UI can draw the waveform while it is being computed.
Status ComputePeaks(const std::wstring& path, const ClipAudioTrack& track, int64_t duration, const std::atomic<bool>* cancel,
                    std::vector<float>* peaks, const std::function<void(const std::vector<float>&)>& progress);

}  // namespace lc::edit
