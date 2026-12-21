#include "media/H264Nal.h"

namespace lc::h264 {

std::vector<std::span<const uint8_t>> SplitAnnexB(std::span<const uint8_t> data) {
    std::vector<std::span<const uint8_t>> nals;
    const size_t n = data.size();
    // Find positions just after each start code (00 00 01).
    std::vector<size_t> starts;
    for (size_t i = 0; i + 2 < n;) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            starts.push_back(i + 3);
            i += 3;
        } else {
            ++i;
        }
    }
    for (size_t k = 0; k < starts.size(); ++k) {
        const size_t begin = starts[k];
        size_t end = (k + 1 < starts.size()) ? starts[k + 1] - 3 : n;
        // Trailing zero bytes belong to the next start code (00 00 00 01) or are trailing_zero_8bits.
        while (end > begin && data[end - 1] == 0) --end;
        if (end > begin) nals.push_back(data.subspan(begin, end - begin));
    }
    return nals;
}

bool AnnexBToAvcc(std::span<const uint8_t> annexB, AccessUnit* out) {
    out->avcc.clear();
    out->keyframe = false;
    out->sps.clear();
    out->pps.clear();
    const auto nals = SplitAnnexB(annexB);
    if (nals.empty()) return false;
    out->avcc.reserve(annexB.size() + nals.size() * 4);
    for (const auto& nal : nals) {
        const uint8_t type = NalTypeOf(nal[0]);
        if (type == kNalSps) { out->sps.assign(nal.begin(), nal.end()); continue; }
        if (type == kNalPps) { out->pps.assign(nal.begin(), nal.end()); continue; }
        if (type == kNalAud) continue;
        if (type == kNalIdr) out->keyframe = true;
        const uint32_t len = static_cast<uint32_t>(nal.size());
        out->avcc.push_back(static_cast<uint8_t>(len >> 24));
        out->avcc.push_back(static_cast<uint8_t>(len >> 16));
        out->avcc.push_back(static_cast<uint8_t>(len >> 8));
        out->avcc.push_back(static_cast<uint8_t>(len));
        out->avcc.insert(out->avcc.end(), nal.begin(), nal.end());
    }
    return !out->avcc.empty();
}

std::vector<uint8_t> BuildAvcDecoderConfig(std::span<const uint8_t> sps, std::span<const uint8_t> pps) {
    if (sps.size() < 4 || pps.empty() || sps.size() > 0xFFFF || pps.size() > 0xFFFF) return {};
    std::vector<uint8_t> c;
    c.push_back(1);        // configurationVersion
    c.push_back(sps[1]);   // AVCProfileIndication
    c.push_back(sps[2]);   // profile_compatibility
    c.push_back(sps[3]);   // AVCLevelIndication
    c.push_back(0xFF);     // reserved(6) + lengthSizeMinusOne = 3
    c.push_back(0xE1);     // reserved(3) + numOfSequenceParameterSets = 1
    c.push_back(static_cast<uint8_t>(sps.size() >> 8));
    c.push_back(static_cast<uint8_t>(sps.size()));
    c.insert(c.end(), sps.begin(), sps.end());
    c.push_back(1);        // numOfPictureParameterSets
    c.push_back(static_cast<uint8_t>(pps.size() >> 8));
    c.push_back(static_cast<uint8_t>(pps.size()));
    c.insert(c.end(), pps.begin(), pps.end());
    const uint8_t profile = sps[1];
    if (profile == 100 || profile == 110 || profile == 122 || profile == 144) {
        // ISO/IEC 14496-15: High-profile extension for 4:2:0, 8-bit (what LiteClip encodes).
        c.push_back(0xFC | 1);  // reserved(6) + chroma_format_idc = 1
        c.push_back(0xF8 | 0);  // reserved(5) + bit_depth_luma_minus8 = 0
        c.push_back(0xF8 | 0);  // reserved(5) + bit_depth_chroma_minus8 = 0
        c.push_back(0);         // numOfSequenceParameterSetExt
    }
    return c;
}

