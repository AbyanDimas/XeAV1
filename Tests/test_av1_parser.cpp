#include "av1_parser.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>

using namespace xeav1;

namespace {

struct BitWriter {
    std::vector<uint8_t> buf;
    uint8_t cur = 0;
    int bit_idx = 0;

    void f(uint32_t val, int n) {
        for (int i = n - 1; i >= 0; i--) {
            cur = (uint8_t)((cur << 1) | ((val >> i) & 1u));
            bit_idx++;
            if (bit_idx == 8) {
                buf.push_back(cur);
                cur = 0;
                bit_idx = 0;
            }
        }
    }

    void trailingBits() {
        f(1, 1);
        while (bit_idx != 0) f(0, 1);
    }
};

static std::vector<uint8_t> makeObu(uint8_t obu_type, const std::vector<uint8_t> &payload) {
    std::vector<uint8_t> out;
    out.push_back((uint8_t)((obu_type << 3) | 0x02)); // obu_has_size_field = 1
    uint32_t sz = (uint32_t)payload.size();
    do {
        uint8_t b = sz & 0x7Fu;
        sz >>= 7;
        if (sz) b |= 0x80u;
        out.push_back(b);
    } while (sz);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

static std::vector<uint8_t> makeSeqHeaderObu(uint16_t w, uint16_t h, uint8_t bit_depth, bool order_hint) {
    BitWriter bw;
    bw.f(0, 3); // seq_profile = 0 (Main)
    bw.f(0, 1); // still_picture
    bw.f(0, 1); // reduced_still_picture_header
    bw.f(0, 1); // timing_info_present_flag
    bw.f(0, 1); // initial_display_delay_present_flag
    bw.f(0, 5); // operating_points_cnt_minus_1 = 0
    bw.f(0, 12); // operating_point_idc[0]
    bw.f(0, 5);  // seq_level_idx[0]
    bw.f(11, 4); // frame_width_bits_minus_1 = 11 (12 bits)
    bw.f(11, 4); // frame_height_bits_minus_1 = 11 (12 bits)
    bw.f(w - 1u, 12);
    bw.f(h - 1u, 12);
    bw.f(0, 1); // frame_id_numbers_present_flag
    bw.f(0, 1); // use_128x128_superblock = 0 (64x64)
    bw.f(0, 1); // enable_filter_intra
    bw.f(0, 1); // enable_intra_edge_filter
    bw.f(0, 1); // enable_interintra_compound
    bw.f(0, 1); // enable_masked_compound
    bw.f(0, 1); // enable_warped_motion
    bw.f(0, 1); // enable_dual_filter
    bw.f(order_hint ? 1u : 0u, 1); // enable_order_hint
    if (order_hint) {
        bw.f(0, 1); // enable_jnt_comp
        bw.f(0, 1); // enable_ref_frame_mvs
    }
    bw.f(1, 1); // seq_choose_screen_content_tools
    bw.f(1, 1); // seq_choose_integer_mv
    if (order_hint) {
        bw.f(7, 3); // order_hint_bits_minus_1 = 7 -> 8-bit order hint
    }
    bw.f(0, 1); // enable_superres
    bw.f(0, 1); // enable_cdef
    bw.f(0, 1); // enable_restoration
    // color_config()
    bw.f(bit_depth == 10 ? 1u : 0u, 1); // high_bitdepth
    bw.f(0, 1); // mono_chrome
    bw.f(0, 1); // color_description_present_flag
    bw.f(0, 1); // color_range
    bw.f(0, 2); // chroma_sample_position
    bw.f(0, 1); // separate_uv_delta_q
    bw.f(0, 1); // film_grain_params_present
    bw.trailingBits();
    return makeObu(AV1_OBU_SEQUENCE_HEADER, bw.buf);
}

static std::vector<uint8_t> makeKeyFrameObu(uint8_t base_q, uint8_t tile_cols_log2, uint8_t tile_rows_log2,
                                            const std::vector<std::vector<uint8_t>> &tiles) {
    BitWriter bw;
    bw.f(0, 1); // show_existing_frame = 0
    bw.f(AV1_KEY_FRAME, 2);
    bw.f(1, 1); // show_frame = 1
    bw.f(0, 1); // disable_cdf_update = 0
    bw.f(0, 1); // allow_screen_content_tools = 0
    bw.f(0, 1); // frame_size_override_flag = 0
    bw.f(0, 8); // order_hint = 0
    bw.f(0, 1); // render_and_frame_size_different = 0
    bw.f(0, 1); // disable_frame_end_update_cdf = 0
    bw.f(1, 1); // uniform_tile_spacing_flag = 1
    // Assume up to 2x2 SBs (maxTileColsLog2/RowsLog2 depends on dimension):
    // For 128x128 (2x2 SBs of 64x64): minLog2=0, maxLog2=1
    // Write 1 bit for tile_cols_log2 (1 means stop if 0, 1 then stop at max=1)
    if (tile_cols_log2 == 0) {
        bw.f(0, 1);
    } else {
        bw.f(1, 1); // increment to 1 (= max for 128w)
    }
    if (tile_rows_log2 == 0) {
        bw.f(0, 1);
    } else {
        bw.f(1, 1);
    }
    if (tile_cols_log2 + tile_rows_log2 > 0) {
        bw.f(0, tile_cols_log2 + tile_rows_log2); // context_update_tile_id
        bw.f(3, 2); // tile_size_bytes_minus_1 = 3 (4 bytes)
    }
    // quantization_params() (separate_uv_delta_q = 0)
    bw.f(base_q, 8);
    bw.f(0, 1); // y_dc_delta_q coded = 0
    bw.f(0, 1); // u_dc_delta_q coded = 0
    bw.f(0, 1); // u_ac_delta_q coded = 0
    bw.f(0, 1); // using_qmatrix = 0
    // segmentation_params()
    bw.f(0, 1); // segmentation_enabled = 0
    // delta_q_params()
    if (base_q > 0) bw.f(0, 1); // delta_q_present = 0
    // loop_filter_params()
    bw.f(0, 6); // level 0
    bw.f(0, 6); // level 1
    bw.f(0, 3); // sharpness
    bw.f(0, 1); // loop_filter_delta_enabled = 0
    // tx_mode()
    bw.f(1, 1); // tx_mode_select = 1 (TX_MODE_SELECT)
    bw.f(0, 1); // reduced_tx_set = 0
    // byte_align before tile_group_obu inside OBU_FRAME
    while (bw.bit_idx != 0) bw.f(0, 1);

    std::vector<uint8_t> payload = bw.buf;
    if (tiles.size() > 1) {
        // tile_start_and_end_present_flag = 0 (first bit), then byte align
        payload.push_back(0x00);
        for (size_t i = 0; i < tiles.size(); i++) {
            if (i + 1 < tiles.size()) {
                uint32_t szm1 = (uint32_t)tiles[i].size() - 1u;
                payload.push_back((uint8_t)(szm1 & 0xFF));
                payload.push_back((uint8_t)((szm1 >> 8) & 0xFF));
                payload.push_back((uint8_t)((szm1 >> 16) & 0xFF));
                payload.push_back((uint8_t)((szm1 >> 24) & 0xFF));
            }
            payload.insert(payload.end(), tiles[i].begin(), tiles[i].end());
        }
    } else {
        payload.insert(payload.end(), tiles[0].begin(), tiles[0].end());
    }
    return makeObu(AV1_OBU_FRAME, payload);
}

} // namespace

int main() {
    Av1Parser p;

    // 1. Test av1C validation
    {
        auto seq = makeSeqHeaderObu(64, 64, 8, true);
        std::vector<uint8_t> av1c = {0x81, 0x00, 0x0C, 0x00};
        av1c.insert(av1c.end(), seq.begin(), seq.end());
        uint8_t prof = 99, depth = 0, cx = 0, cy = 0;
        bool mono = true;
        assert(p.parseAv1C(av1c.data(), av1c.size(), &prof, &depth, &mono, &cx, &cy));
        assert(prof == 0 && depth == 8 && !mono && cx == 1 && cy == 1);
        assert(p.seq().valid && p.seq().max_frame_width_minus_1 == 63);

        // Reject Profile 1 (4:4:4) and Monochrome
        uint8_t bad_prof[] = {0x81, 0x20, 0x0C, 0x00};
        assert(p.parseAv1C(bad_prof, sizeof(bad_prof), &prof, &depth, &mono, &cx, &cy));
        assert(prof == 1);

        uint8_t bad_mono[] = {0x81, 0x00, 0x1C, 0x00};
        assert(p.parseAv1C(bad_mono, sizeof(bad_mono), &prof, &depth, &mono, &cx, &cy));
        assert(mono == true);

        uint8_t bad_marker[] = {0x00, 0x00, 0x0C, 0x00};
        assert(!p.parseAv1C(bad_marker, sizeof(bad_marker)));
    }

    // 2. Test 128x128 2x2-tile Keyframe + show_existing_frame
    {
        Av1Parser p2;
        auto seq = makeSeqHeaderObu(128, 128, 10, true);
        std::vector<std::vector<uint8_t>> tiles = {
            {0xAA, 0xBB},
            {0xCC, 0xDD, 0xEE},
            {0x11, 0x22},
            {0x33, 0x44, 0x55, 0x66},
        };
        auto kf = makeKeyFrameObu(128, 1, 1, tiles);
        std::vector<uint8_t> tu = seq;
        tu.insert(tu.end(), kf.begin(), kf.end());

        Av1Sample sample;
        assert(p2.parseSample(tu.data(), tu.size(), sample));
        assert(sample.frames.size() == 1);
        assert(sample.frames[0].frame_type == AV1_KEY_FRAME);
        assert(sample.frames[0].frame_width == 128 && sample.frames[0].frame_height == 128);
        assert(sample.frames[0].tile_cols == 2 && sample.frames[0].tile_rows == 2);
        assert(sample.frame_tiles[0].size() == 4);
        assert(sample.frame_tiles[0][0].bs_size == 2 && tu[sample.frame_tiles[0][0].bs_offset] == 0xAA);
        assert(sample.frame_tiles[0][1].bs_size == 3 && tu[sample.frame_tiles[0][1].bs_offset] == 0xCC);
        assert(sample.frame_tiles[0][2].bs_size == 2 && tu[sample.frame_tiles[0][2].bs_offset] == 0x11);
        assert(sample.frame_tiles[0][3].bs_size == 4 && tu[sample.frame_tiles[0][3].bs_offset] == 0x33);
        assert(p2.seq().bit_depth == 10);

        // show_existing_frame for slot 3
        BitWriter bw;
        bw.f(1, 1); // show_existing_frame = 1
        bw.f(3, 3); // frame_to_show_map_idx = 3
        bw.trailingBits();
        auto show_obu = makeObu(AV1_OBU_FRAME_HEADER, bw.buf);
        Av1Sample s_show;
        assert(p2.parseSample(show_obu.data(), show_obu.size(), s_show));
        assert(s_show.frames.size() == 1);
        assert(s_show.frames[0].show_existing_frame);
        assert(s_show.frames[0].frame_to_show_map_idx == 3);
        assert(s_show.frame_tiles[0].empty());
    }

    // 3. Test Remap_Lr_Type (2->1 WIENER, 3->2 SGRPROJ, 1->3 SWITCHABLE) & ROTZOOM wmmat identity
    {
        BitWriter sbw;
        sbw.f(0, 3); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 5); sbw.f(0, 12); sbw.f(0, 5);
        sbw.f(11, 4); sbw.f(11, 4); sbw.f(63, 12); sbw.f(63, 12);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(1, 1); sbw.f(1, 1);
        sbw.f(0, 1); // enable_superres = 0
        sbw.f(0, 1); // enable_cdef = 0
        sbw.f(1, 1); // enable_restoration = 1
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 2);
        sbw.f(0, 1); sbw.f(0, 1);
        sbw.trailingBits();
        auto seq_lr = makeObu(AV1_OBU_SEQUENCE_HEADER, sbw.buf);

