#pragma once
#include <stdint.h>
#include <stddef.h>
#include <vector>

namespace xeav1 {

enum Av1ObuType {
    AV1_OBU_SEQUENCE_HEADER = 1,
    AV1_OBU_TEMPORAL_DELIMITER = 2,
    AV1_OBU_FRAME_HEADER = 3,
    AV1_OBU_TILE_GROUP = 4,
    AV1_OBU_METADATA = 5,
    AV1_OBU_FRAME = 6,
    AV1_OBU_REDUNDANT_FRAME_HEADER = 7,
    AV1_OBU_TILE_LIST = 8,
    AV1_OBU_PADDING = 15,
};

enum Av1FrameType {
    AV1_KEY_FRAME = 0,
    AV1_INTER_FRAME = 1,
    AV1_INTRA_ONLY_FRAME = 2,
    AV1_SWITCH_FRAME = 3,
};

enum Av1SegLvl {
    AV1_SEG_LVL_ALT_Q = 0,
    AV1_SEG_LVL_ALT_LF_Y_V = 1,
    AV1_SEG_LVL_ALT_LF_Y_H = 2,
    AV1_SEG_LVL_ALT_LF_U = 3,
    AV1_SEG_LVL_ALT_LF_V = 4,
    AV1_SEG_LVL_REF_FRAME = 5,
    AV1_SEG_LVL_SKIP = 6,
    AV1_SEG_LVL_GLOBALMV = 7,
    AV1_SEG_LVL_MAX = 8,
};

enum {
    AV1_PRIMARY_REF_NONE = 7,
    AV1_NUM_REF_FRAMES = 8,
    AV1_REFS_PER_FRAME = 7,
    AV1_MAX_SEGMENTS = 8,
    AV1_MAX_TILE_COLS = 64,
    AV1_MAX_TILE_ROWS = 64,
    AV1_MAX_TILES = 4096,
};

struct Av1SeqHeader {
    bool valid = false;
    uint8_t seq_profile = 0;
    bool still_picture = false;
    bool reduced_still_picture_header = false;
    bool timing_info_present = false;
    bool decoder_model_info_present = false;
    uint8_t buffer_delay_length_minus_1 = 0;
    uint8_t buffer_removal_time_length_minus_1 = 0;
    uint8_t frame_presentation_time_length_minus_1 = 0;
    bool equal_picture_interval = false;
    bool decoder_model_present_for_op[32] = {};

    uint16_t max_frame_width_minus_1 = 0;
    uint16_t max_frame_height_minus_1 = 0;
    uint8_t frame_width_bits_minus_1 = 0;
    uint8_t frame_height_bits_minus_1 = 0;
    bool frame_id_numbers_present = false;
    uint8_t delta_frame_id_length_minus_2 = 0;
    uint8_t additional_frame_id_length_minus_1 = 0;

    bool use_128x128_superblock = false;
    bool enable_filter_intra = false;
    bool enable_intra_edge_filter = false;
    bool enable_interintra_compound = false;
    bool enable_masked_compound = false;
    bool enable_warped_motion = false;
    bool enable_dual_filter = false;
    bool enable_order_hint = false;
    bool enable_jnt_comp = false;
    bool enable_ref_frame_mvs = false;
    uint8_t seq_force_screen_content_tools = 2;
    uint8_t seq_force_integer_mv = 2;
    uint8_t order_hint_bits_minus_1 = 0;

    bool enable_superres = false;
    bool enable_cdef = false;
    bool enable_restoration = false;

