#include "av1_parser.h"
#include <algorithm>
#include <string.h>

namespace xeav1 {

namespace {

class BitReader {
public:
    BitReader(const uint8_t *data, size_t bytes) : data_(data), total_bits_(bytes * 8) {}

    size_t pos() const { return bit_pos_; }
    size_t remainingBits() const { return bit_pos_ < total_bits_ ? total_bits_ - bit_pos_ : 0; }
    bool ok() const { return !overflow_; }

    uint32_t f(int n) {
        if (n <= 0) return 0;
        if (n > 32 || bit_pos_ + (size_t)n > total_bits_) {
            overflow_ = true;
            return 0;
        }
        uint32_t val = 0;
        for (int i = 0; i < n; i++) {
            size_t p = bit_pos_++;
            val = (val << 1) | ((data_[p >> 3] >> (7 - (p & 7))) & 1u);
        }
        return val;
    }

    int32_t su(int n) {
        uint32_t v = f(n);
        uint32_t sign_mask = 1u << (n - 1);
        if (v & sign_mask) v -= 2u * sign_mask;
        return (int32_t)v;
    }

    int32_t decodeSignedSubexpWithRef(int32_t low, int32_t high, int32_t r) {
        int32_t x = decodeUnsignedSubexpWithRef(high - low, r - low);
        return x + low;
    }

    uint32_t ns(uint32_t n) {
        if (n <= 1) return 0;
        uint32_t w = 0;
        for (uint32_t t = n; t > 0; t >>= 1) w++;
        uint32_t m = (1u << w) - n;
        uint32_t v = f((int)(w - 1));
        if (v < m) return v;
        uint32_t extra = f(1);
        return (v << 1) - m + extra;
    }

    uint32_t uvlc() {
        int leading = 0;
        while (leading < 32) {
            uint32_t done = f(1);
            if (!ok()) return 0;
            if (done) break;
            leading++;
        }
        if (leading >= 32) return 0xFFFFFFFFu;
        uint32_t v = f(leading);
        return v + (1u << leading) - 1u;
    }

    void byteAlign() {
        while (bit_pos_ & 7) f(1);
    }

private:
    const uint8_t *data_;
    size_t total_bits_;
    size_t bit_pos_ = 0;
    bool overflow_ = false;

    int32_t decodeSubexp(int32_t numSyms) {
        int32_t i = 0, mk = 0, k = 3;
        while (true) {
            int32_t b2 = i ? k + i - 1 : k;
            int32_t a = 1 << b2;
            if (numSyms <= mk + 3 * a) {
                return (int32_t)ns((uint32_t)(numSyms - mk)) + mk;
            } else {
                uint32_t t = f(1);
                if (!ok()) return 0;
                if (t) {
                    i++;
                    mk += a;
                } else {
                    return (int32_t)f(b2) + mk;
                }
            }
        }
    }

    int32_t decodeUnsignedSubexpWithRef(int32_t mx, int32_t r) {
        int32_t v = decodeSubexp(mx);
        if ((r << 1) <= mx) return inverseRecenter(r, v);
        return mx - 1 - inverseRecenter(mx - 1 - r, v);
    }

    static int32_t inverseRecenter(int32_t r, int32_t v) {
        if (v > 2 * r) return v;
        if (v & 1) return r - ((v + 1) >> 1);
        return r + (v >> 1);
    }
};

static bool readLeb128(const uint8_t *data, size_t size, size_t *pos, uint64_t *val) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        if (*pos >= size) return false;
        uint8_t b = data[(*pos)++];
        v |= (uint64_t)(b & 0x7fu) << (i * 7);
        if (!(b & 0x80u)) {
            if (v >= (1ULL << 32)) return false;
            *val = v;
            return true;
        }
    }
    return false;
}

static uint16_t tileLog2(uint32_t blkSize, uint32_t target) {
    uint16_t k = 0;
    while ((blkSize << k) < target) k++;
    return k;
}

static int32_t getRelativeDist(const Av1SeqHeader &seq, int32_t a, int32_t b) {
    if (!seq.enable_order_hint) return 0;
    int32_t bits = seq.order_hint_bits_minus_1 + 1;
    int32_t diff = a - b;
    int32_t m = 1 << (bits - 1);
    diff = (diff & (m - 1)) - (diff & m);
    return diff;
}

static int32_t clip3(int32_t lo, int32_t hi, int32_t v) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static const uint8_t kSegFeatureBits[AV1_SEG_LVL_MAX] = {8, 6, 6, 6, 6, 3, 0, 0};
static const bool kSegFeatureSigned[AV1_SEG_LVL_MAX] = {true, true, true, true, true, false, false, false};
static const int16_t kSegFeatureMax[AV1_SEG_LVL_MAX] = {255, 63, 63, 63, 63, 7, 0, 0};

} // namespace

void Av1Parser::resetDpb() {
    memset(dpb_, 0, sizeof(dpb_));
    hdr_ = {};
    seen_frame_header_ = false;
    cur_tiles_.clear();
}

bool Av1Parser::parseAv1C(const uint8_t *data, size_t size, uint8_t *profile_out, uint8_t *depth_out,
                          bool *monochrome_out, uint8_t *chroma_x, uint8_t *chroma_y) {
    if (!data || size < 4) return false;
    if ((data[0] & 0x80u) == 0 || (data[0] & 0x7fu) != 1) return false;
    uint8_t seq_profile = (data[1] >> 5) & 7u;
    bool high_bd = (data[2] & 0x40u) != 0;
    bool twelve_bit = (data[2] & 0x20u) != 0;
    bool monochrome = (data[2] & 0x10u) != 0;
    uint8_t cx = (data[2] >> 3) & 1u;
    uint8_t cy = (data[2] >> 2) & 1u;
    uint8_t depth = twelve_bit ? 12 : (high_bd ? 10 : 8);

    if (profile_out) *profile_out = seq_profile;
    if (depth_out) *depth_out = depth;
    if (monochrome_out) *monochrome_out = monochrome;
    if (chroma_x) *chroma_x = cx;
    if (chroma_y) *chroma_y = cy;

    // Parse optional configOBUs starting at byte 4 (usually contains Sequence Header OBU)
    size_t pos = 4;
    while (pos < size) {
        uint8_t hdr = data[pos++];
        if (hdr & 0x80u) break;
        uint8_t obu_type = (hdr >> 3) & 0x0fu;
        bool has_ext = (hdr >> 2) & 1u;
        bool has_size = (hdr >> 1) & 1u;
        if (has_ext) {
            if (pos >= size) break;
            pos++;
        }
        uint64_t obu_sz = size - pos;
        if (has_size) {
            if (!readLeb128(data, size, &pos, &obu_sz)) break;
        }
        if (pos + obu_sz > size) break;
        if (obu_type == AV1_OBU_SEQUENCE_HEADER) {
            parseSequenceHeader(data + pos, (size_t)obu_sz);
        }
        pos += (size_t)obu_sz;
    }
    return true;
}