        BitWriter fbw;
        fbw.f(0, 1); fbw.f(AV1_KEY_FRAME, 2); fbw.f(1, 1);
        fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(1, 1); // uniform_tile_spacing = 1 (64x64 -> no cols/rows bits)
        fbw.f(120, 8); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(0, 1); // seg_enabled = 0
        fbw.f(0, 1); // delta_q_present = 0
        fbw.f(0, 6); fbw.f(0, 6); fbw.f(0, 3); fbw.f(0, 1);
        // lr_params(): Y=2 (WIENER->1), U=3 (SGRPROJ->2), V=1 (SWITCHABLE->3)
        fbw.f(2, 2); fbw.f(3, 2); fbw.f(1, 2);
        fbw.f(0, 1); // lr_unit_shift = 0
        fbw.f(0, 1); // lr_uv_shift = 0
        fbw.f(1, 1); // tx_mode = SELECT
        fbw.f(0, 1); // reduced_tx_set = 0
        while (fbw.bit_idx != 0) fbw.f(0, 1);
        std::vector<uint8_t> pay = fbw.buf;
        pay.push_back(0xAA);
        auto kf_lr = makeObu(AV1_OBU_FRAME, pay);

        Av1Parser p3;
        Av1Sample s3;
        std::vector<uint8_t> tu = seq_lr;
        tu.insert(tu.end(), kf_lr.begin(), kf_lr.end());
        assert(p3.parseSample(tu.data(), tu.size(), s3));
        assert(s3.frames.size() == 1);
        assert(s3.frames[0].lr_type[0] == 1); // Remap_Lr_Type[2] = WIENER(1)
        assert(s3.frames[0].lr_type[1] == 2); // Remap_Lr_Type[3] = SGRPROJ(2)
        assert(s3.frames[0].lr_type[2] == 3); // Remap_Lr_Type[1] = SWITCHABLE(3)
    }

    // 4. Test film_grain_params() with ncb=1, ncr=0 (must NOT read cr_mult/luma/offset)
    {
        BitWriter sbw;
        sbw.f(0, 3); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 5); sbw.f(0, 12); sbw.f(0, 5);
        sbw.f(11, 4); sbw.f(11, 4); sbw.f(63, 12); sbw.f(63, 12);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(1, 1); sbw.f(1, 1);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); // superres, cdef, restoration = 0
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 2); sbw.f(0, 1);
        sbw.f(1, 1); // film_grain_params_present = 1
        sbw.trailingBits();
        auto seq_fg = makeObu(AV1_OBU_SEQUENCE_HEADER, sbw.buf);

        BitWriter fbw;
        fbw.f(0, 1); fbw.f(AV1_KEY_FRAME, 2); fbw.f(1, 1);
        fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(1, 1); // uniform_tile_spacing = 1
        fbw.f(120, 8); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(0, 1); // seg_enabled = 0
        fbw.f(0, 1); // delta_q_present = 0
        fbw.f(0, 6); fbw.f(0, 6); fbw.f(0, 3); fbw.f(0, 1);
        fbw.f(1, 1); // tx_mode = SELECT
        fbw.f(0, 1); // reduced_tx_set = 0
        // film_grain_params(): apply_grain=1, seed, ny=0, cfl=0, ncb=1, ncr=0
        fbw.f(1, 1); fbw.f(0x1234, 16);
        fbw.f(0, 4); // ny = 0
        fbw.f(0, 1); // chroma_scaling_from_luma = 0
        fbw.f(1, 4); fbw.f(16, 8); fbw.f(32, 8); // ncb = 1 (1 point)
        fbw.f(0, 4); // ncr = 0
        fbw.f(0, 2); // grain_scaling_minus_8
        fbw.f(0, 2); // ar_coeff_lag = 0 -> nuv_ar = 0
        fbw.f(0, 2); fbw.f(0, 2); // ar_coeff_shift, grain_scale_shift
        fbw.f(128, 8); fbw.f(64, 8); fbw.f(10, 9); // cb_mult, cb_luma_mult, cb_offset ONLY
        fbw.f(0, 1); fbw.f(0, 1); // overlap, clip
        while (fbw.bit_idx != 0) fbw.f(0, 1);
        size_t expected_hdr_bytes = fbw.buf.size();
        std::vector<uint8_t> pay = fbw.buf;
        pay.push_back(0x55); // exact 1-byte tile payload
        auto kf_fg = makeObu(AV1_OBU_FRAME, pay);

        Av1Parser p4;
        Av1Sample s4;
        std::vector<uint8_t> tu = seq_fg;
        tu.insert(tu.end(), kf_fg.begin(), kf_fg.end());
        assert(p4.parseSample(tu.data(), tu.size(), s4));
        assert(s4.frames.size() == 1);
        assert(s4.frames[0].apply_grain);
        assert(s4.frame_tiles[0].size() == 1);
        assert(s4.frame_tiles[0][0].bs_size == 1);
        assert(s4.frame_tiles[0][0].bs_offset == seq_fg.size() + 2u + expected_hdr_bytes);
    }

    // 5. Test CICP color metadata + OBU_METADATA HDR_CLL & HDR_MDCV parsing
    {
        BitWriter sbw;
        sbw.f(0, 3); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 5); sbw.f(0, 12); sbw.f(0, 5);
        sbw.f(11, 4); sbw.f(11, 4); sbw.f(63, 12); sbw.f(63, 12);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1);
        sbw.f(1, 1); sbw.f(1, 1);
        sbw.f(0, 1); sbw.f(0, 1); sbw.f(0, 1); // superres, cdef, restoration = 0
        sbw.f(1, 1); // high_bitdepth = 1 (10-bit)
        sbw.f(0, 1); // mono_chrome = 0
        sbw.f(1, 1); // color_description_present_flag = 1
        sbw.f(9, 8); // BT.2020 primaries
        sbw.f(16, 8); // PQ transfer (ST 2084)
        sbw.f(9, 8); // BT.2020 NCL matrix
        sbw.f(0, 1); // video range
        sbw.f(2, 2); // COLOCATED chroma sample position
        sbw.f(0, 1); // separate_uv_delta_q = 0
        sbw.f(0, 1); // film_grain_params_present = 0
        sbw.trailingBits();
        auto seq_hdr = makeObu(AV1_OBU_SEQUENCE_HEADER, sbw.buf);

        std::vector<uint8_t> cll_pay = { 1, 0x03, 0xE8, 0x00, 0xFA }; // type=1, MaxCLL=1000, MaxFALL=250
        auto obu_cll = makeObu(AV1_OBU_METADATA, cll_pay);

        std::vector<uint8_t> mdcv_pay = {
            2, // METADATA_TYPE_HDR_MDCV
            0xB5, 0xC2, 0x4C, 0x7A, // R (x,y)
            0x2B, 0x85, 0xC7, 0xAE, // G (x,y)
            0x21, 0x47, 0x0C, 0xCC, // B (x,y)
            0x50, 0x20, 0x54, 0x40, // WP (x,y)
            0x00, 0x03, 0xE8, 0x00, // lum_max = 1000.0 cd/m^2 (24.8)
            0x00, 0x00, 0x00, 0x10  // lum_min (18.14)
        };
        auto obu_mdcv = makeObu(AV1_OBU_METADATA, mdcv_pay);

        BitWriter fbw;
        fbw.f(0, 1); fbw.f(AV1_KEY_FRAME, 2); fbw.f(1, 1);
        fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(1, 1); fbw.f(120, 8); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(0, 1); fbw.f(0, 1);
        fbw.f(0, 6); fbw.f(0, 6); fbw.f(0, 3); fbw.f(0, 1);
        fbw.f(1, 1); fbw.f(0, 1);
        while (fbw.bit_idx != 0) fbw.f(0, 1);
        std::vector<uint8_t> fpay = fbw.buf;
        fpay.push_back(0xAA);
        auto kf = makeObu(AV1_OBU_FRAME, fpay);

        std::vector<uint8_t> tu = seq_hdr;
        tu.insert(tu.end(), obu_cll.begin(), obu_cll.end());
        tu.insert(tu.end(), obu_mdcv.begin(), obu_mdcv.end());
        tu.insert(tu.end(), kf.begin(), kf.end());

        Av1Parser p5;
        Av1Sample s5;
        assert(p5.parseSample(tu.data(), tu.size(), s5));
        assert(p5.seq().bit_depth == 10);
        assert(p5.seq().color_primaries == 9);
        assert(p5.seq().transfer_characteristics == 16);
        assert(p5.seq().matrix_coefficients == 9);
        assert(p5.seq().chroma_sample_position == 2);
        assert(p5.hdr().has_cll && p5.hdr().max_cll == 1000 && p5.hdr().max_fall == 250);
        assert(p5.hdr().has_mdcv && p5.hdr().luminance_max == 0x0003E800u && p5.hdr().luminance_min == 0x10u);

        // 6. Repeated identical HDR10 sequence header preserves HDR metadata;
        //    switching to SDR (BT.709) or resetDpb() clears stale HDR metadata.
        std::vector<uint8_t> tu_repeat = seq_hdr;
        tu_repeat.insert(tu_repeat.end(), kf.begin(), kf.end());
        assert(p5.parseSample(tu_repeat.data(), tu_repeat.size(), s5));
        assert(p5.hdr().has_cll && p5.hdr().has_mdcv);

        BitWriter sdr_bw;
        sdr_bw.f(0, 3); sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.f(0, 5); sdr_bw.f(0, 12); sdr_bw.f(0, 5);
        sdr_bw.f(11, 4); sdr_bw.f(11, 4); sdr_bw.f(63, 12); sdr_bw.f(63, 12);
        sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.f(1, 1); sdr_bw.f(1, 1);
        sdr_bw.f(0, 1); sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.f(1, 1); sdr_bw.f(1, 8); sdr_bw.f(1, 8); sdr_bw.f(1, 8); // BT.709 SDR
        sdr_bw.f(0, 1); sdr_bw.f(0, 2); sdr_bw.f(0, 1); sdr_bw.f(0, 1);
        sdr_bw.trailingBits();
        auto seq_sdr = makeObu(AV1_OBU_SEQUENCE_HEADER, sdr_bw.buf);
        std::vector<uint8_t> tu_sdr = seq_sdr;
        tu_sdr.insert(tu_sdr.end(), kf.begin(), kf.end());
        assert(p5.parseSample(tu_sdr.data(), tu_sdr.size(), s5));
        assert(!p5.hdr().has_cll && !p5.hdr().has_mdcv);

        assert(p5.parseSample(tu.data(), tu.size(), s5));
        assert(p5.hdr().has_cll && p5.hdr().has_mdcv);
        p5.resetDpb();
        assert(!p5.hdr().has_cll && !p5.hdr().has_mdcv);
    }

    printf("PASS: test_av1_parser all assertions succeeded\n");
    return 0;
}
