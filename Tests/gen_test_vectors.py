#!/usr/bin/env python3
"""Generate deterministic AV1 OBU bitstreams and av1C atoms for XeAV1 tests."""
import os
import pathlib
import sys

probe_dir = os.environ.get("XEAV1_PROBE_DIR")
if probe_dir:
    sys.path.insert(0, probe_dir)
import gen_av1_fixture as g

OUT_H = pathlib.Path(__file__).resolve().parent / "test_vectors.h"


class BitWriter:
    def __init__(self):
        self.buf = bytearray()
        self.cur = 0
        self.bit_idx = 0

    def f(self, val: int, n: int):
        for i in range(n - 1, -1, -1):
            self.cur = ((self.cur << 1) | ((val >> i) & 1)) & 0xFF
            self.bit_idx += 1
            if self.bit_idx == 8:
                self.buf.append(self.cur)
                self.cur = 0
                self.bit_idx = 0

    def byte_align(self):
        while self.bit_idx != 0:
            self.f(0, 1)

    def trailing_bits(self):
        self.f(1, 1)
        self.byte_align()


def make_obu(obu_type: int, payload: bytes) -> bytes:
    out = bytearray([(obu_type << 3) | 0x02])
    sz = len(payload)
    while True:
        b = sz & 0x7F
        sz >>= 7
        if sz:
            b |= 0x80
        out.append(b)
        if not sz:
            break
    out.extend(payload)
    return bytes(out)


def make_seq_header_obu(w: int, h: int, bit_depth: int = 8) -> bytes:
    bw = BitWriter()
    bw.f(0, 3)   # seq_profile = 0 (Main)
    bw.f(0, 1)   # still_picture = 0
    bw.f(0, 1)   # reduced_still_picture_header = 0
    bw.f(0, 1)   # timing_info_present_flag = 0
    bw.f(0, 1)   # initial_display_delay_present_flag = 0
    bw.f(0, 5)   # operating_points_cnt_minus_1 = 0
    bw.f(0, 12)  # operating_point_idc[0]
    bw.f(0, 5)   # seq_level_idx[0]
    bw.f(11, 4)  # frame_width_bits_minus_1 = 11
    bw.f(11, 4)  # frame_height_bits_minus_1 = 11
    bw.f(w - 1, 12)
    bw.f(h - 1, 12)
    bw.f(0, 1)   # frame_id_numbers_present_flag = 0
    bw.f(0, 1)   # use_128x128_superblock = 0 (64x64)
    bw.f(0, 1)   # enable_filter_intra = 0
    bw.f(0, 1)   # enable_intra_edge_filter = 0
    bw.f(0, 1)   # enable_interintra_compound = 0
    bw.f(0, 1)   # enable_masked_compound = 0
    bw.f(0, 1)   # enable_warped_motion = 0
    bw.f(0, 1)   # enable_dual_filter = 0
    bw.f(1, 1)   # enable_order_hint = 1
    bw.f(0, 1)   # enable_jnt_comp = 0
    bw.f(0, 1)   # enable_ref_frame_mvs = 0
    bw.f(1, 1)   # seq_choose_screen_content_tools = 1
    bw.f(1, 1)   # seq_choose_integer_mv = 1
    bw.f(7, 3)   # order_hint_bits_minus_1 = 7
    bw.f(0, 1)   # enable_superres = 0
    bw.f(0, 1)   # enable_cdef = 0
    bw.f(0, 1)   # enable_restoration = 0
    # color_config()
    bw.f(1 if bit_depth == 10 else 0, 1)  # high_bitdepth
    bw.f(0, 1)   # mono_chrome
    bw.f(0, 1)   # color_description_present_flag
    bw.f(0, 1)   # color_range
    bw.f(0, 2)   # chroma_sample_position
    bw.f(0, 1)   # separate_uv_delta_q
    bw.f(0, 1)   # film_grain_params_present
    bw.trailing_bits()
    return make_obu(1, bytes(bw.buf))