bool Av1Parser::parseSequenceHeader(const uint8_t *data, size_t size) {
    BitReader br(data, size);
    Av1SeqHeader s;
    s.seq_profile = (uint8_t)br.f(3);
    s.still_picture = br.f(1) != 0;
    s.reduced_still_picture_header = br.f(1) != 0;

    int op_cnt_minus_1 = 0;
    if (s.reduced_still_picture_header) {
        br.f(5); // seq_level_idx[0]
    } else {
        s.timing_info_present = br.f(1) != 0;
        if (s.timing_info_present) {
            br.f(32); // num_units_in_display_tick
            br.f(32); // time_scale
            s.equal_picture_interval = br.f(1) != 0;
            if (s.equal_picture_interval) br.uvlc();
            s.decoder_model_info_present = br.f(1) != 0;
            if (s.decoder_model_info_present) {
                s.buffer_delay_length_minus_1 = (uint8_t)br.f(5);
                br.f(32);
                s.buffer_removal_time_length_minus_1 = (uint8_t)br.f(5);
                s.frame_presentation_time_length_minus_1 = (uint8_t)br.f(5);
            }
        }
        bool initial_display_delay_present = br.f(1) != 0;
        op_cnt_minus_1 = (int)br.f(5);
        for (int i = 0; i <= op_cnt_minus_1; i++) {
            br.f(12); // operating_point_idc
            uint32_t lvl = br.f(5);
            if (lvl > 7) br.f(1); // seq_tier
            if (s.decoder_model_info_present) {
                bool present = br.f(1) != 0;
                s.decoder_model_present_for_op[i] = present;
                if (present) {
                    int n = s.buffer_delay_length_minus_1 + 1;
                    br.f(n);
                    br.f(n);
                    br.f(1);
                }
            }
            if (initial_display_delay_present) {
                if (br.f(1)) br.f(4);
            }
        }
    }

    s.frame_width_bits_minus_1 = (uint8_t)br.f(4);
    s.frame_height_bits_minus_1 = (uint8_t)br.f(4);
    s.max_frame_width_minus_1 = (uint16_t)br.f(s.frame_width_bits_minus_1 + 1);
    s.max_frame_height_minus_1 = (uint16_t)br.f(s.frame_height_bits_minus_1 + 1);

    if (!s.reduced_still_picture_header) {
        s.frame_id_numbers_present = br.f(1) != 0;
        if (s.frame_id_numbers_present) {
            s.delta_frame_id_length_minus_2 = (uint8_t)br.f(4);
            s.additional_frame_id_length_minus_1 = (uint8_t)br.f(3);
        }
    }

    s.use_128x128_superblock = br.f(1) != 0;
    s.enable_filter_intra = br.f(1) != 0;
    s.enable_intra_edge_filter = br.f(1) != 0;
    if (s.reduced_still_picture_header) {
        s.enable_order_hint = false;
        s.seq_force_screen_content_tools = 2;
        s.seq_force_integer_mv = 2;
    } else {
        s.enable_interintra_compound = br.f(1) != 0;
        s.enable_masked_compound = br.f(1) != 0;
        s.enable_warped_motion = br.f(1) != 0;
        s.enable_dual_filter = br.f(1) != 0;
        s.enable_order_hint = br.f(1) != 0;
        if (s.enable_order_hint) {
            s.enable_jnt_comp = br.f(1) != 0;
            s.enable_ref_frame_mvs = br.f(1) != 0;
        }
        bool seq_choose_sct = br.f(1) != 0;
        s.seq_force_screen_content_tools = seq_choose_sct ? 2 : (uint8_t)br.f(1);
        if (s.seq_force_screen_content_tools > 0) {
            bool seq_choose_intmv = br.f(1) != 0;
            s.seq_force_integer_mv = seq_choose_intmv ? 2 : (uint8_t)br.f(1);
        } else {
            s.seq_force_integer_mv = 2;
        }
        if (s.enable_order_hint) {
            s.order_hint_bits_minus_1 = (uint8_t)br.f(3);
        }
    }

    s.enable_superres = br.f(1) != 0;
    s.enable_cdef = br.f(1) != 0;
    s.enable_restoration = br.f(1) != 0;

    // color_config()
    s.high_bitdepth = br.f(1) != 0;
    if (s.seq_profile == 2 && s.high_bitdepth) {
        s.twelve_bit = br.f(1) != 0;
        s.bit_depth = s.twelve_bit ? 12 : 10;
    } else {
        s.bit_depth = s.high_bitdepth ? 10 : 8;
    }
    if (s.seq_profile == 1) {
        s.mono_chrome = false;
    } else {
        s.mono_chrome = br.f(1) != 0;
    }
    bool color_desc_present = br.f(1) != 0;
    uint8_t cp = 2, tc = 2;
    if (color_desc_present) {
        cp = (uint8_t)br.f(8);
        tc = (uint8_t)br.f(8);
        s.matrix_coefficients = (uint8_t)br.f(8);
    } else {
        s.matrix_coefficients = 2;
    }
    s.color_primaries = cp;
    s.transfer_characteristics = tc;
    s.chroma_sample_position = 0;
    if (s.mono_chrome) {
        s.color_range = br.f(1) != 0;
        s.subsampling_x = true;
        s.subsampling_y = true;
        s.separate_uv_delta_q = false;
    } else if (cp == 1 && tc == 13 && s.matrix_coefficients == 0) {
        s.color_range = true;
        s.subsampling_x = false;
        s.subsampling_y = false;
        s.separate_uv_delta_q = br.f(1) != 0;
    } else {
        s.color_range = br.f(1) != 0;
        if (s.seq_profile == 0) {
            s.subsampling_x = true;
            s.subsampling_y = true;
        } else if (s.seq_profile == 1) {
            s.subsampling_x = false;
            s.subsampling_y = false;
        } else {
            if (s.bit_depth == 12) {
                s.subsampling_x = br.f(1) != 0;
                s.subsampling_y = s.subsampling_x ? (br.f(1) != 0) : false;
            } else {
                s.subsampling_x = true;
                s.subsampling_y = false;
            }
        }
        if (s.subsampling_x && s.subsampling_y) {
            s.chroma_sample_position = (uint8_t)br.f(2);
        }
        s.separate_uv_delta_q = br.f(1) != 0;
    }

    s.film_grain_params_present = br.f(1) != 0;

    if (!br.ok()) return false;
    // Clear stale HDR10 CLL/MDCV metadata on HDR->SDR or colorimetry switches,
    // while preserving it across repeated identical HDR sequence headers.
    const bool is_hdr = (s.transfer_characteristics == 16 || s.transfer_characteristics == 18);
    if (!is_hdr ||
        (seq_.valid && (s.color_primaries != seq_.color_primaries ||
                        s.transfer_characteristics != seq_.transfer_characteristics))) {
        hdr_ = {};
    }
    s.valid = true;
    seq_ = s;
    return true;
}

