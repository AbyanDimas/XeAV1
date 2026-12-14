#pragma once
#include "av1_parser.h"
#include <CoreVideo/CoreVideo.h>
#include <IOSurface/IOSurface.h>
#include <stdint.h>
#include <memory>
#include <vector>

namespace xeav1 {

struct AccelBuf {
    void *res = nullptr;
    void *cs = nullptr;
    uint32_t id = 0;
    uint8_t *cpu = nullptr;
    uint64_t size = 0;
};

struct DpbFrameResource {
    void *shared = nullptr; // non-owning reference during decoder lifetime
    CVPixelBufferRef pb = nullptr;
    AccelBuf surfY;
    AccelBuf surfUV;
    AccelBuf mvBuf;
    AccelBuf cdfBuf;
    uint32_t activeCdfId = 0;
    std::shared_ptr<DpbFrameResource> cdfOwner;
    AccelBuf segIdBuf;
    uint32_t activeSegId = 0;
    uint32_t activeSegMiCols = 0;
    uint32_t activeSegMiRows = 0;
    std::shared_ptr<DpbFrameResource> segOwner;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t mi_cols = 0;
    uint32_t mi_rows = 0;
    uint8_t bit_depth = 8;
    uint8_t order_hint = 0;
    uint8_t frame_type = 0;
    bool seg_enabled = false;
    uint8_t ref_order_hints[AV1_REFS_PER_FRAME] = {};

    ~DpbFrameResource();
};

class AvpHwDecoder {
public:
    AvpHwDecoder() = default;
    ~AvpHwDecoder();

    bool init();
    void teardown();

    // Decode a single frame (either show_existing_frame or tile-backed frame).
    // On success, returns true. *out_pb receives a retained CVPixelBufferRef iff frame.show_frame || frame.show_existing_frame.
    // Caller must CVPixelBufferRelease(*out_pb) when non-null.
    bool decodeFrame(const Av1SeqHeader &seq, const Av1FrameHeader &fh,
                     const std::vector<Av1TileDesc> &tiles,
                     const uint8_t *sample_data, size_t sample_size,
                     CVPixelBufferPoolRef vt_pool, bool full_range,
                     CVPixelBufferRef *out_pb);

private:
    void *dev_ = nullptr;
    void *shared_ = nullptr;
    void *ctx_ = nullptr;
    void *sb_base_ = nullptr;
    uint64_t sb_size_ = 0;
    void *f1_ = nullptr;
    void *f2_ = nullptr;
    void *f3_ = nullptr;
    uint64_t fsz_ = 0;
    uint32_t max_fences_ = 0;
    uint32_t fence_idx_ = 0;

    AccelBuf cdf_default_[4];
    AccelBuf bs_buf_;
    AccelBuf st_buf_;
    AccelBuf scratch_buf_;
    uint32_t scratch_sb_w_ = 0;
    uint32_t scratch_sb_h_ = 0;
    uint32_t scratch_tile_cols_ = 0;
    uint32_t scratch_tile_cnt_ = 0;
    uint8_t scratch_depth_ = 0;
    bool scratch_sb128_ = false;
    uint32_t scratch_slot_offsets_[33] = {};

    CVPixelBufferPoolRef own_pool_ = nullptr;
    OSType own_pool_fmt_ = 0;
    uint32_t own_pool_w_ = 0;
    uint32_t own_pool_h_ = 0;

    std::shared_ptr<DpbFrameResource> dpb_[AV1_NUM_REF_FRAMES];

    bool allocBuf(uint32_t bytes, AccelBuf &out);
    void freeBuf(AccelBuf &b);
    bool bindIOSurfacePlane(IOSurfaceRef surf, uint32_t plane, uint32_t w, uint32_t h, uint8_t bpp, AccelBuf &out);
    CVPixelBufferRef acquirePixelBuffer(CVPixelBufferPoolRef vt_pool, OSType fmt, uint32_t w, uint32_t h);
    bool ensureScratchBuffers(const Av1SeqHeader &seq, const Av1FrameHeader &fh);
};

} // namespace xeav1