def make_av1c(seq_obu: bytes, bit_depth: int = 8) -> bytes:
    high_bd = 1 if bit_depth == 10 else 0
    b2 = (high_bd << 6) | (1 << 3) | (1 << 2)  # chroma_subsampling x=1, y=1
    return bytes([0x81, 0x00, b2, 0x00]) + seq_obu


def pack_tile_group(tiles: list[bytes]) -> bytes:
    out = bytearray()
    if len(tiles) > 1:
        out.append(0x00)  # tile_start_and_end_present_flag = 0 + align
        for i, t in enumerate(tiles):
            if i + 1 < len(tiles):
                szm1 = len(t) - 1
                out.extend(szm1.to_bytes(4, "little"))
            out.extend(t)
    else:
        out.extend(tiles[0])
    return bytes(out)


def make_keyframe_obu(w: int, h: int, base_q: int, tx_mode_select: bool, tile_cols_log2: int, tile_rows_log2: int, tiles: list[bytes]) -> bytes:
    sb_cols = (w + 63) // 64
    sb_rows = (h + 63) // 64
    max_tile_cols_log2 = (sb_cols - 1).bit_length() if sb_cols > 1 else 0
    max_tile_rows_log2 = (sb_rows - 1).bit_length() if sb_rows > 1 else 0
    bw = BitWriter()
    bw.f(0, 1)  # show_existing_frame = 0
    bw.f(0, 2)  # KEY_FRAME = 0
    bw.f(1, 1)  # show_frame = 1
    bw.f(0, 1)  # disable_cdf_update = 0
    bw.f(0, 1)  # allow_screen_content_tools = 0
    bw.f(0, 1)  # frame_size_override_flag = 0
    bw.f(0, 8)  # order_hint = 0
    bw.f(0, 1)  # render_and_frame_size_different = 0
    bw.f(1, 1)  # disable_frame_end_update_cdf = 1 (also exercises non-updated CDF inheritance in Inter test)
    bw.f(1, 1)  # uniform_tile_spacing_flag = 1
    if max_tile_cols_log2 > 0:
        if tile_cols_log2 > 0:
            bw.f(1, 1)
        else:
            bw.f(0, 1)
    if max_tile_rows_log2 > 0:
        if tile_rows_log2 > 0:
            bw.f(1, 1)
        else:
            bw.f(0, 1)
    if tile_cols_log2 + tile_rows_log2 > 0:
        bw.f(0, tile_cols_log2 + tile_rows_log2)
        bw.f(3, 2)  # tile_size_bytes_minus_1 = 3
    # quantization_params() (separate_uv_delta_q = 0)
    bw.f(base_q, 8)
    bw.f(0, 1)  # y_dc_delta_q coded = 0
    bw.f(0, 1)  # u_dc_delta_q coded = 0
    bw.f(0, 1)  # u_ac_delta_q coded = 0
    bw.f(0, 1)  # using_qmatrix = 0
    bw.f(0, 1)  # seg_enabled
    if base_q > 0:
        bw.f(0, 1)  # delta_q_present
    bw.f(0, 6); bw.f(0, 6); bw.f(0, 3); bw.f(0, 1)  # loop_filter
    bw.f(1 if tx_mode_select else 0, 1)  # tx_mode_select -> SELECT(2) else LARGEST(1)
    bw.f(0, 1)  # reduced_tx_set
    bw.byte_align()
    return make_obu(6, bytes(bw.buf) + pack_tile_group(tiles))