bool Av1Parser::parseFrameHeader(const uint8_t *data, size_t size, size_t *consumed_bits) {
    if (!seq_.valid) return false;
    BitReader br(data, size);
    Av1FrameHeader fh;
    const Av1SeqHeader &s = seq_;

    uint32_t id_len = 0;
    if (s.frame_id_numbers_present) {
        id_len = (uint32_t)s.additional_frame_id_length_minus_1 + s.delta_frame_id_length_minus_2 + 3u;
    }
    uint32_t all_frames = (1u << AV1_NUM_REF_FRAMES) - 1u;

    if (s.reduced_still_picture_header) {
        fh.show_existing_frame = false;
        fh.frame_type = AV1_KEY_FRAME;
        fh.show_frame = true;
        fh.showable_frame = false;
    } else {
        fh.show_existing_frame = br.f(1) != 0;
        if (fh.show_existing_frame) {
            fh.frame_to_show_map_idx = (uint8_t)br.f(3);
            if (s.decoder_model_info_present && !s.equal_picture_interval) {
                br.f(s.frame_presentation_time_length_minus_1 + 1);
            }
            if (s.frame_id_numbers_present) {
                br.f((int)id_len);
            }
            if (dpb_[fh.frame_to_show_map_idx].valid) {
                const auto &shown = dpb_[fh.frame_to_show_map_idx];
                fh.upscaled_width = shown.width;
                fh.frame_width = shown.width;
                fh.frame_height = shown.height;
                fh.render_width = shown.render_width;
                fh.render_height = shown.render_height;
                if (shown.frame_type == AV1_KEY_FRAME) {
                    fh.refresh_frame_flags = all_frames;
                }
            }
            br.byteAlign();
            *consumed_bits = br.pos();
            cur_fh_ = fh;
            return br.ok();
        }
        fh.frame_type = (uint8_t)br.f(2);
        bool intra_only = (fh.frame_type == AV1_KEY_FRAME || fh.frame_type == AV1_INTRA_ONLY_FRAME);
        fh.show_frame = br.f(1) != 0;
        if (fh.show_frame && s.decoder_model_info_present && !s.equal_picture_interval) {
            br.f(s.frame_presentation_time_length_minus_1 + 1);
        }
        if (fh.show_frame) {
            fh.showable_frame = (fh.frame_type != AV1_KEY_FRAME);
        } else {
            fh.showable_frame = br.f(1) != 0;
        }
        if (fh.frame_type == AV1_SWITCH_FRAME || (fh.frame_type == AV1_KEY_FRAME && fh.show_frame)) {
            fh.error_resilient_mode = true;
        } else {
            fh.error_resilient_mode = br.f(1) != 0;
        }
        (void)intra_only;
    }

    if (fh.frame_type == AV1_KEY_FRAME && fh.show_frame) {
        // Keyframe with show_frame resets DPB order hints cleanly
    }

    fh.disable_cdf_update = br.f(1) != 0;
    if (s.seq_force_screen_content_tools == 2) {
        fh.allow_screen_content_tools = br.f(1) != 0;
    } else {
        fh.allow_screen_content_tools = (s.seq_force_screen_content_tools != 0);
    }
    if (fh.allow_screen_content_tools) {
        if (s.seq_force_integer_mv == 2) {
            fh.force_integer_mv = br.f(1) != 0;
        } else {
            fh.force_integer_mv = (s.seq_force_integer_mv != 0);
        }
    } else {
        fh.force_integer_mv = false;
    }

    bool frame_is_intra = (fh.frame_type == AV1_KEY_FRAME || fh.frame_type == AV1_INTRA_ONLY_FRAME);
    if (frame_is_intra) {
        fh.force_integer_mv = true;
    }

    if (s.frame_id_numbers_present) {
        fh.current_frame_id = br.f((int)id_len);
    }
    bool frame_size_override = false;
    if (fh.frame_type == AV1_SWITCH_FRAME) {
        frame_size_override = true;
    } else if (!s.reduced_still_picture_header) {
        frame_size_override = br.f(1) != 0;
    }

    if (s.enable_order_hint) {
        fh.order_hint = (uint8_t)br.f(s.order_hint_bits_minus_1 + 1);
    }

    if (frame_is_intra || fh.error_resilient_mode) {
        fh.primary_ref_frame = AV1_PRIMARY_REF_NONE;
    } else {
        fh.primary_ref_frame = (uint8_t)br.f(3);
    }

    if (s.decoder_model_info_present) {
        if (br.f(1)) { // buffer_removal_time_present_flag
            for (int op = 0; op < 32; op++) {
                if (s.decoder_model_present_for_op[op]) {
                    br.f(s.buffer_removal_time_length_minus_1 + 1);
                }
            }
        }
    }

    if (fh.frame_type == AV1_SWITCH_FRAME || (fh.frame_type == AV1_KEY_FRAME && fh.show_frame)) {
        fh.refresh_frame_flags = (uint8_t)all_frames;
    } else {
        fh.refresh_frame_flags = (uint8_t)br.f(8);
    }

    if (!frame_is_intra || fh.refresh_frame_flags != all_frames) {
        if (fh.error_resilient_mode && s.enable_order_hint) {
            for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                br.f(s.order_hint_bits_minus_1 + 1); // ref_order_hint[i]
            }
        }
    }

    auto read_superres = [&]() {
        if (s.enable_superres) fh.use_superres = br.f(1) != 0;
        else fh.use_superres = false;
        if (fh.use_superres) {
            fh.superres_scale_denominator = (uint8_t)(br.f(3) + 9);
        } else {
            fh.superres_scale_denominator = 8;
        }
        fh.upscaled_width = fh.frame_width;
        fh.frame_width = (fh.upscaled_width * 8u + fh.superres_scale_denominator / 2u) / fh.superres_scale_denominator;
    };
    auto read_frame_size = [&]() {
        if (frame_size_override) {
            fh.frame_width = br.f(s.frame_width_bits_minus_1 + 1) + 1;
            fh.frame_height = br.f(s.frame_height_bits_minus_1 + 1) + 1;
        } else {
            fh.frame_width = s.max_frame_width_minus_1 + 1;
            fh.frame_height = s.max_frame_height_minus_1 + 1;
        }
        read_superres();
        fh.mi_cols = 2u * ((fh.frame_width + 7u) >> 3);
        fh.mi_rows = 2u * ((fh.frame_height + 7u) >> 3);
    };
    auto read_render_size = [&]() {
        bool diff = br.f(1) != 0;
        if (diff) {
            fh.render_width = br.f(16) + 1;
            fh.render_height = br.f(16) + 1;
        } else {
            fh.render_width = fh.upscaled_width;
            fh.render_height = fh.frame_height;
        }
    };

    if (frame_is_intra) {
        read_frame_size();
        read_render_size();
        if (fh.allow_screen_content_tools && fh.upscaled_width == fh.frame_width) {
            fh.allow_intrabc = br.f(1) != 0;
        }
    } else {
        bool short_sig = false;
        if (s.enable_order_hint) {
            short_sig = br.f(1) != 0;
            if (short_sig) {
                uint8_t last_idx = (uint8_t)br.f(3);
                uint8_t gold_idx = (uint8_t)br.f(3);
                // AV1 Spec Section 7.8 set_frame_refs()
                int8_t ref_map[AV1_REFS_PER_FRAME];
                for (int i = 0; i < AV1_REFS_PER_FRAME; i++) ref_map[i] = -1;
                ref_map[0] = (int8_t)last_idx;
                ref_map[3] = (int8_t)gold_idx;
                bool used[AV1_NUM_REF_FRAMES] = {};
                used[last_idx] = true;
                used[gold_idx] = true;
                int32_t cur_oh = fh.order_hint;
                int32_t shifted[AV1_NUM_REF_FRAMES];
                int earliest = 1 << (s.order_hint_bits_minus_1);
                for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                    shifted[i] = getRelativeDist(s, dpb_[i].order_hint, cur_oh);
                }
                auto find_latest_backward = [&]() -> int {
                    int ref = -1, latest = -1;
                    for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                        int h = shifted[i];
                        if (!used[i] && h >= 0 && (ref < 0 || h >= latest)) {
                            ref = i; latest = h;
                        }
                    }
                    return ref;
                };
                auto find_earliest_backward = [&]() -> int {
                    int ref = -1, best = 0x7fffffff;
                    for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                        int h = shifted[i];
                        if (!used[i] && h >= 0 && (ref < 0 || h < best)) {
                            ref = i; best = h;
                        }
                    }
                    return ref;
                };
                auto find_latest_forward = [&]() -> int {
                    int ref = -1, best = -0x7fffffff;
                    for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                        int h = shifted[i];
                        if (!used[i] && h < 0 && (ref < 0 || h >= best)) {
                            ref = i; best = h;
                        }
                    }
                    return ref;
                };
                int r = find_latest_backward();
                if (r >= 0) { ref_map[6] = (int8_t)r; used[r] = true; } // ALTREF
                r = find_earliest_backward();
                if (r >= 0) { ref_map[4] = (int8_t)r; used[r] = true; } // BWDREF
                r = find_earliest_backward();
                if (r >= 0) { ref_map[5] = (int8_t)r; used[r] = true; } // ALTREF2
                const int fwd_order[] = {1, 2, 4, 5, 6}; // LAST2, LAST3, BWDREF, ALTREF2, ALTREF
                for (int idx : fwd_order) {
                    if (ref_map[idx] < 0) {
                        r = find_latest_forward();
                        if (r >= 0) { ref_map[idx] = (int8_t)r; used[r] = true; }
                    }
                }
                int earliest_ref = -1, earliest_oh = 0x7fffffff;
                for (int i = 0; i < AV1_NUM_REF_FRAMES; i++) {
                    if (earliest_ref < 0 || shifted[i] < earliest_oh) {
                        earliest_ref = i; earliest_oh = shifted[i];
                    }
                }
                (void)earliest;
                for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                    if (ref_map[i] < 0) ref_map[i] = (int8_t)(earliest_ref >= 0 ? earliest_ref : 0);
                    fh.ref_frame_idx[i] = (uint8_t)ref_map[i];
                }
            }
        }
        for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
            if (!short_sig) fh.ref_frame_idx[i] = (uint8_t)br.f(3);
            if (s.frame_id_numbers_present) {
                br.f(s.delta_frame_id_length_minus_2 + 2);
            }
        }
        if (frame_size_override && !fh.error_resilient_mode) {
            bool found = false;
            for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                found = br.f(1) != 0;
                if (found) {
                    const auto &rs = dpb_[fh.ref_frame_idx[i]];
                    if (!rs.valid || !rs.width || !rs.height) return false;
                    fh.frame_width = rs.width;
                    fh.frame_height = rs.height;
                    fh.render_width = rs.render_width;
                    fh.render_height = rs.render_height;
                    break;
                }
            }
            if (!found) {
                read_frame_size();
                read_render_size();
            } else {
                read_superres();
                fh.mi_cols = 2u * ((fh.frame_width + 7u) >> 3);
                fh.mi_rows = 2u * ((fh.frame_height + 7u) >> 3);
            }
        } else {
            read_frame_size();
            read_render_size();
        }
        if (fh.force_integer_mv) {
            fh.allow_high_precision_mv = false;
        } else {
            fh.allow_high_precision_mv = br.f(1) != 0;
        }
        bool is_switchable = br.f(1) != 0;
        fh.interp_filter = is_switchable ? 4 : (uint8_t)br.f(2);
        fh.is_motion_mode_switchable = br.f(1) != 0;
        if (fh.error_resilient_mode || !s.enable_ref_frame_mvs) {
            fh.use_ref_frame_mvs = false;
        } else {
            fh.use_ref_frame_mvs = br.f(1) != 0;
        }
    }

    if (s.reduced_still_picture_header || fh.disable_cdf_update) {
        fh.disable_frame_end_update_cdf = true;
    } else {
        fh.disable_frame_end_update_cdf = br.f(1) != 0;
    }

    // tile_info()
    {
        uint32_t sb_cols = s.use_128x128_superblock ? ((fh.mi_cols + 31u) >> 5) : ((fh.mi_cols + 15u) >> 4);
        uint32_t sb_rows = s.use_128x128_superblock ? ((fh.mi_rows + 31u) >> 5) : ((fh.mi_rows + 15u) >> 4);
        uint32_t sb_shift = s.use_128x128_superblock ? 5u : 4u;
        uint32_t sb_size = sb_shift + 2u;
        uint32_t max_tile_w_sb = 4096u >> sb_size;
        uint32_t max_tile_area_sb = (4096u * 2304u) >> (2u * sb_size);
        uint16_t min_log2_cols = tileLog2(max_tile_w_sb, sb_cols);
        uint16_t max_log2_cols = tileLog2(1u, std::min(sb_cols, (uint32_t)AV1_MAX_TILE_COLS));
        uint16_t max_log2_rows = tileLog2(1u, std::min(sb_rows, (uint32_t)AV1_MAX_TILE_ROWS));
        uint16_t min_log2_tiles = std::max(min_log2_cols, tileLog2(max_tile_area_sb, sb_cols * sb_rows));

        fh.uniform_tile_spacing_flag = br.f(1) != 0;
        if (fh.uniform_tile_spacing_flag) {
            fh.tile_cols_log2 = min_log2_cols;
            while (fh.tile_cols_log2 < max_log2_cols && br.f(1)) fh.tile_cols_log2++;
            uint32_t tile_w_sb = (sb_cols + (1u << fh.tile_cols_log2) - 1u) >> fh.tile_cols_log2;
            uint16_t i = 0;
            for (uint32_t start = 0; start < sb_cols && i < AV1_MAX_TILE_COLS; start += tile_w_sb, i++) {
                fh.tile_col_start_sb[i] = (uint16_t)start;
                uint32_t end = std::min(start + tile_w_sb, sb_cols);
                fh.width_in_sbs_minus_1[i] = (uint16_t)(end - start - 1u);
            }
            fh.tile_col_start_sb[i] = (uint16_t)sb_cols;
            fh.tile_cols = i;

            uint16_t min_log2_rows = (min_log2_tiles > fh.tile_cols_log2) ? (min_log2_tiles - fh.tile_cols_log2) : 0;
            fh.tile_rows_log2 = min_log2_rows;
            while (fh.tile_rows_log2 < max_log2_rows && br.f(1)) fh.tile_rows_log2++;
            uint32_t tile_h_sb = (sb_rows + (1u << fh.tile_rows_log2) - 1u) >> fh.tile_rows_log2;
            uint16_t j = 0;
            for (uint32_t start = 0; start < sb_rows && j < AV1_MAX_TILE_ROWS; start += tile_h_sb, j++) {
                fh.tile_row_start_sb[j] = (uint16_t)start;
                uint32_t end = std::min(start + tile_h_sb, sb_rows);
                fh.height_in_sbs_minus_1[j] = (uint16_t)(end - start - 1u);
            }
            fh.tile_row_start_sb[j] = (uint16_t)sb_rows;
            fh.tile_rows = j;
        } else {
            uint32_t widest = 0, start = 0;
            uint16_t i = 0;
            while (start < sb_cols && i < AV1_MAX_TILE_COLS) {
                fh.tile_col_start_sb[i] = (uint16_t)start;
                uint32_t max_w = std::min(sb_cols - start, max_tile_w_sb);
                uint32_t w_sb = br.ns(max_w) + 1u;
                fh.width_in_sbs_minus_1[i] = (uint16_t)(w_sb - 1u);
                widest = std::max(widest, w_sb);
                start += w_sb;
                i++;
            }
            fh.tile_col_start_sb[i] = (uint16_t)sb_cols;
            fh.tile_cols = i;
            fh.tile_cols_log2 = tileLog2(1u, fh.tile_cols);

            uint32_t max_tile_h_sb = sb_rows;
            if (min_log2_tiles > 0) max_tile_h_sb = std::max(1u, max_tile_area_sb / widest);
            uint32_t start_r = 0;
            uint16_t j = 0;
            while (start_r < sb_rows && j < AV1_MAX_TILE_ROWS) {
                fh.tile_row_start_sb[j] = (uint16_t)start_r;
                uint32_t max_h = std::min(sb_rows - start_r, max_tile_h_sb);
                uint32_t h_sb = br.ns(max_h) + 1u;
                fh.height_in_sbs_minus_1[j] = (uint16_t)(h_sb - 1u);
                start_r += h_sb;
                j++;
            }
            fh.tile_row_start_sb[j] = (uint16_t)sb_rows;
            fh.tile_rows = j;
            fh.tile_rows_log2 = tileLog2(1u, fh.tile_rows);
        }
        if (fh.tile_cols_log2 > 0 || fh.tile_rows_log2 > 0) {
            fh.context_update_tile_id = (uint16_t)br.f(fh.tile_cols_log2 + fh.tile_rows_log2);
            fh.tile_size_bytes_minus_1 = (uint8_t)br.f(2);
        } else {
            fh.context_update_tile_id = 0;
            fh.tile_size_bytes_minus_1 = 0;
        }
    }

    // quantization_params()
    auto read_delta_q = [&]() -> int8_t {
        if (br.f(1)) return (int8_t)br.su(7);
        return 0;
    };
    fh.base_q_idx = (uint8_t)br.f(8);
    fh.y_dc_delta_q = read_delta_q();
    if (!s.mono_chrome) {
        bool diff_uv = s.separate_uv_delta_q ? (br.f(1) != 0) : false;
        fh.u_dc_delta_q = read_delta_q();
        fh.u_ac_delta_q = read_delta_q();
        if (diff_uv) {
            fh.v_dc_delta_q = read_delta_q();
            fh.v_ac_delta_q = read_delta_q();
        } else {
            fh.v_dc_delta_q = fh.u_dc_delta_q;
            fh.v_ac_delta_q = fh.u_ac_delta_q;
        }
    }
    fh.using_qmatrix = br.f(1) != 0;
    if (fh.using_qmatrix) {
        fh.qm_y = (uint8_t)br.f(4);
        fh.qm_u = (uint8_t)br.f(4);
        fh.qm_v = s.separate_uv_delta_q ? (uint8_t)br.f(4) : fh.qm_u;
    }

    // segmentation_params()
    fh.seg_enabled = br.f(1) != 0;
    if (fh.seg_enabled) {
        if (fh.primary_ref_frame == AV1_PRIMARY_REF_NONE) {
            fh.seg_update_map = true;
            fh.seg_temporal_update = false;
            fh.seg_update_data = true;
        } else {
            fh.seg_update_map = br.f(1) != 0;
            if (fh.seg_update_map) fh.seg_temporal_update = br.f(1) != 0;
            fh.seg_update_data = br.f(1) != 0;
        }
        if (fh.seg_update_data) {
            for (int i = 0; i < AV1_MAX_SEGMENTS; i++) {
                fh.seg_feature_mask[i] = 0;
                for (int j = 0; j < AV1_SEG_LVL_MAX; j++) {
                    bool present = br.f(1) != 0;
                    if (present) {
                        fh.seg_feature_mask[i] |= (1u << j);
                        int16_t fv = 0;
                        int bits = kSegFeatureBits[j];
                        if (kSegFeatureSigned[j]) fv = (int16_t)br.su(bits + 1);
                        else fv = (int16_t)br.f(bits);
                        fh.seg_feature_data[i][j] = (int16_t)clip3(-kSegFeatureMax[j], kSegFeatureMax[j], fv);
                    } else {
                        fh.seg_feature_data[i][j] = 0;
                    }
                }
            }
        } else if (fh.primary_ref_frame != AV1_PRIMARY_REF_NONE) {
            const auto &pref = dpb_[fh.ref_frame_idx[fh.primary_ref_frame]];
            memcpy(fh.seg_feature_mask, pref.seg_feature_mask, sizeof(fh.seg_feature_mask));
            memcpy(fh.seg_feature_data, pref.seg_feature_data, sizeof(fh.seg_feature_data));
            fh.seg_last_active_id = pref.seg_last_active_id;
            fh.seg_pre_skip = pref.seg_pre_skip;
        }
    }
    if (fh.seg_enabled && (fh.seg_update_data || fh.primary_ref_frame == AV1_PRIMARY_REF_NONE)) {
        fh.seg_last_active_id = 0;
        fh.seg_pre_skip = false;
        for (int i = 0; i < AV1_MAX_SEGMENTS; i++) {
            for (int j = 0; j < AV1_SEG_LVL_MAX; j++) {
                if (fh.seg_feature_mask[i] & (1u << j)) {
                    if (j >= AV1_SEG_LVL_REF_FRAME) fh.seg_pre_skip = true;
                    fh.seg_last_active_id = (uint8_t)i;
                }
            }
        }
    }

    // Compute lossless flags
    fh.all_lossless = true;
    for (int seg = 0; seg < AV1_MAX_SEGMENTS; seg++) {
        int32_t qi = fh.base_q_idx;
        if (fh.seg_enabled && (fh.seg_feature_mask[seg] & (1u << AV1_SEG_LVL_ALT_Q))) {
            qi = clip3(0, 255, qi + fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_Q]);
        }
        fh.seg_lossless[seg] = (qi == 0 && fh.y_dc_delta_q == 0 && fh.u_dc_delta_q == 0 &&
                                fh.u_ac_delta_q == 0 && fh.v_dc_delta_q == 0 && fh.v_ac_delta_q == 0);
        if (!fh.seg_lossless[seg]) fh.all_lossless = false;
    }
    fh.coded_lossless = fh.all_lossless && !fh.use_superres;

    // delta_q_params() + delta_lf_params()
    if (fh.base_q_idx > 0) {
        fh.delta_q_present = br.f(1) != 0;
        if (fh.delta_q_present) fh.delta_q_res = (uint8_t)br.f(2);
    }
    if (fh.delta_q_present && !fh.allow_intrabc) {
        fh.delta_lf_present = br.f(1) != 0;
        if (fh.delta_lf_present) {
            fh.delta_lf_res = (uint8_t)br.f(2);
            fh.delta_lf_multi = br.f(1) != 0;
        }
    }

    // Inherit ref_deltas / mode_deltas if primary_ref_frame valid
    if (fh.primary_ref_frame != AV1_PRIMARY_REF_NONE) {
        const auto &pref = dpb_[fh.ref_frame_idx[fh.primary_ref_frame]];
        memcpy(fh.ref_deltas, pref.ref_deltas, sizeof(fh.ref_deltas));
        memcpy(fh.mode_deltas, pref.mode_deltas, sizeof(fh.mode_deltas));
    }

    // loop_filter_params()
    if (!fh.coded_lossless && !fh.allow_intrabc) {
        fh.filter_level[0] = (uint8_t)br.f(6);
        fh.filter_level[1] = (uint8_t)br.f(6);
        if (!s.mono_chrome && (fh.filter_level[0] || fh.filter_level[1])) {
            fh.filter_level_u = (uint8_t)br.f(6);
            fh.filter_level_v = (uint8_t)br.f(6);
        }
        fh.sharpness_level = (uint8_t)br.f(3);
        fh.mode_ref_delta_enabled = br.f(1) != 0;
        if (fh.mode_ref_delta_enabled) {
            fh.mode_ref_delta_update = br.f(1) != 0;
            if (fh.mode_ref_delta_update) {
                for (int i = 0; i < 8; i++) {
                    if (br.f(1)) fh.ref_deltas[i] = (int8_t)br.su(7);
                }
                for (int i = 0; i < 2; i++) {
                    if (br.f(1)) fh.mode_deltas[i] = (int8_t)br.su(7);
                }
            }
        }
    }

    // cdef_params()
    if (s.enable_cdef && !fh.coded_lossless && !fh.allow_intrabc) {
        fh.cdef_damping_minus_3 = (uint8_t)br.f(2);
        fh.cdef_bits = (uint8_t)br.f(2);
        int cnt = 1 << fh.cdef_bits;
        for (int i = 0; i < cnt; i++) {
            uint8_t yp = (uint8_t)br.f(4);
            uint8_t ys = (uint8_t)br.f(2);
            fh.cdef_y_strengths[i] = (uint8_t)((yp << 2) | ys);
            if (!s.mono_chrome) {
                uint8_t up = (uint8_t)br.f(4);
                uint8_t us = (uint8_t)br.f(2);
                fh.cdef_uv_strengths[i] = (uint8_t)((up << 2) | us);
            }
        }
    }

    // lr_params()
    if (s.enable_restoration && !fh.all_lossless && !fh.allow_intrabc) {
        bool uses_lr = false, uses_chroma_lr = false;
        int num_planes = s.mono_chrome ? 1 : 3;
        static const uint8_t kRemapLrType[4] = {0, 3, 1, 2};
        for (int i = 0; i < num_planes; i++) {
            uint8_t t = kRemapLrType[br.f(2) & 3u];
            fh.lr_type[i] = t;
            if (t != 0) {
                uses_lr = true;
                if (i > 0) uses_chroma_lr = true;
            }
        }
        if (uses_lr) {
            if (s.use_128x128_superblock) {
                fh.lr_unit_shift = (uint8_t)(br.f(1) + 1);
            } else {
                fh.lr_unit_shift = (uint8_t)br.f(1);
                if (fh.lr_unit_shift) fh.lr_unit_shift += (uint8_t)br.f(1);
            }
            if (s.subsampling_x && s.subsampling_y && uses_chroma_lr) {
                fh.lr_uv_shift = (uint8_t)br.f(1);
            }
        }
    }

    // read_tx_mode()
    if (fh.coded_lossless) fh.tx_mode = 0;
    else fh.tx_mode = br.f(1) ? 2 : 1;

    // frame_reference_mode()
    fh.reference_select = frame_is_intra ? false : (br.f(1) != 0);

    // skip_mode_params()
    if (frame_is_intra || !fh.reference_select || !s.enable_order_hint) {
        fh.skip_mode_present = false;
    } else {
        // AV1 Spec Section 5.9.22: check if skip_mode_allowed (bi-directional or 2 forward refs)
        int fwd_idx = -1, bwd_idx = -1;
        int32_t fwd_oh = 0, bwd_oh = 0x7fffffff;
        for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
            int32_t oh = dpb_[fh.ref_frame_idx[i]].order_hint;
            int32_t rel = getRelativeDist(s, oh, fh.order_hint);
            if (rel < 0) {
                if (fwd_idx < 0 || getRelativeDist(s, oh, fwd_oh) > 0) {
                    fwd_idx = i; fwd_oh = oh;
                }
            } else if (rel > 0) {
                if (bwd_idx < 0 || getRelativeDist(s, oh, bwd_oh) < 0) {
                    bwd_idx = i; bwd_oh = oh;
                }
            }
        }
        bool allowed = false;
        if (fwd_idx >= 0 && bwd_idx >= 0) {
            allowed = true;
        } else if (fwd_idx >= 0) {
            int sec_idx = -1;
            int32_t sec_oh = 0;
            for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                int32_t oh = dpb_[fh.ref_frame_idx[i]].order_hint;
                if (getRelativeDist(s, oh, fwd_oh) < 0 &&
                    (sec_idx < 0 || getRelativeDist(s, oh, sec_oh) > 0)) {
                    sec_idx = i; sec_oh = oh;
                }
            }
            if (sec_idx >= 0) allowed = true;
        }
        fh.skip_mode_present = allowed ? (br.f(1) != 0) : false;
    }

    if (frame_is_intra || fh.error_resilient_mode || !s.enable_warped_motion) {
        fh.allow_warped_motion = false;
    } else {
        fh.allow_warped_motion = br.f(1) != 0;
    }
    fh.reduced_tx_set = br.f(1) != 0;

    // global_motion_params() (Section 5.9.25)
    for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
        fh.wm[i].wmtype = 0;
        fh.wm[i].invalid = false;
        fh.wm[i].wmmat[0] = fh.wm[i].wmmat[1] = fh.wm[i].wmmat[3] = fh.wm[i].wmmat[4] = 0;
        fh.wm[i].wmmat[2] = fh.wm[i].wmmat[5] = 1 << 16;
    }
    if (!frame_is_intra) {
        const auto &prev_ref = dpb_[fh.primary_ref_frame == AV1_PRIMARY_REF_NONE ? 0 : fh.ref_frame_idx[fh.primary_ref_frame]];
        auto read_gm_param = [&](int type, int ref, int idx) {
            int abs_bits = 12, prec_bits = 15;
            if (idx < 2) {
                if (type == 1) { // TRANSLATION
                    abs_bits = 9 - (fh.allow_high_precision_mv ? 0 : 1);
                    prec_bits = 3 - (fh.allow_high_precision_mv ? 0 : 1);
                } else {
                    abs_bits = 12;
                    prec_bits = 6;
                }
            }
            int prec_diff = 16 - prec_bits;
            int round = (idx % 3 == 2) ? (1 << 16) : 0;
            int sub = (idx % 3 == 2) ? (1 << prec_bits) : 0;
            int mx = 1 << abs_bits;
            int r = (fh.primary_ref_frame == AV1_PRIMARY_REF_NONE ? round : prev_ref.wm[ref].wmmat[idx]) >> prec_diff;
            int v = br.decodeSignedSubexpWithRef(-mx, mx + 1, r - sub);
            fh.wm[ref].wmmat[idx] = (int32_t)((uint32_t)(v + sub) << prec_diff);
        };
        for (int ref = 0; ref < AV1_REFS_PER_FRAME; ref++) {
            uint8_t type = 0;
            if (br.f(1)) {
                if (br.f(1)) type = 2; // ROTZOOM
                else type = br.f(1) ? 1 : 3; // TRANSLATION or AFFINE
            }
            fh.wm[ref].wmtype = type;
            if (type >= 2) {
                read_gm_param(type, ref, 2);
                read_gm_param(type, ref, 3);
            }
            if (type == 3) {
                read_gm_param(type, ref, 4);
                read_gm_param(type, ref, 5);
            } else {
                fh.wm[ref].wmmat[4] = -fh.wm[ref].wmmat[3];
                fh.wm[ref].wmmat[5] = fh.wm[ref].wmmat[2];
            }
            if (type >= 1) {
                read_gm_param(type, ref, 0);
                read_gm_param(type, ref, 1);
            }
            // Validate warped model invertibility (Section 7.11.3.6) lightly; AVP treats invalid via flag
            if (type >= 2) {
                int64_t a = fh.wm[ref].wmmat[2], b = fh.wm[ref].wmmat[3];
                int64_t c = fh.wm[ref].wmmat[4], d = fh.wm[ref].wmmat[5];
                int64_t det = (a * d - b * c) >> 16;
                if (det <= 0) fh.wm[ref].invalid = true;
            }
        }
    }

    // film_grain_params() (Section 5.9.30)
    if (s.film_grain_params_present && (fh.show_frame || fh.showable_frame)) {
        fh.apply_grain = br.f(1) != 0;
        if (fh.apply_grain) {
            br.f(16); // grain_seed
            bool update_grain = (fh.frame_type == AV1_INTER_FRAME || fh.frame_type == AV1_SWITCH_FRAME)
                                ? (br.f(1) != 0) : true;
            if (!update_grain) {
                br.f(3);
            } else {
                uint32_t ny = br.f(4);
                for (uint32_t i = 0; i < ny; i++) { br.f(8); br.f(8); }
                bool chroma_from_luma = s.mono_chrome ? false : (br.f(1) != 0);
                uint32_t ncb = 0, ncr = 0;
                if (!s.mono_chrome && !chroma_from_luma) {
                    ncb = br.f(4);
                    for (uint32_t i = 0; i < ncb; i++) { br.f(8); br.f(8); }
                    ncr = br.f(4);
                    for (uint32_t i = 0; i < ncr; i++) { br.f(8); br.f(8); }
                }
                br.f(2); // grain_scaling_minus_8
                uint32_t ar_lag = br.f(2);
                int ny_ar = 2 * (int)ar_lag * ((int)ar_lag + 1);
                if (ny > 0) for (int i = 0; i < ny_ar; i++) br.f(8);
                int nuv_ar = ny_ar + (ny > 0 ? 1 : 0);
                if (chroma_from_luma || ncb > 0) for (int i = 0; i < nuv_ar; i++) br.f(8);
                if (chroma_from_luma || ncr > 0) for (int i = 0; i < nuv_ar; i++) br.f(8);
                br.f(2); br.f(2);
                if (!chroma_from_luma) {
                    if (ncb > 0) { br.f(8); br.f(8); br.f(9); }
                    if (ncr > 0) { br.f(8); br.f(8); br.f(9); }
                }
                br.f(1); br.f(1);
            }
        }
    }

    for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
        fh.ref_dpb_slot[i] = fh.ref_frame_idx[i];
    }
    fh.primary_ref_slot = (fh.primary_ref_frame < AV1_REFS_PER_FRAME) ? fh.ref_frame_idx[fh.primary_ref_frame] : 0xFFu;

    if (!br.ok()) return false;
    *consumed_bits = br.pos();
    cur_fh_ = fh;
    cur_tiles_.clear();
    cur_tg_id_ = 0;
    expected_tile_ = 0;
    seen_frame_header_ = true;
    return true;
}