    uint8_t bit_depth = 8;
    bool high_bitdepth = false;
    bool twelve_bit = false;
    bool mono_chrome = false;
    bool color_range = false;
    bool subsampling_x = true;
    bool subsampling_y = true;
    uint8_t color_primaries = 2;
    uint8_t transfer_characteristics = 2;
    uint8_t matrix_coefficients = 2;
    uint8_t chroma_sample_position = 0; // 0=UNKNOWN, 1=VERTICAL, 2=COLOCATED
    bool separate_uv_delta_q = false;
    bool film_grain_params_present = false;
};

struct Av1HdrMetadata {
    bool has_cll = false;
    uint16_t max_cll = 0;
    uint16_t max_fall = 0;
    bool has_mdcv = false;
    uint16_t primary_r[2] = {};
    uint16_t primary_g[2] = {};
    uint16_t primary_b[2] = {};
    uint16_t white_point[2] = {};
    uint32_t luminance_max = 0;
    uint32_t luminance_min = 0;
};

struct Av1GlobalMotion {
    uint8_t wmtype = 0; // 0=IDENTITY, 1=TRANSLATION, 2=ROTZOOM, 3=AFFINE
    bool invalid = false;
    int32_t wmmat[6] = {0, 0, 1 << 16, 0, 0, 1 << 16};
};

struct Av1TileDesc {
    uint16_t tile_col = 0;
    uint16_t tile_row = 0;
    uint16_t tg_tile_num = 0;
    uint8_t tile_group_id = 0;
    bool last_in_group = false;
    uint32_t bs_offset = 0; // offset from payload start passed to AVP_IND_OBJ_BASE_ADDR_STATE
    uint32_t bs_size = 0;
};

struct Av1RefSlotInfo {
    bool valid = false;
    uint32_t width = 0;          // upscaled width
    uint32_t height = 0;         // height
    uint32_t render_width = 0;
    uint32_t render_height = 0;
    uint8_t order_hint = 0;
    uint8_t frame_type = 0;
    uint8_t ref_order_hints[AV1_REFS_PER_FRAME] = {};
    bool seg_enabled = false;
    uint8_t seg_feature_mask[AV1_MAX_SEGMENTS] = {};
    int16_t seg_feature_data[AV1_MAX_SEGMENTS][AV1_SEG_LVL_MAX] = {};
    uint8_t seg_last_active_id = 0;
    bool seg_pre_skip = false;
    int8_t ref_deltas[8] = {1, 0, 0, 0, 0, -1, -1, -1};
    int8_t mode_deltas[2] = {0, 0};
    Av1GlobalMotion wm[AV1_REFS_PER_FRAME] = {};
};

struct Av1FrameHeader {
    bool show_existing_frame = false;
    uint8_t frame_to_show_map_idx = 0;
    uint8_t frame_type = AV1_KEY_FRAME;
    bool show_frame = false;
    bool showable_frame = false;
    bool error_resilient_mode = false;
    bool disable_cdf_update = false;
    bool allow_screen_content_tools = false;
    bool force_integer_mv = false;
    uint32_t current_frame_id = 0;
    uint8_t order_hint = 0;
    uint8_t primary_ref_frame = AV1_PRIMARY_REF_NONE;
    uint8_t refresh_frame_flags = 0;

    uint32_t frame_width = 0;       // coded (possibly downscaled) width
    uint32_t frame_height = 0;
    uint32_t upscaled_width = 0;    // superres upscaled width
    uint32_t render_width = 0;
    uint32_t render_height = 0;
    uint32_t mi_cols = 0;
    uint32_t mi_rows = 0;

    bool use_superres = false;
    uint8_t superres_scale_denominator = 8;

    bool allow_intrabc = false;
    uint8_t ref_frame_idx[AV1_REFS_PER_FRAME] = {};
    bool allow_high_precision_mv = false;
    uint8_t interp_filter = 0;
    bool is_motion_mode_switchable = false;
    bool use_ref_frame_mvs = false;
    bool disable_frame_end_update_cdf = false;

    // Tile grid
    bool uniform_tile_spacing_flag = true;
    uint16_t tile_cols = 1;
    uint16_t tile_rows = 1;
    uint16_t tile_cols_log2 = 0;
    uint16_t tile_rows_log2 = 0;
    uint16_t width_in_sbs_minus_1[AV1_MAX_TILE_COLS] = {};
    uint16_t height_in_sbs_minus_1[AV1_MAX_TILE_ROWS] = {};
    uint16_t tile_col_start_sb[AV1_MAX_TILE_COLS + 1] = {};
    uint16_t tile_row_start_sb[AV1_MAX_TILE_ROWS + 1] = {};
    uint16_t context_update_tile_id = 0;
    uint8_t tile_size_bytes_minus_1 = 3;

    // Quantization
    uint8_t base_q_idx = 0;
    int8_t y_dc_delta_q = 0;
    int8_t u_dc_delta_q = 0;
    int8_t u_ac_delta_q = 0;
    int8_t v_dc_delta_q = 0;
    int8_t v_ac_delta_q = 0;
    bool using_qmatrix = false;
    uint8_t qm_y = 15, qm_u = 15, qm_v = 15;
    bool coded_lossless = false;
    bool all_lossless = false;