def make_inter_frame_obu(order_hint: int, refresh_flags: int, base_q: int, tile: bytes) -> bytes:
    bw = BitWriter()
    bw.f(0, 1)  # show_existing_frame = 0
    bw.f(1, 2)  # INTER_FRAME = 1
    bw.f(1, 1)  # show_frame = 1
    bw.f(0, 1)  # error_resilient_mode = 0
    bw.f(0, 1)  # disable_cdf_update = 0
    bw.f(0, 1)  # allow_screen_content_tools = 0
    bw.f(0, 1)  # frame_size_override_flag = 0
    bw.f(order_hint, 8)
    bw.f(0, 3)  # primary_ref_frame = 0 (slot 0)
    bw.f(refresh_flags, 8)
    bw.f(0, 1)  # frame_refs_short_signaling = 0
    for _ in range(7):
        bw.f(0, 3)  # ref_frame_idx[i] = 0
    bw.f(0, 1)  # render_and_frame_size_different = 0
    bw.f(0, 1)  # allow_high_precision_mv = 0
    bw.f(0, 1)  # is_filter_switchable = 0
    bw.f(0, 2)  # interp_filter = EIGHTTAP
    bw.f(0, 1)  # is_motion_mode_switchable = 0
    bw.f(1, 1)  # disable_frame_end_update_cdf = 1
    # tile_info (64x64 -> 1x1 SB, maxLog2=0 -> 0 bits!)
    bw.f(1, 1)  # uniform_tile_spacing_flag = 1
    # quantization_params (separate_uv_delta_q = 0)
    bw.f(base_q, 8)
    bw.f(0, 1); bw.f(0, 1); bw.f(0, 1)  # y_dc, u_dc, u_ac delta coded = 0
    bw.f(0, 1)  # using_qmatrix = 0
    # segmentation
    bw.f(0, 1)
    # delta_q
    if base_q > 0:
        bw.f(0, 1)
    # loop_filter
    bw.f(0, 6); bw.f(0, 6); bw.f(0, 3); bw.f(0, 1)
    # tx_mode
    bw.f(0, 1)  # LARGEST
    # reference_select
    bw.f(0, 1)  # SINGLE_REFERENCE only
    # reduced_tx_set
    bw.f(0, 1)
    # global_motion_params (7 refs, is_global=0 -> 7 bits)
    for _ in range(7):
        bw.f(0, 1)
    bw.byte_align()
    return make_obu(6, bytes(bw.buf) + tile)


def make_show_existing_obu(slot: int) -> bytes:
    bw = BitWriter()
    bw.f(1, 1)
    bw.f(slot, 3)
    bw.trailing_bits()
    return make_obu(3, bytes(bw.buf))


def emit_c_array(f, name: str, data: bytes):
    f.write(f"static const uint8_t {name}[] = {{\n")
    for i in range(0, len(data), 12):
        chunk = ", ".join(f"0x{b:02x}" for b in data[i : i + 12])
        f.write(f"    {chunk},\n")
    f.write("};\n\n")