bool Av1Parser::parseTileGroup(const uint8_t *data, size_t size, size_t bit_offset_in_obu, uint32_t base_offset_in_sample) {
    if (!seen_frame_header_) return false;
    uint32_t num_tiles = (uint32_t)cur_fh_.tile_cols * cur_fh_.tile_rows;
    if (num_tiles == 0 || num_tiles > AV1_MAX_TILES) return false;

    size_t start_byte = (bit_offset_in_obu + 7) >> 3;
    if (start_byte >= size) return false;

    BitReader br(data + start_byte, size - start_byte);
    bool tile_start_end_present = false;
    if (num_tiles > 1) tile_start_end_present = br.f(1) != 0;

    uint32_t tg_start = 0, tg_end = 0;
    if (num_tiles == 1 || !tile_start_end_present) {
        tg_start = 0;
        tg_end = num_tiles - 1;
    } else {
        int tile_bits = cur_fh_.tile_cols_log2 + cur_fh_.tile_rows_log2;
        tg_start = br.f(tile_bits);
        tg_end = br.f(tile_bits);
    }
    if (tg_start > tg_end || tg_end >= num_tiles) return false;
    br.byteAlign();

    if (!br.ok()) return false;

    size_t pos = start_byte + (br.pos() >> 3);
    uint8_t tg_id = cur_tg_id_++;
    uint32_t tile_sz_bytes = cur_fh_.tile_size_bytes_minus_1 + 1u;

    for (uint32_t t = tg_start; t <= tg_end; t++) {
        bool last_in_tg = (t == tg_end);
        uint32_t sz = 0;
        if (last_in_tg) {
            if (pos > size) return false;
            sz = (uint32_t)(size - pos);
        } else {
            if (pos + tile_sz_bytes > size) return false;
            uint32_t v = 0;
            for (uint32_t b = 0; b < tile_sz_bytes; b++) {
                v |= (uint32_t)data[pos + b] << (b * 8);
            }
            pos += tile_sz_bytes;
            sz = v + 1u;
            if (pos + sz > size) return false;
        }
        Av1TileDesc td;
        td.tile_row = (uint16_t)(t / cur_fh_.tile_cols);
        td.tile_col = (uint16_t)(t % cur_fh_.tile_cols);
        td.tg_tile_num = (uint16_t)(t - tg_start);
        td.tile_group_id = tg_id;
        td.last_in_group = last_in_tg;
        td.bs_offset = base_offset_in_sample + (uint32_t)pos;
        td.bs_size = sz;
        cur_tiles_.push_back(td);
        pos += sz;
    }
    return true;
}