namespace {

// Exp-Golomb reader over an RBSP (emulation prevention bytes removed).
class BitReader {
public:
    explicit BitReader(std::vector<uint8_t> rbsp) : d_(std::move(rbsp)) {}
    bool ok() const { return ok_; }
    uint32_t Bit() {
        if (pos_ >= d_.size() * 8) { ok_ = false; return 0; }
        const uint32_t b = (d_[pos_ / 8] >> (7 - pos_ % 8)) & 1;
        ++pos_;
        return b;
    }
    uint32_t Bits(int n) {
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v = (v << 1) | Bit();
        return v;
    }
    uint32_t Ue() {
        int zeros = 0;
        while (Bit() == 0) {
            if (!ok_ || ++zeros > 31) { ok_ = false; return 0; }
        }
        return ((1u << zeros) - 1) + Bits(zeros);
    }
    int32_t Se() {
        const uint32_t k = Ue();
        return (k & 1) ? static_cast<int32_t>((k + 1) / 2) : -static_cast<int32_t>(k / 2);
    }

private:
    std::vector<uint8_t> d_;
    size_t pos_ = 0;
    bool ok_ = true;
};

void SkipScalingList(BitReader& br, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size; ++j) {
        if (next != 0) next = (last + br.Se() + 256) % 256;
        last = next == 0 ? last : next;
    }
}

}  // namespace

bool ParseSpsDimensions(std::span<const uint8_t> sps, uint32_t* width, uint32_t* height) {
    if (sps.size() < 4 || NalTypeOf(sps[0]) != kNalSps) return false;
    std::vector<uint8_t> rbsp;
    rbsp.reserve(sps.size());
    for (size_t i = 1; i < sps.size(); ++i) {
        if (i + 2 < sps.size() && sps[i] == 0 && sps[i + 1] == 0 && sps[i + 2] == 3) {
            rbsp.push_back(0);
            rbsp.push_back(0);
            i += 2;  // skip emulation prevention byte
            continue;
        }
        rbsp.push_back(sps[i]);
    }
    BitReader br(std::move(rbsp));
    const uint32_t profile = br.Bits(8);
    br.Bits(16);  // constraint flags + level
    br.Ue();      // seq_parameter_set_id
    uint32_t chromaFormat = 1;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 ||
        profile == 86 || profile == 118 || profile == 128 || profile == 138 || profile == 139 || profile == 134) {
        chromaFormat = br.Ue();
        if (chromaFormat == 3) br.Bit();
        br.Ue();  // bit_depth_luma_minus8
        br.Ue();  // bit_depth_chroma_minus8
        br.Bit(); // qpprime_y_zero_transform_bypass_flag
        if (br.Bit()) {
            for (int i = 0; i < (chromaFormat != 3 ? 8 : 12); ++i)
                if (br.Bit()) SkipScalingList(br, i < 6 ? 16 : 64);
        }
    }
    br.Ue();  // log2_max_frame_num_minus4
    const uint32_t pocType = br.Ue();
    if (pocType == 0) {
        br.Ue();
    } else if (pocType == 1) {
        br.Bit();
        br.Se();
        br.Se();
        const uint32_t n = br.Ue();
        if (n > 255) return false;
        for (uint32_t i = 0; i < n; ++i) br.Se();
    }
    br.Ue();   // max_num_ref_frames
    br.Bit();  // gaps_in_frame_num_value_allowed_flag
    const uint32_t wMbs = br.Ue() + 1;
    const uint32_t hMapUnits = br.Ue() + 1;
    const uint32_t frameMbsOnly = br.Bit();
    if (!frameMbsOnly) br.Bit();
    br.Bit();  // direct_8x8_inference_flag
    uint32_t cropL = 0, cropR = 0, cropT = 0, cropB = 0;
    if (br.Bit()) {
        cropL = br.Ue();
        cropR = br.Ue();
        cropT = br.Ue();
        cropB = br.Ue();
    }
    if (!br.ok() || wMbs > 1024 || hMapUnits > 1024) return false;
    const uint32_t cropUnitX = (chromaFormat == 1 || chromaFormat == 2) ? 2 : 1;
    const uint32_t cropUnitY = (chromaFormat == 1 ? 2 : 1) * (2 - frameMbsOnly);
    const uint32_t w = wMbs * 16;
    const uint32_t h = hMapUnits * 16 * (2 - frameMbsOnly);
    const uint32_t cw = (cropL + cropR) * cropUnitX, ch = (cropT + cropB) * cropUnitY;
    if (cw >= w || ch >= h) return false;
    *width = w - cw;
    *height = h - ch;
    return true;
}

}  // namespace lc::h264
