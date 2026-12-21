#include "edit/Waveform.h"

#include "edit/ClipDecoders.h"

#include <algorithm>
#include <cmath>

namespace lc::edit {

Status ComputePeaks(const std::wstring& path, const ClipAudioTrack& track, int64_t duration, const std::atomic<bool>* cancel,
                    std::vector<float>* peaks, const std::function<void(const std::vector<float>&)>& progress) {
    AudioDecoder dec;
    Status st = dec.Open(path, track);
    if (!st) return st;
    HRESULT hr = dec.Seek(0);
    if (FAILED(hr)) return Status::Fail(hr, L"Reading the audio failed.");
    constexpr size_t kPer = AudioDecoder::kRate / kPeaksPerSecond;  // 480 frames per peak
    const size_t total = static_cast<size_t>(std::max<int64_t>(duration, 0) * kPeaksPerSecond / 10'000'000 + 1);
    peaks->clear();
    peaks->reserve(total);
    std::vector<float> buf(kPer * 100 * AudioDecoder::kChannels);  // one second per read
    int64_t lastReport = QpcNow100ns();
    while (peaks->size() < total) {
        if (cancel && cancel->load()) return Status::Fail(E_ABORT, L"cancelled");
        const size_t n = std::min<size_t>(100, total - peaks->size());
        hr = dec.Read(n * kPer, buf.data());
        if (FAILED(hr)) return Status::Fail(hr, L"Decoding the audio failed (" + HrToString(hr) + L").");
        for (size_t p = 0; p < n; ++p) {
            float peak = 0;
            const float* s = buf.data() + p * kPer * AudioDecoder::kChannels;
            for (size_t k = 0; k < kPer * AudioDecoder::kChannels; ++k) peak = std::max(peak, std::fabs(s[k]));
            peaks->push_back(std::min(peak, 1.0f));
        }
        // Partial results about four times a second (copying is proportional to the length).
        if (progress && QpcNow100ns() - lastReport >= 2'500'000) {
            progress(*peaks);
            lastReport = QpcNow100ns();
        }
    }
    if (progress) progress(*peaks);
    return Status::Ok();
}

}  // namespace lc::edit