void Av1Parser::updateDpbForFrame(const Av1FrameHeader &fh, uint8_t last_active_id, bool pre_skip) {
    Av1RefSlotInfo cur;
    cur.valid = true;
    cur.width = fh.upscaled_width;
    cur.height = fh.frame_height;
    cur.render_width = fh.render_width;
    cur.render_height = fh.render_height;
    cur.order_hint = fh.order_hint;
    cur.frame_type = fh.frame_type;
    for (int r = 0; r < AV1_REFS_PER_FRAME; r++) {
        cur.ref_order_hints[r] = dpb_[fh.ref_frame_idx[r]].order_hint;
        cur.wm[r] = fh.wm[r];
    }
    cur.seg_enabled = fh.seg_enabled;
    memcpy(cur.seg_feature_mask, fh.seg_feature_mask, sizeof(cur.seg_feature_mask));
    memcpy(cur.seg_feature_data, fh.seg_feature_data, sizeof(cur.seg_feature_data));
    cur.seg_last_active_id = last_active_id;
    cur.seg_pre_skip = pre_skip;
    memcpy(cur.ref_deltas, fh.ref_deltas, sizeof(cur.ref_deltas));
    memcpy(cur.mode_deltas, fh.mode_deltas, sizeof(cur.mode_deltas));

    for (int s = 0; s < AV1_NUM_REF_FRAMES; s++) {
        if (fh.refresh_frame_flags & (1u << s)) {
            dpb_[s] = cur;
        }
    }
}