def main():
    _, arrs_q3 = g.build_cdf_table(3)

    # 1. tile_dc_q3 (Q=220, TX_MODE_LARGEST): decodes Y == 0x81 on Gen12 AVP
    tile_dc_q3 = bytes.fromhex("0000c000")

    # 1b. Complete valid DC coeff=+1 tile with U.txb_skip=1, V.txb_skip=1
    tile_dc_valid = g.encode_av1_tile([
        (0, arrs_q3["defaultPartitionCdfNxN"][1][8 * 9 : 9 * 9]),
        (0, arrs_q3["defaultSkipCdfs"][1][0:1]),
        (0, arrs_q3["defaultKfYModeCdf"][1][0:12]),
        (0, arrs_q3["defaultUvModeCdf0"][1][0:12]),
        (0, arrs_q3["av1DefaultTxbSkipCdfs"][1][3*5*13 + 4*13 + 0 : 3*5*13 + 4*13 + 1]),
        (0, arrs_q3["av1DefaultEobMulti1024Cdfs"][1][3*2*2*10 : 3*2*2*10 + 10]),
        (0, arrs_q3["av1DefaultCoeffBaseEobMultiCdfs"][1][3*5*2*4*2 + 4*2*4*2 : 3*5*2*4*2 + 4*2*4*2 + 2]),
        (0, arrs_q3["av1DefaultDcSignCdfs"][1][3*2*3 + 0 : 3*2*3 + 1]),
        (1, arrs_q3["av1DefaultTxbSkipCdfs"][1][3*5*13 + 3*13 + 7 : 3*5*13 + 3*13 + 8]),
        (1, arrs_q3["av1DefaultTxbSkipCdfs"][1][3*5*13 + 3*13 + 7 : 3*5*13 + 3*13 + 8]),
    ])

    # 2. tile_skip (Q=220 or Q=128): PARTITION_NONE, skip=1, Y=DC, UV=DC -> Y == 0x80 (or 10-bit 512)
    tile_skip = g.encode_av1_tile([
        (0, arrs_q3["defaultPartitionCdfNxN"][1][8 * 9 : 9 * 9]),
        (1, arrs_q3["defaultSkipCdfs"][1][0:1]),
        (0, arrs_q3["defaultKfYModeCdf"][1][0:12]),
        (0, arrs_q3["defaultUvModeCdf0"][1][0:12]),
    ])

    # 3. inter_tile_globalmv: PARTITION_NONE, skip=1, is_inter=1, single_ref=LAST, newmv=1(NO), zeromv=0(GLOBALMV)
    tile_inter = g.encode_av1_tile([
        (0, arrs_q3["defaultPartitionCdfNxN"][1][8 * 9 : 9 * 9]),
        (1, arrs_q3["defaultSkipCdfs"][1][0:1]),
        (1, arrs_q3["defaultIntraInterCdf"][1][0:1]),
        (0, arrs_q3["defaultSingleRefCdf"][1][0:1]),
        (0, arrs_q3["defaultSingleRefCdf"][1][1:2]),
        (0, arrs_q3["defaultSingleRefCdf"][1][2:3]),
        (1, arrs_q3["defaultNewmvCdf"][1][0:1]),
        (0, arrs_q3["defaultZeromvCdf"][1][0:1]),
    ])

    seq_64_8 = make_seq_header_obu(64, 64, 8)
    av1c_64_8 = make_av1c(seq_64_8, 8)
    kf_q3_64 = seq_64_8 + make_keyframe_obu(64, 64, 220, False, 0, 0, [tile_dc_q3])
    pf_64 = make_inter_frame_obu(1, 0x01, 220, tile_inter)
    show_slot0 = make_show_existing_obu(0)

    seq_128_8 = make_seq_header_obu(128, 128, 8)
    av1c_128_8 = make_av1c(seq_128_8, 8)
    kf_2x2_128 = seq_128_8 + make_keyframe_obu(128, 128, 220, False, 1, 1, [tile_dc_q3, tile_dc_q3, tile_dc_q3, tile_dc_q3])

    seq_64_10 = make_seq_header_obu(64, 64, 10)
    av1c_64_10 = make_av1c(seq_64_10, 10)
    kf_skip_10 = seq_64_10 + make_keyframe_obu(64, 64, 128, False, 0, 0, [tile_skip])

    with open(OUT_H, "w") as f:
        f.write("#pragma once\n#include <stdint.h>\n\n")
        emit_c_array(f, "kAv1C_64x64_8bit", av1c_64_8)
        emit_c_array(f, "kSample_KF_64x64_8bit_DC81", kf_q3_64)
        emit_c_array(f, "kSample_PF_64x64_8bit_SkipInter", pf_64)
        emit_c_array(f, "kSample_ShowExisting_Slot0", show_slot0)
        emit_c_array(f, "kAv1C_128x128_8bit", av1c_128_8)
        emit_c_array(f, "kSample_KF_128x128_2x2Tiles_DC81", kf_2x2_128)
        emit_c_array(f, "kAv1C_64x64_10bit", av1c_64_10)
        emit_c_array(f, "kSample_KF_64x64_10bit_Skip", kf_skip_10)

    print(f"Generated {OUT_H}")


if __name__ == "__main__":
    main()