    // Segmentation
    bool seg_enabled = false;
    bool seg_update_map = false;
    bool seg_temporal_update = false;
    bool seg_update_data = false;
    uint8_t seg_feature_mask[AV1_MAX_SEGMENTS] = {};
    int16_t seg_feature_data[AV1_MAX_SEGMENTS][AV1_SEG_LVL_MAX] = {};
    bool seg_lossless[AV1_MAX_SEGMENTS] = {};
    uint8_t seg_last_active_id = 0;
    bool seg_pre_skip = false;

    // Delta q / lf & Mode control
    bool delta_q_present = false;
    uint8_t delta_q_res = 0;
    bool delta_lf_present = false;
    uint8_t delta_lf_res = 0;
    bool delta_lf_multi = false;

    // Loop filter
    uint8_t filter_level[2] = {};
    uint8_t filter_level_u = 0;
    uint8_t filter_level_v = 0;
    uint8_t sharpness_level = 0;
    bool mode_ref_delta_enabled = false;
    bool mode_ref_delta_update = false;
    int8_t ref_deltas[8] = {1, 0, 0, 0, 0, -1, -1, -1};
    int8_t mode_deltas[2] = {0, 0};

    // CDEF
    uint8_t cdef_damping_minus_3 = 0;
    uint8_t cdef_bits = 0;
    uint8_t cdef_y_strengths[8] = {};
    uint8_t cdef_uv_strengths[8] = {};

    // Loop restoration
    uint8_t lr_type[3] = {}; // 0=NONE, 1=SWITCHABLE, 2=WIENER, 3=SGRPROJ
    uint8_t lr_unit_shift = 0;
    uint8_t lr_uv_shift = 0;

    uint8_t tx_mode = 0; // 0=ONLY_4X4, 1=LARGEST, 2=SELECT
    bool reference_select = false;
    bool skip_mode_present = false;
    bool allow_warped_motion = false;
    bool reduced_tx_set = false;
    Av1GlobalMotion wm[AV1_REFS_PER_FRAME] = {};

    uint8_t allow_intrabc_unused = 0; // kept contiguous below
    uint8_t primary_ref_slot = 0xFF;  // DPB slot index 0..7 for primary_ref_frame, or 0xFF
    uint8_t ref_dpb_slot[AV1_REFS_PER_FRAME] = {}; // identical to ref_frame_idx[0..6], snapshot before DPB refresh

    bool apply_grain = false;
};

struct Av1Sample {
    std::vector<Av1FrameHeader> frames;
    std::vector<std::vector<Av1TileDesc>> frame_tiles;
};

class Av1Parser {
public:
    bool parseAv1C(const uint8_t *data, size_t size, uint8_t *profile_out = nullptr, uint8_t *depth_out = nullptr, bool *monochrome_out = nullptr, uint8_t *chroma_x = nullptr, uint8_t *chroma_y = nullptr);
    bool parseSample(const uint8_t *data, size_t size, Av1Sample &out);

    const Av1SeqHeader &seq() const { return seq_; }
    const Av1HdrMetadata &hdr() const { return hdr_; }
    const Av1RefSlotInfo *dpb() const { return dpb_; }
    void resetDpb();
    void updateDpbForFrame(const Av1FrameHeader &fh, uint8_t last_active_id, bool pre_skip);

private:
    Av1SeqHeader seq_;
    Av1HdrMetadata hdr_;
    Av1RefSlotInfo dpb_[AV1_NUM_REF_FRAMES];
    bool seen_frame_header_ = false;
    Av1FrameHeader cur_fh_;
    std::vector<Av1TileDesc> cur_tiles_;
    uint8_t cur_tg_id_ = 0;
    uint32_t expected_tile_ = 0;

    bool parseSequenceHeader(const uint8_t *data, size_t size);
    bool parseFrameHeader(const uint8_t *data, size_t size, size_t *consumed_bits);
    bool parseTileGroup(const uint8_t *data, size_t size, size_t bit_offset_in_obu, uint32_t base_offset_in_sample);
};

} // namespace xeav1