bool Av1Parser::parseSample(const uint8_t *data, size_t size, Av1Sample &out) {
    out.frames.clear();
    out.frame_tiles.clear();
    if (!data || !size) return false;

    size_t pos = 0;
    while (pos < size) {
        uint8_t hdr = data[pos++];
        if (hdr & 0x80u) return false; // obu_forbidden_bit
        uint8_t obu_type = (hdr >> 3) & 0x0fu;
        bool has_ext = (hdr >> 2) & 1u;
        bool has_size = (hdr >> 1) & 1u;
        if (has_ext) {
            if (pos >= size) return false;
            pos++;
        }
        uint64_t obu_sz = size - pos;
        if (has_size) {
            if (!readLeb128(data, size, &pos, &obu_sz)) return false;
        }
        if (pos + obu_sz > size) return false;

        const uint8_t *obu = data + pos;
        size_t sz = (size_t)obu_sz;

        switch (obu_type) {
        case AV1_OBU_SEQUENCE_HEADER:
            if (!parseSequenceHeader(obu, sz)) return false;
            break;
        case AV1_OBU_METADATA: {
            size_t mpos = 0;
            uint64_t mtype = 0;
            if (readLeb128(obu, sz, &mpos, &mtype)) {
                if (mtype == 1u && sz - mpos >= 4u) { // METADATA_TYPE_HDR_CLL
                    hdr_.max_cll = (uint16_t)(((uint16_t)obu[mpos] << 8) | obu[mpos + 1]);
                    hdr_.max_fall = (uint16_t)(((uint16_t)obu[mpos + 2] << 8) | obu[mpos + 3]);
                    hdr_.has_cll = true;
                } else if (mtype == 2u && sz - mpos >= 24u) { // METADATA_TYPE_HDR_MDCV
                    auto r16 = [&](size_t off) -> uint16_t {
                        return (uint16_t)(((uint16_t)obu[mpos + off] << 8) | obu[mpos + off + 1]);
                    };
                    auto r32 = [&](size_t off) -> uint32_t {
                        return ((uint32_t)obu[mpos + off] << 24) | ((uint32_t)obu[mpos + off + 1] << 16) |
                               ((uint32_t)obu[mpos + off + 2] << 8) | (uint32_t)obu[mpos + off + 3];
                    };
                    hdr_.primary_r[0] = r16(0);  hdr_.primary_r[1] = r16(2);
                    hdr_.primary_g[0] = r16(4);  hdr_.primary_g[1] = r16(6);
                    hdr_.primary_b[0] = r16(8);  hdr_.primary_b[1] = r16(10);
                    hdr_.white_point[0] = r16(12); hdr_.white_point[1] = r16(14);
                    hdr_.luminance_max = r32(16);
                    hdr_.luminance_min = r32(20);
                    hdr_.has_mdcv = true;
                }
            }
            break;
        }
        case AV1_OBU_FRAME_HEADER: {
            size_t cbits = 0;
            if (!parseFrameHeader(obu, sz, &cbits)) return false;
            if (cur_fh_.show_existing_frame) {
                if (cur_fh_.refresh_frame_flags == 0xFFu) {
                    Av1RefSlotInfo shown = dpb_[cur_fh_.frame_to_show_map_idx];
                    for (int s = 0; s < AV1_NUM_REF_FRAMES; s++) dpb_[s] = shown;
                }
                out.frames.push_back(cur_fh_);
                out.frame_tiles.emplace_back();
                seen_frame_header_ = false;
            }
            break;
        }
        case AV1_OBU_TILE_GROUP:
            if (!parseTileGroup(obu, sz, 0, (uint32_t)pos)) return false;
            if (cur_tiles_.size() == (size_t)cur_fh_.tile_cols * cur_fh_.tile_rows) {
                out.frames.push_back(cur_fh_);
                out.frame_tiles.push_back(cur_tiles_);
                updateDpbForFrame(cur_fh_, cur_fh_.seg_last_active_id, cur_fh_.seg_pre_skip);
                seen_frame_header_ = false;
            }
            break;
        case AV1_OBU_FRAME: {
            size_t cbits = 0;
            if (!parseFrameHeader(obu, sz, &cbits)) return false;
            if (cur_fh_.show_existing_frame) {
                if (cur_fh_.refresh_frame_flags == 0xFFu) {
                    Av1RefSlotInfo shown = dpb_[cur_fh_.frame_to_show_map_idx];
                    for (int s = 0; s < AV1_NUM_REF_FRAMES; s++) dpb_[s] = shown;
                }
                out.frames.push_back(cur_fh_);
                out.frame_tiles.emplace_back();
                seen_frame_header_ = false;
            } else {
                // OBU_FRAME calls byte_alignment() between uncompressed_header and tile_group_obu
                size_t aligned_bits = (cbits + 7u) & ~7u;
                if (!parseTileGroup(obu, sz, aligned_bits, (uint32_t)pos)) return false;
                if (cur_tiles_.size() == (size_t)cur_fh_.tile_cols * cur_fh_.tile_rows) {
                    out.frames.push_back(cur_fh_);
                    out.frame_tiles.push_back(cur_tiles_);
                    updateDpbForFrame(cur_fh_, cur_fh_.seg_last_active_id, cur_fh_.seg_pre_skip);
                    seen_frame_header_ = false;
                }
            }
            break;
        }
        default:
            break;
        }
        pos += sz;
    }
    return !out.frames.empty();
}

} // namespace xeav1
