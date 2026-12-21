#include "Test.h"
#include "media/H264Nal.h"

#include <vector>

using namespace lc;

namespace {

// Minimal RBSP bit writer for building parameter sets.
class BitWriter {
public:
    void Bit(uint32_t b) {
        cur_ = static_cast<uint8_t>((cur_ << 1) | (b & 1));
        if (++n_ == 8) { bytes_.push_back(cur_); cur_ = 0; n_ = 0; }
    }
    void Bits(uint32_t v, int count) { for (int i = count - 1; i >= 0; --i) Bit(v >> i); }
    void Ue(uint32_t v) {
        const uint32_t x = v + 1;
        int len = 0;
        while ((x >> len) > 1) ++len;
        Bits(0, len);
        Bits(x, len + 1);
    }
    std::vector<uint8_t> Finish() {
        Bit(1);  // rbsp_stop_one_bit
        while (n_ != 0) Bit(0);
        // Emulation prevention.
        std::vector<uint8_t> out;
        int zeros = 0;
        for (uint8_t b : bytes_) {
            if (zeros >= 2 && b <= 3) { out.push_back(3); zeros = 0; }
            out.push_back(b);
            zeros = b == 0 ? zeros + 1 : 0;
        }
        return out;
    }
private:
    std::vector<uint8_t> bytes_;
    uint8_t cur_ = 0;
    int n_ = 0;
};

std::vector<uint8_t> MakeSps(uint8_t profile, uint32_t widthMbs, uint32_t heightMbs, uint32_t cropBottom) {
    BitWriter w;
    w.Bits(0x67, 8);
    w.Bits(profile, 8);
    w.Bits(0, 8);   // constraint flags
    w.Bits(40, 8);  // level 4.0
    w.Ue(0);        // sps id
    if (profile == 100) {
        w.Ue(1);  // chroma_format_idc 4:2:0
        w.Ue(0);  // bit_depth_luma_minus8
        w.Ue(0);  // bit_depth_chroma_minus8
        w.Bit(0); // qpprime_y_zero_transform_bypass
        w.Bit(0); // seq_scaling_matrix_present
    }
    w.Ue(0);  // log2_max_frame_num_minus4
    w.Ue(2);  // pic_order_cnt_type
    w.Ue(1);  // max_num_ref_frames
    w.Bit(0); // gaps
    w.Ue(widthMbs - 1);
    w.Ue(heightMbs - 1);
    w.Bit(1); // frame_mbs_only
    w.Bit(1); // direct_8x8_inference
    w.Bit(cropBottom ? 1 : 0);
    if (cropBottom) { w.Ue(0); w.Ue(0); w.Ue(0); w.Ue(cropBottom); }
    w.Bit(0); // vui
    return w.Finish();
}

std::vector<uint8_t> Concat(std::initializer_list<std::vector<uint8_t>> parts) {
    std::vector<uint8_t> v;
    for (const auto& p : parts) v.insert(v.end(), p.begin(), p.end());
    return v;
}
const std::vector<uint8_t> kStart4 = {0, 0, 0, 1};
const std::vector<uint8_t> kStart3 = {0, 0, 1};

}  // namespace

TEST(nal_split_handles_3_and_4_byte_start_codes) {
    const auto data = Concat({kStart4, {0x09, 0xF0}, kStart3, {0x67, 1, 2}, kStart3, {0x68, 3}, kStart4, {0x65, 9, 9, 9}});
    const auto nals = h264::SplitAnnexB(data);
    REQUIRE(nals.size() == 4);
    CHECK_EQ(h264::NalTypeOf(nals[0][0]), uint8_t(9));
    CHECK_EQ(h264::NalTypeOf(nals[1][0]), uint8_t(7));
    CHECK_EQ(nals[1].size(), size_t(3));
    CHECK_EQ(h264::NalTypeOf(nals[3][0]), uint8_t(5));
    CHECK_EQ(nals[3].size(), size_t(4));
}

TEST(nal_annexb_to_avcc_moves_parameter_sets_and_drops_aud) {
    const auto sps = MakeSps(100, 120, 68, 4);
    const std::vector<uint8_t> pps = {0x68, 0xEB, 0xE3, 0xCB};
    const std::vector<uint8_t> idr = {0x65, 0x88, 0x84, 0x00, 0x33};
    const auto data = Concat({kStart4, {0x09, 0xF0}, kStart4, sps, kStart4, pps, kStart3, idr});
    h264::AccessUnit au;
    REQUIRE(h264::AnnexBToAvcc(data, &au));
    CHECK(au.keyframe);
    CHECK(au.sps == sps);
    CHECK(au.pps == pps);
    REQUIRE(au.avcc.size() == 4 + idr.size());
    CHECK_EQ(au.avcc[3], uint8_t(idr.size()));
    CHECK_EQ(au.avcc[4], uint8_t(0x65));
}

TEST(nal_non_idr_frame_is_not_keyframe) {
    const auto data = Concat({kStart4, {0x41, 0x9A, 0x00, 0x11}});
    h264::AccessUnit au;
    REQUIRE(h264::AnnexBToAvcc(data, &au));
    CHECK(!au.keyframe);
    CHECK(au.sps.empty());
    CHECK_EQ(au.avcc.size(), size_t(8));
}

TEST(nal_empty_input_rejected) {
    h264::AccessUnit au;
    CHECK(!h264::AnnexBToAvcc({}, &au));
    const std::vector<uint8_t> onlyAud = {0, 0, 0, 1, 0x09, 0xF0};
    CHECK(!h264::AnnexBToAvcc(onlyAud, &au));
}

TEST(nal_sps_dimensions_with_cropping) {
    uint32_t w = 0, h = 0;
    CHECK(h264::ParseSpsDimensions(MakeSps(100, 120, 68, 4), &w, &h));
    CHECK_EQ(w, 1920u);
    CHECK_EQ(h, 1080u);
    CHECK(h264::ParseSpsDimensions(MakeSps(66, 80, 45, 0), &w, &h));
    CHECK_EQ(w, 1280u);
    CHECK_EQ(h, 720u);
    CHECK(h264::ParseSpsDimensions(MakeSps(100, 240, 135, 0), &w, &h));
    CHECK_EQ(w, 3840u);
    CHECK_EQ(h, 2160u);
}

TEST(nal_sps_parse_rejects_truncated) {
    auto sps = MakeSps(100, 120, 68, 4);
    sps.resize(4);
    uint32_t w = 0, h = 0;
    CHECK(!h264::ParseSpsDimensions(sps, &w, &h));
}

TEST(nal_avc_decoder_config_layout) {
    const auto sps = MakeSps(100, 120, 68, 4);
    const std::vector<uint8_t> pps = {0x68, 0xEB, 0xE3};
    const auto cfg = h264::BuildAvcDecoderConfig(sps, pps);
    REQUIRE(cfg.size() == 6 + 2 + sps.size() + 1 + 2 + pps.size() + 4);
    CHECK_EQ(cfg[0], uint8_t(1));
    CHECK_EQ(cfg[1], uint8_t(100));
    CHECK_EQ(cfg[3], uint8_t(40));
    CHECK_EQ(cfg[4], uint8_t(0xFF));  // 4-byte NAL lengths
    CHECK_EQ(cfg[5], uint8_t(0xE1));  // one SPS
    CHECK_EQ(cfg[7], uint8_t(sps.size()));
    CHECK_EQ(cfg[8 + sps.size()], uint8_t(1));  // one PPS
    CHECK_EQ(cfg[cfg.size() - 4], uint8_t(0xFD));  // chroma_format 1 with reserved bits
}

TEST(nal_avc_decoder_config_baseline_has_no_extension) {
    const auto sps = MakeSps(66, 80, 45, 0);
    const std::vector<uint8_t> pps = {0x68, 0xCE};
    const auto cfg = h264::BuildAvcDecoderConfig(sps, pps);
    CHECK_EQ(cfg.size(), 6 + 2 + sps.size() + 1 + 2 + pps.size());
    CHECK(h264::BuildAvcDecoderConfig({}, pps).empty());
}
