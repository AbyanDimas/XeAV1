#include "avp_hw.h"
#include "av1_cdf.h"
#include "../ThirdParty/Intel/mhw_vdbox_avp_hwcmd_g12_X.h"

#include <IOKit/IOKitLib.h>
#include <CoreFoundation/CoreFoundation.h>
#include <algorithm>
#include <string.h>

extern "C" {
void *IOAccelDeviceCreateWithAPIProperty(io_service_t, const char *);
void IOAccelDeviceRelease(void *);
void *IOAccelSharedCreate(void *);
void IOAccelSharedRelease(void *);
void *IOAccelContextCreate(void *, uint32_t);
void IOAccelContextRelease(void *);
int IOAccelVideoContextGetSidebandBuffer(void *, void **, uint64_t *);
void *IOAccelVideoContextGetDataBufferResource(void *, uint32_t);
int IOAccelVideoContextSetDataBufferClassUsedBytes(void *, uint32_t, uint32_t);
int IOAccelVideoContextSubmitDataBuffers(void *, uint32_t, uint32_t *, uint32_t *);
int IOAccelVideoContextFinishFenceEvent(void *, uint32_t);
int IOAccelVideoContextGetFenceBuffer(void *, void **, void **, void **, uint64_t *);
int IOAccelDeviceTestEvent(void *, void *);
void *IOAccelResourceCreate(void *, void *, uint32_t);
void IOAccelResourceRelease(void *);
void *IOAccelResourceGetClientShared(void *, void **);
void *IOAccelResourceGetDataBytes(void *);
}

namespace xeav1 {

namespace {

static uint32_t alignUp(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

static uint32_t cat2Shorts(int32_t lo, int32_t hi) {
    return ((uint32_t)lo & 0xFFFFu) | (((uint32_t)hi << 16) & 0xFFFF0000u);
}

static int32_t relDist(const Av1SeqHeader &seq, int32_t a, int32_t b) {
    if (!seq.enable_order_hint || a < 0 || b < 0) return 0;
    int32_t bits = seq.order_hint_bits_minus_1 + 1;
    int32_t diff = a - b;
    int32_t m = 1 << (bits - 1);
    return (diff & (m - 1)) - (diff & m);
}

struct RelocBuilder {
    std::vector<uint32_t> ents;
    void add(uint32_t pos, uint32_t id, uint32_t delta, bool esc, uint32_t tipo = 0, uint32_t id2 = 0, bool plano = false) {
        if (!id) return;
        uint32_t e[5] = {
            1u | (tipo << 1) | ((esc ? 1u : 0u) << 4) | (pos << 5) | (plano ? 0x80000000u : 0u),
            (id & 0xFFFFu) | (id2 << 16),
            delta, 0, 0
        };
        ents.insert(ents.end(), e, e + 5);
    }
};

// Scratch slot ordering matching AVP_PIPE_BUF_ADDR_STATE DW indices and Intel GetAv1BufferSize
struct ScratchSlotSpec {
    uint16_t dw;
    uint16_t mocs_dw;
    uint8_t base_cl[2][2]; // [bd_idx][sb128]
    uint8_t ext_cl[2][2];
    uint8_t mode; // 0=line(tileWid), 1=tileLine(picW), 2=tileCol(picH), 3=corner(tiles), 4=metaLine(numCol), 5=lrY(numCol*7), 6=lrUV(numCol*5), 7=fixed1CL
};

static const ScratchSlotSpec kScratchSpecs[33] = {
    {62,  64,  {{2,4},{2,4}},     {{0,0},{0,0}},   0}, // bsdLineBuf
    {65,  67,  {{2,4},{2,4}},     {{0,0},{0,0}},   1}, // bsdTileLineBuf
    {68,  70,  {{2,4},{4,8}},     {{0,0},{0,0}},   0}, // intraPredLine
    {71,  73,  {{2,4},{4,8}},     {{0,0},{0,0}},   1}, // intraPredTileLine
    {74,  76,  {{4,8},{4,8}},     {{0,0},{0,0}},   0}, // spatialMvLineBuf
    {77,  79,  {{4,8},{4,8}},     {{0,0},{0,0}},   1}, // spatialMvTileLineBuf
    {80,  82,  {{1,1},{1,1}},     {{1,1},{1,1}},   2}, // lrMetaTileCol
    {83,  85,  {{7,7},{7,7}},     {{0,0},{0,0}},   5}, // lrTileLineY
    {86,  88,  {{5,5},{5,5}},     {{0,0},{0,0}},   6}, // lrTileLineU
    {89,  91,  {{5,5},{5,5}},     {{0,0},{0,0}},   6}, // lrTileLineV
    {92,  94,  {{9,17},{11,21}},  {{0,0},{0,0}},   0}, // deblockLineYBuf
    {95,  97,  {{3,4},{3,5}},     {{0,0},{0,0}},   0}, // deblockLineUBuf
    {98,  100, {{3,4},{3,5}},     {{0,0},{0,0}},   0}, // deblockLineVBuf
    {101, 103, {{9,17},{11,21}},  {{0,0},{0,0}},   1}, // deblockTileLineYBuf
    {104, 106, {{3,4},{3,5}},     {{0,0},{0,0}},   1}, // deblockTileLineVBuf
    {107, 109, {{3,4},{3,5}},     {{0,0},{0,0}},   1}, // deblockTileLineUBuf
    {110, 112, {{8,16},{10,20}},  {{0,0},{0,0}},   2}, // deblockTileColYBuf
    {113, 115, {{2,4},{3,5}},     {{0,0},{0,0}},   2}, // deblockTileColUBuf
    {116, 118, {{2,4},{3,5}},     {{0,0},{0,0}},   2}, // deblockTileColVBuf
    {119, 121, {{8,16},{10,20}},  {{1,1},{2,2}},   0}, // cdefLineBuf
    {128, 130, {{8,16},{10,20}},  {{1,1},{2,2}},   1}, // cdefTileLineBuf
    {137, 139, {{8,16},{10,20}},  {{1,1},{2,2}},   2}, // cdefTileColBuf
    {140, 142, {{1,1},{1,1}},     {{0,0},{0,0}},   4}, // cdefMetaTileLine
    {143, 145, {{1,1},{1,1}},     {{1,1},{1,1}},   2}, // cdefMetaTileCol
    {146, 148, {{1,1},{1,1}},     {{0,0},{0,0}},   3}, // cdefTopLeftCornerBuf
    {149, 151, {{22,44},{29,58}}, {{22,44},{29,58}}, 2}, // superResTileColYBuf
    {152, 154, {{8,16},{10,20}},  {{8,16},{10,20}},  2}, // superResTileColUBuf
    {155, 157, {{8,16},{10,20}},  {{8,16},{10,20}},  2}, // superResTileColVBuf
    {158, 160, {{9,17},{11,22}},  {{2,2},{2,2}},   2}, // lrTileColYBuf
    {161, 163, {{5,9},{6,12}},    {{1,1},{1,1}},   2}, // lrTileColUBuf
    {164, 166, {{5,9},{6,12}},    {{1,1},{1,1}},   2}, // lrTileColVBuf
    {176, 178, {{0,0},{0,0}},     {{0,0},{0,0}},   7}, // frameStatusErrBuf
    {179, 181, {{0,0},{0,0}},     {{0,0},{0,0}},   7}, // dbdStreamoutBuf
};

static uint32_t calcScratchSlotBytes(const ScratchSlotSpec &sp, uint32_t sb_w, uint32_t sb_h,
                                     uint32_t tile_wid_sb, uint32_t tile_cnt, uint32_t num_col,
                                     uint8_t bd_idx, uint8_t sb128) {
    uint32_t base = sp.base_cl[bd_idx][sb128];
    uint32_t ext = sp.ext_cl[bd_idx][sb128];
    uint32_t cl = 1;
    switch (sp.mode) {
    case 0: cl = tile_wid_sb * base + ext; break;
    case 1: cl = sb_w * base + ext; break;
    case 2: cl = sb_h * base + ext + 64; break; // +1 page (4096/64 = 64 CL) per GetAv1BufferSize
    case 3: cl = tile_cnt; break;
    case 4: cl = num_col; break;
    case 5: cl = num_col * 7u; break;
    case 6: cl = num_col * 5u; break;
    case 7: cl = 1; break;
    }
    uint32_t bytes = cl * 64u;
    return alignUp(std::max(bytes, 4096u), 4096u);
}

} // namespace

DpbFrameResource::~DpbFrameResource() {
    if (surfY.res) IOAccelResourceRelease(surfY.res);
    if (surfUV.res) IOAccelResourceRelease(surfUV.res);
    if (mvBuf.res) IOAccelResourceRelease(mvBuf.res);
    if (cdfBuf.res) IOAccelResourceRelease(cdfBuf.res);
    if (segIdBuf.res) IOAccelResourceRelease(segIdBuf.res);
    if (pb) CVPixelBufferRelease(pb);
}

AvpHwDecoder::~AvpHwDecoder() {
    teardown();
}

void AvpHwDecoder::freeBuf(AccelBuf &b) {
    if (b.res) IOAccelResourceRelease(b.res);
    b = {};
}

bool AvpHwDecoder::allocBuf(uint32_t bytes, AccelBuf &out) {
    out = {};
    uint32_t sz = alignUp(std::max(bytes, 4096u), 4096u);
    uint8_t desc[0xec0];
    memset(desc, 0, sizeof(desc));
    *(uint16_t *)(desc + 0x08) = (uint16_t)(sz <= 65535u ? sz : 4096u);
    *(uint32_t *)(desc + 0x0a) = 0x10001u;
    *(uint64_t *)(desc + 0x18) = sz;
    *(uint16_t *)(desc + 0x20) = 0x101u;
    desc[0x23] = 1;
    *(uint64_t *)(desc + 0x58) = sz;
    void *priv = nullptr;
    out.res = IOAccelResourceCreate(shared_, desc, sizeof(desc));
    if (!out.res) return false;
    out.cs = IOAccelResourceGetClientShared(out.res, &priv);
    if (!out.cs) { freeBuf(out); return false; }
    if (priv) *((uint8_t *)priv + 0x1c) = 1;
    out.id = *(uint32_t *)((uint8_t *)out.cs + 0x100);
    out.cpu = (uint8_t *)IOAccelResourceGetDataBytes(out.res);
    out.size = sz;
    if (out.cpu) memset(out.cpu, 0, sz);
    return out.id != 0;
}

bool AvpHwDecoder::bindIOSurfacePlane(IOSurfaceRef surf, uint32_t plane, uint32_t w, uint32_t h, uint8_t bpp, AccelBuf &out) {
    out = {};
    uint8_t desc[0xec0];
    memset(desc, 0, sizeof(desc));
    *(uint32_t *)(desc + 0x00) = 0x82u;
    *(uint16_t *)(desc + 0x08) = (uint16_t)w;
    *(uint16_t *)(desc + 0x0a) = (uint16_t)((h + (1u << plane) - 1u) >> plane);
    *(uint16_t *)(desc + 0x0c) = 1;
    *(uint16_t *)(desc + 0x20) = 0x101u;
    desc[0x23] = bpp;
    *(uint32_t *)(desc + 0x40) = IOSurfaceGetID(surf);
    *(uint32_t *)(desc + 0x44) = plane;
    *(uint32_t *)(desc + 0x4c) = 0xc0u;
    void *priv = nullptr;
    out.res = IOAccelResourceCreate(shared_, desc, sizeof(desc));
    if (!out.res) return false;
    out.cs = IOAccelResourceGetClientShared(out.res, &priv);
    if (!out.cs) { freeBuf(out); return false; }
    if (priv) *((uint8_t *)priv + 0x1c) = 1;
    out.id = *(uint32_t *)((uint8_t *)out.cs + 0x100);
    return out.id != 0;
}

bool AvpHwDecoder::init() {
    teardown();
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelAccelerator"));
    if (!svc) return false;
    dev_ = IOAccelDeviceCreateWithAPIProperty(svc, "GVA");
    if (!dev_) { IOObjectRelease(svc); return false; }
    shared_ = IOAccelSharedCreate(dev_);
    if (!shared_) { IOObjectRelease(svc); teardown(); return false; }
    ctx_ = IOAccelContextCreate(shared_, 0x101);
    IOObjectRelease(svc);
    if (!ctx_) { teardown(); return false; }

    if (IOAccelVideoContextGetSidebandBuffer(ctx_, &sb_base_, &sb_size_) != 0 || !sb_base_) {
        teardown(); return false;
    }
    if (IOAccelVideoContextGetFenceBuffer(ctx_, &f1_, &f2_, &f3_, &fsz_) != 0 || !f1_ || !f3_ || fsz_ < 128) {
        teardown(); return false;
    }
    max_fences_ = (uint32_t)(fsz_ >> 6);
    fence_idx_ = 0;

    // Initial handshake submit to materialize data buffer class 0
    uint32_t flags = 0, outErr = 0;
    if (IOAccelVideoContextSubmitDataBuffers(ctx_, 0, &flags, &outErr) != 0) {
        teardown(); return false;
    }

    for (int q = 0; q < 4; q++) {
        if (!allocBuf(XEAV1_CDF_TABLE_BYTES, cdf_default_[q])) { teardown(); return false; }
        xeav1_fill_default_cdf((uint16_t *)cdf_default_[q].cpu, (uint8_t)q);
    }
    if (!allocBuf(4096, st_buf_)) { teardown(); return false; }
    if (!allocBuf(256 * 1024, bs_buf_)) { teardown(); return false; }
    return true;
}

void AvpHwDecoder::teardown() {
    for (auto &slot : dpb_) slot.reset();
    if (own_pool_) { CVPixelBufferPoolRelease(own_pool_); own_pool_ = nullptr; }
    own_pool_fmt_ = 0; own_pool_w_ = 0; own_pool_h_ = 0;
    for (int q = 0; q < 4; q++) freeBuf(cdf_default_[q]);
    freeBuf(bs_buf_);
    freeBuf(st_buf_);
    freeBuf(scratch_buf_);
    scratch_sb_w_ = scratch_sb_h_ = scratch_tile_cols_ = scratch_tile_cnt_ = 0;

    if (ctx_) { IOAccelContextRelease(ctx_); ctx_ = nullptr; }
    if (shared_) { IOAccelSharedRelease(shared_); shared_ = nullptr; }
    if (dev_) { IOAccelDeviceRelease(dev_); dev_ = nullptr; }
    sb_base_ = nullptr; sb_size_ = 0;
    f1_ = f2_ = f3_ = nullptr; fsz_ = 0; max_fences_ = 0;
}

CVPixelBufferRef AvpHwDecoder::acquirePixelBuffer(CVPixelBufferPoolRef vt_pool, OSType fmt, uint32_t w, uint32_t h) {
    CVPixelBufferRef pb = nullptr;
    if (vt_pool && CVPixelBufferPoolCreatePixelBuffer(nullptr, vt_pool, &pb) == kCVReturnSuccess && pb) {
        if (CVPixelBufferGetPixelFormatType(pb) == fmt &&
            CVPixelBufferGetWidth(pb) == w &&
            CVPixelBufferGetHeight(pb) == h &&
            CVPixelBufferGetIOSurface(pb) != nullptr) {
            return pb;
        }
        CVPixelBufferRelease(pb);
        pb = nullptr;
    }
    if (own_pool_ && (own_pool_fmt_ != fmt || own_pool_w_ != w || own_pool_h_ != h)) {
        CVPixelBufferPoolRelease(own_pool_);
        own_pool_ = nullptr;
    }
    if (!own_pool_) {
        CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionaryRef empty = CFDictionaryCreate(nullptr, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        int32_t f32 = (int32_t)fmt, wi = (int32_t)w, hi = (int32_t)h, align = 128;
        CFNumberRef nf = CFNumberCreate(nullptr, kCFNumberSInt32Type, &f32);
        CFNumberRef nw = CFNumberCreate(nullptr, kCFNumberIntType, &wi);
        CFNumberRef nh = CFNumberCreate(nullptr, kCFNumberIntType, &hi);
        CFNumberRef na = CFNumberCreate(nullptr, kCFNumberSInt32Type, &align);
        CFDictionarySetValue(attrs, kCVPixelBufferPixelFormatTypeKey, nf);
        CFDictionarySetValue(attrs, kCVPixelBufferWidthKey, nw);
        CFDictionarySetValue(attrs, kCVPixelBufferHeightKey, nh);
        CFDictionarySetValue(attrs, kCVPixelBufferBytesPerRowAlignmentKey, na);
        CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, empty);
        CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);
        CVReturn r = CVPixelBufferPoolCreate(nullptr, nullptr, attrs, &own_pool_);
        CFRelease(na); CFRelease(nf); CFRelease(nw); CFRelease(nh); CFRelease(empty); CFRelease(attrs);
        if (r != kCVReturnSuccess || !own_pool_) return nullptr;
        own_pool_fmt_ = fmt; own_pool_w_ = w; own_pool_h_ = h;
    }
    if (CVPixelBufferPoolCreatePixelBuffer(nullptr, own_pool_, &pb) != kCVReturnSuccess) return nullptr;
    return pb;
}

bool AvpHwDecoder::ensureScratchBuffers(const Av1SeqHeader &seq, const Av1FrameHeader &fh) {
    uint32_t mib_log2 = seq.use_128x128_superblock ? 5u : 4u;
    uint32_t mi_cols = alignUp(fh.upscaled_width, 8u) >> 2;
    uint32_t mi_rows = alignUp(fh.frame_height, 8u) >> 2;
    mi_cols = alignUp(mi_cols, 1u << mib_log2);
    mi_rows = alignUp(mi_rows, 1u << mib_log2);
    uint32_t sb_w = std::max(1u, mi_cols >> mib_log2);
    uint32_t sb_h = std::max(1u, mi_rows >> mib_log2);
    uint32_t tile_cols = std::max<uint32_t>(1u, fh.tile_cols);
    uint32_t tile_cnt = std::max<uint32_t>(1u, (uint32_t)fh.tile_cols * fh.tile_rows);
    uint8_t bd = seq.bit_depth > 8 ? 1 : 0;
    bool sb128 = seq.use_128x128_superblock;

    if (scratch_buf_.res && sb_w <= scratch_sb_w_ && sb_h <= scratch_sb_h_ &&
        tile_cols <= scratch_tile_cols_ && tile_cnt <= scratch_tile_cnt_ &&
        bd <= scratch_depth_ && sb128 == scratch_sb128_) {
        return true;
    }
    scratch_sb_w_ = std::max(sb_w, scratch_sb_w_);
    scratch_sb_h_ = std::max(sb_h, scratch_sb_h_);
    scratch_tile_cols_ = std::max(tile_cols, scratch_tile_cols_);
    scratch_tile_cnt_ = std::max(tile_cnt, scratch_tile_cnt_);
    scratch_depth_ = std::max(bd, scratch_depth_);
    scratch_sb128_ = sb128;

    uint32_t max_tile_wid_sb = (4096u + ((1u << (mib_log2 + 2u)) - 1u)) >> (mib_log2 + 2u);
    uint32_t total = 0;
    for (int i = 0; i < 33; i++) {
        scratch_slot_offsets_[i] = total;
        total += calcScratchSlotBytes(kScratchSpecs[i], scratch_sb_w_, scratch_sb_h_,
                                      max_tile_wid_sb, scratch_tile_cnt_, scratch_tile_cols_,
                                      scratch_depth_, scratch_sb128_ ? 1 : 0);
    }
    freeBuf(scratch_buf_);
    return allocBuf(total, scratch_buf_);
}

bool AvpHwDecoder::decodeFrame(const Av1SeqHeader &seq, const Av1FrameHeader &fh,
                               const std::vector<Av1TileDesc> &tiles,
                               const uint8_t *sample_data, size_t sample_size,
                               CVPixelBufferPoolRef vt_pool, bool full_range,
                               CVPixelBufferRef *out_pb) {
    *out_pb = nullptr;
    if (!ctx_) return false;
    // Film grain synthesis is strictly post-decode display output (not stored in DPB,
    // not used in loop filter or inter prediction). Decode the clean base frame rather
    // than hard-failing YouTube AV1 streams that set film_grain_params_present.
    if (seq.seq_profile != 0 || seq.mono_chrome || !seq.subsampling_x || !seq.subsampling_y ||
        (seq.bit_depth != 8 && seq.bit_depth != 10)) {
        return false;
    }

    if (fh.show_existing_frame) {
        auto &slot = dpb_[fh.frame_to_show_map_idx];
        if (!slot || !slot->pb) return false;
        if (fh.refresh_frame_flags == 0xFFu) {
            for (int s = 0; s < AV1_NUM_REF_FRAMES; s++) dpb_[s] = slot;
        }
        *out_pb = CVPixelBufferRetain(slot->pb);
        return true;
    }

    if (tiles.empty() || !sample_data || !sample_size || sample_size > (256u * 1024u * 1024u)) return false;
    if (!fh.frame_width || !fh.frame_height || !fh.upscaled_width) return false;

    uint32_t out_w = fh.upscaled_width;
    uint32_t out_h = fh.frame_height;
    uint8_t bpp = (seq.bit_depth == 10) ? 2 : 1;
    OSType pixfmt = (seq.bit_depth == 10)
        ? (full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
        : (full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);

    if (!ensureScratchBuffers(seq, fh)) return false;

    uint32_t bs_needed = alignUp((uint32_t)sample_size + 64u, 4096u);
    if (bs_needed > bs_buf_.size) {
        freeBuf(bs_buf_);
        if (!allocBuf(bs_needed, bs_buf_)) return false;
    }
    if (!bs_buf_.cpu) return false;
    memcpy(bs_buf_.cpu, sample_data, sample_size);
    memset(bs_buf_.cpu + sample_size, 0, 64u);

    auto cur = std::make_shared<DpbFrameResource>();
    cur->shared = shared_;
    cur->width = out_w;
    cur->height = out_h;
    cur->mi_cols = alignUp(fh.frame_width, 8u) >> 2;
    cur->mi_rows = alignUp(fh.frame_height, 8u) >> 2;
    cur->bit_depth = seq.bit_depth;
    cur->order_hint = fh.order_hint;
    cur->frame_type = fh.frame_type;
    cur->seg_enabled = fh.seg_enabled;

    cur->pb = acquirePixelBuffer(vt_pool, pixfmt, out_w, out_h);
    if (!cur->pb) return false;
    IOSurfaceRef surf = CVPixelBufferGetIOSurface(cur->pb);
    if (!surf) return false;
    if (!bindIOSurfacePlane(surf, 0, out_w, out_h, bpp, cur->surfY) ||
        !bindIOSurfacePlane(surf, 1, out_w, out_h, bpp, cur->surfUV)) {
        return false;
    }

    uint32_t mib_log2 = seq.use_128x128_superblock ? 5u : 4u;
    uint32_t sb_cols = alignUp(cur->mi_cols, 1u << mib_log2) >> mib_log2;
    uint32_t sb_rows = alignUp(cur->mi_rows, 1u << mib_log2) >> mib_log2;
    uint32_t sb_total = std::max(1u, sb_cols * sb_rows);
    uint32_t mv_bytes = ((seq.use_128x128_superblock ? 16u : 4u) * sb_total) * 64u;
    uint32_t seg_bytes = ((seq.use_128x128_superblock ? 8u : 2u) * sb_total) * 64u;

    if (!allocBuf(mv_bytes, cur->mvBuf)) return false;
    if (!allocBuf(XEAV1_CDF_TABLE_BYTES, cur->cdfBuf)) return false;
    if (fh.seg_enabled && fh.seg_update_map && !allocBuf(seg_bytes, cur->segIdBuf)) return false;

    // Optional IntraBC decoded output buffer (requires multiple of 8 dimensions)
    CVPixelBufferRef intrabc_pb = nullptr;
    AccelBuf intrabcY, intrabcUV;
    if (fh.allow_intrabc) {
        uint32_t ibc_w = alignUp(out_w, 8u);
        uint32_t ibc_h = alignUp(out_h, 8u);
        intrabc_pb = acquirePixelBuffer(nullptr, pixfmt, ibc_w, ibc_h);
        if (!intrabc_pb) return false;
        IOSurfaceRef isurf = CVPixelBufferGetIOSurface(intrabc_pb);
        if (!isurf || !bindIOSurfacePlane(isurf, 0, ibc_w, ibc_h, bpp, intrabcY) ||
            !bindIOSurfacePlane(isurf, 1, ibc_w, ibc_h, bpp, intrabcUV)) {
            if (intrabcY.res) IOAccelResourceRelease(intrabcY.res);
            if (intrabcUV.res) IOAccelResourceRelease(intrabcUV.res);
            CVPixelBufferRelease(intrabc_pb);
            return false;
        }
    }

    void *dbRes = IOAccelVideoContextGetDataBufferResource(ctx_, 0);
    void *dbPriv = nullptr;
    void *dbCS = dbRes ? IOAccelResourceGetClientShared(dbRes, &dbPriv) : nullptr;
    uint32_t *db = dbRes ? (uint32_t *)IOAccelResourceGetDataBytes(dbRes) : nullptr;
    uint32_t dbId = dbCS ? *(uint32_t *)((uint8_t *)dbCS + 0x100) : 0;
    if (!db || !dbId) {
        if (intrabc_pb) {
            IOAccelResourceRelease(intrabcY.res);
            IOAccelResourceRelease(intrabcUV.res);
            CVPixelBufferRelease(intrabc_pb);
        }
        return false;
    }

    bool is_intra_only = (fh.frame_type == AV1_KEY_FRAME || fh.frame_type == AV1_INTRA_ONLY_FRAME);
    bool is_inter = !is_intra_only;

    // Reference order hints & MV projection metadata
    uint8_t ref_order_hints[AV1_REFS_PER_FRAME] = {};
    uint8_t saved_ref_oh[AV1_REFS_PER_FRAME][AV1_REFS_PER_FRAME] = {};
    uint8_t sign_bias[8] = {};
    uint8_t ref_frame_side[8] = {};
    uint8_t active_mfmv_mask[AV1_REFS_PER_FRAME] = {};
    int8_t skip_mode_frame[2] = {-1, -1};

    if (is_inter && seq.enable_order_hint) {
        for (int r = 0; r < AV1_REFS_PER_FRAME; r++) {
            auto &rslot = dpb_[fh.ref_dpb_slot[r]];
            if (rslot) {
                ref_order_hints[r] = rslot->order_hint;
                cur->ref_order_hints[r] = rslot->order_hint;
                for (int j = 0; j < AV1_REFS_PER_FRAME; j++) {
                    saved_ref_oh[r][j] = rslot->ref_order_hints[j];
                }
                int32_t d = relDist(seq, rslot->order_hint, fh.order_hint);
                sign_bias[r + 1] = (d <= 0) ? 0 : 1;
                if (d > 0 || rslot->order_hint == fh.order_hint) ref_frame_side[r + 1] = 1;
            }
        }
        // Motion field projection (exact Intel SetupMotionFieldProjection)
        auto try_mfproj = [&](int r_idx) -> bool {
            auto &rslot = dpb_[fh.ref_dpb_slot[r_idx]];
            if (!rslot || rslot->frame_type == AV1_KEY_FRAME || rslot->frame_type == AV1_INTRA_ONLY_FRAME ||
                rslot->mi_cols != cur->mi_cols || rslot->mi_rows != cur->mi_rows) {
                return false;
            }
            active_mfmv_mask[r_idx] = 1;
            return true;
        };
        int ref_stamp = 2; // av1MfmvStackSize - 1
        auto &last_slot = dpb_[fh.ref_dpb_slot[0]];
        if (last_slot) {
            if (last_slot->ref_order_hints[6] != ref_order_hints[3]) try_mfproj(0);
            ref_stamp--;
        }
        if (relDist(seq, ref_order_hints[4], fh.order_hint) > 0 && try_mfproj(4)) ref_stamp--;
        if (relDist(seq, ref_order_hints[5], fh.order_hint) > 0 && try_mfproj(5)) ref_stamp--;
        if (relDist(seq, ref_order_hints[6], fh.order_hint) > 0 && ref_stamp >= 0 && try_mfproj(6)) ref_stamp--;
        if (ref_stamp >= 0 && dpb_[fh.ref_dpb_slot[1]]) try_mfproj(1);

        // Skip mode frames (exact Intel SetupSkipModeFrames)
        if (fh.skip_mode_present) {
            int32_t fwd_oh = -1, bwd_oh = 0x7fffffff;
            int32_t r0 = -1, r1 = -1;
            for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                auto &rs = dpb_[fh.ref_dpb_slot[i]];
                if (!rs) continue;
                int32_t d = relDist(seq, rs->order_hint, fh.order_hint);
                if (d < 0 && (fwd_oh < 0 || relDist(seq, rs->order_hint, fwd_oh) > 0)) {
                    fwd_oh = rs->order_hint; r0 = i;
                } else if (d > 0 && (bwd_oh == 0x7fffffff || relDist(seq, rs->order_hint, bwd_oh) < 0)) {
                    bwd_oh = rs->order_hint; r1 = i;
                }
            }
            if (r0 >= 0 && r1 >= 0) {
                skip_mode_frame[0] = (int8_t)std::min(r0, r1);
                skip_mode_frame[1] = (int8_t)std::max(r0, r1);
            } else if (r0 >= 0) {
                int32_t sec_oh = -1;
                for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                    auto &rs = dpb_[fh.ref_dpb_slot[i]];
                    if (!rs) continue;
                    if (relDist(seq, rs->order_hint, fwd_oh) < 0 && (sec_oh < 0 || relDist(seq, rs->order_hint, sec_oh) > 0)) {
                        sec_oh = rs->order_hint; r1 = i;
                    }
                }
                if (r1 >= 0) {
                    skip_mode_frame[0] = (int8_t)std::min(r0, r1);
                    skip_mode_frame[1] = (int8_t)std::max(r0, r1);
                }
            }
        }
    }

        // Precompute Super-Res step & X0 per tile column
        int32_t luma_xstep = 0, chroma_xstep = 0;
        int32_t luma_x0[AV1_MAX_TILE_COLS] = {}, chroma_x0[AV1_MAX_TILE_COLS] = {};
        if (fh.use_superres) {
            auto calc_sr = [&](bool is_chroma, int32_t &xstep_out, int32_t *x0_out) {
                int32_t ss_x = (is_chroma && seq.subsampling_x) ? 1 : 0;
                int32_t ds_w = ((int32_t)fh.frame_width + (1 << ss_x >> 1)) >> ss_x;
                int32_t us_w = ((int32_t)fh.upscaled_width + (1 << ss_x >> 1)) >> ss_x;
                int32_t xstep = ((ds_w << 14) + us_w / 2) / us_w;
                xstep_out = xstep;
                int32_t err = us_w * xstep - (ds_w << 14);
                int32_t x0 = (-((us_w - ds_w) << 13) + us_w / 2) / us_w + (1 << 7) - err / 2;
                x0 = (int32_t)((uint32_t)x0 & ((1u << 14) - 1u));
                for (uint16_t col = 0; col < fh.tile_cols; col++) {
                    x0_out[col] = x0;
                    int32_t end_sb = (col < fh.tile_cols - 1) ? fh.tile_col_start_sb[col + 1]
                                     : (fh.tile_col_start_sb[col] + fh.width_in_sbs_minus_1[col] + 1);
                    int32_t mi_end = std::min(end_sb << (int32_t)mib_log2, (int32_t)fh.mi_cols);
                    int32_t ds_x1 = mi_end << (2 - ss_x);
                    int32_t ds_x0 = (int32_t)fh.tile_col_start_sb[col] << mib_log2 << (2 - ss_x);
                    int32_t src_w = ds_x1 - ds_x0;
                    int32_t us_x0 = (ds_x0 * fh.superres_scale_denominator) / 8;
                    int32_t us_x1 = (col == fh.tile_cols - 1) ? us_w : ((ds_x1 * fh.superres_scale_denominator) / 8);
                    x0 += ((us_x1 - us_x0) * xstep) - (src_w << 14);
                }
            };
            calc_sr(false, luma_xstep, luma_x0);
            calc_sr(true, chroma_xstep, chroma_x0);
        }

    // Gen12 AVP HW processes 1 tile per batch submission; frame/pic state is re-emitted per tile.
    bool all_ok = true;
    for (size_t t = 0; t < tiles.size(); t++) {
        const auto &td = tiles[t];
        uint32_t n = 0;
        RelocBuilder relocs;
        auto pushCmd = [&](const void *c, size_t sz) -> uint32_t {
            uint32_t b = n;
            memcpy(db + n, c, sz);
            n += (uint32_t)(sz / 4);
            return b;
        };

        // 1. Prolog
        db[n++] = 0x0e800000; db[n++] = 0x03000100; // MI_FORCE_WAKEUP (HevcPowerWell=1)
        db[n++] = 0x13000082; db[n++] = 0; db[n++] = 0; db[n++] = 0;
        db[n++] = 0x718a0001; db[n++] = 1; db[n++] = 0; // VD_CONTROL_STATE init (avp=1)
        db[n++] = 0x68000100; // MFX_WAIT

        // 2. AVP_PIPE_MODE_SELECT
    {
        mhw_vdbox_avp_g12_X::AVP_PIPE_MODE_SELECT_CMD cmd;
        cmd.DW1.CodecSelect = cmd.CODEC_SELECT_DECODE;
        cmd.DW1.CodecStandardSelect = 2; // AV1
        pushCmd(&cmd, sizeof(cmd));
    }

    // 3. AVP_SURFACE_STATE (dst reconPic + 8 ref surfaces if inter + intrabc if enabled)
    uint32_t surf_fmt = (seq.bit_depth == 10)
        ? mhw_vdbox_avp_g12_X::AVP_SURFACE_STATE_CMD::SURFACE_FORMAT_P010
        : mhw_vdbox_avp_g12_X::AVP_SURFACE_STATE_CMD::SURFACE_FORMAT_PLANAR4208;

    auto emitSurfaceState = [&](uint32_t sid, uint32_t idY, uint32_t idUV) {
        mhw_vdbox_avp_g12_X::AVP_SURFACE_STATE_CMD cmd;
        cmd.DW1.SurfaceId = sid;
        cmd.DW2.SurfaceFormat = surf_fmt;
        uint32_t base = pushCmd(&cmd, sizeof(cmd));
        relocs.add(base + 1, idY, cmd.DW1.Value, true, 1, idUV, true);
        relocs.add(base + 2, idY, cmd.DW2.Value, true, 2, idUV, true);
    };

    emitSurfaceState(0, cur->surfY.id, cur->surfUV.id);

    std::shared_ptr<DpbFrameResource> valid_ref;
    if (is_inter) {
        for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
            if (dpb_[fh.ref_dpb_slot[i]]) { valid_ref = dpb_[fh.ref_dpb_slot[i]]; break; }
        }
        if (!valid_ref) valid_ref = cur;

        // 8 references: slot 0 = intra frame (current dest), slots 1..7 = LAST..ALTREF -> SurfaceId 6..13
        emitSurfaceState(6, cur->surfY.id, cur->surfUV.id);
        for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
            auto &rslot = dpb_[fh.ref_dpb_slot[i]] ? dpb_[fh.ref_dpb_slot[i]] : valid_ref;
            emitSurfaceState((uint32_t)(7 + i), rslot->surfY.id, rslot->surfUV.id);
        }
    }

    if (fh.allow_intrabc) {
        emitSurfaceState(14, intrabcY.id, intrabcUV.id);
    }

    const uint32_t MOCS = 0x1a;
    bool seg_stream_in = false;

    // 4. AVP_PIPE_BUF_ADDR_STATE
    {
        mhw_vdbox_avp_g12_X::AVP_PIPE_BUF_ADDR_STATE_CMD cmd;
        uint32_t *raw = (uint32_t *)&cmd;
        cmd.ReferenceFrameBufferBaseAddressAttributes.DW0.Value = MOCS;
        cmd.DecodedOutputFrameBufferAddressAttributes.DW0.Value = MOCS;
        if (fh.allow_intrabc) cmd.IntrabcDecodedOutputFrameBufferAddressAttributes.DW0.Value = MOCS;
        cmd.CdfTablesInitializationBufferAddressAttributes.DW0.Value = MOCS;
        cmd.CdfTablesBackwardAdaptationBufferAddressAttributes.DW0.Value = MOCS;
        if (fh.seg_enabled) {
            cmd.Av1SegmentIdReadBufferAddressAttributes.DW0.Value = MOCS;
            cmd.Av1SegmentIdWriteBufferAddressAttributes.DW0.Value = MOCS;
        }
        cmd.CollocatedMotionVectorTemporalBufferBaseAddressAttributes.DW0.Value = MOCS;
        cmd.CurrentFrameMotionVectorWriteBufferAddressAttributes.DW0.Value = MOCS;
        for (int i = 0; i < 33; i++) raw[kScratchSpecs[i].mocs_dw] = MOCS;

        uint32_t base = pushCmd(&cmd, sizeof(cmd));

        if (is_inter) {
            relocs.add(base + 1, cur->surfY.id, 0, false, 0, cur->surfUV.id, true);
            relocs.add(base + 39, cur->mvBuf.id, 0, true);
            for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                auto &rslot = dpb_[fh.ref_dpb_slot[i]] ? dpb_[fh.ref_dpb_slot[i]] : valid_ref;
                relocs.add(base + 3 + i * 2, rslot->surfY.id, 0, false, 0, rslot->surfUV.id, true);
                relocs.add(base + 41 + i * 2, rslot->mvBuf.id, 0, true);
            }
        }

        relocs.add(base + 18, cur->surfY.id, 0, true, 0, cur->surfUV.id, true);
        if (fh.allow_intrabc) {
            relocs.add(base + 24, intrabcY.id, 0, true, 0, intrabcUV.id, true);
        }

        // CDF initialization & backward adaptation buffers
        uint8_t q_ctx = (fh.base_q_idx <= 20) ? 0 : (fh.base_q_idx <= 60 ? 1 : (fh.base_q_idx <= 120 ? 2 : 3));
        uint32_t cdf_init_id = cdf_default_[q_ctx].id;
        std::shared_ptr<DpbFrameResource> cdf_init_owner;
        if (!is_intra_only && fh.primary_ref_slot < AV1_NUM_REF_FRAMES && dpb_[fh.primary_ref_slot]) {
            auto &pslot = dpb_[fh.primary_ref_slot];
            if (pslot->activeCdfId) {
                cdf_init_id = pslot->activeCdfId;
                cdf_init_owner = pslot->cdfOwner ? pslot->cdfOwner : pslot;
            } else if (pslot->cdfBuf.id) {
                cdf_init_id = pslot->cdfBuf.id;
                cdf_init_owner = pslot;
            }
        }
        cur->activeCdfId = fh.disable_frame_end_update_cdf ? cdf_init_id : cur->cdfBuf.id;
        cur->cdfOwner = fh.disable_frame_end_update_cdf ? cdf_init_owner : nullptr;
        relocs.add(base + 27, cdf_init_id, 0, false);
        relocs.add(base + 30, cur->cdfBuf.id, 0, true);

        uint32_t seg_read_id = 0;
        std::shared_ptr<DpbFrameResource> seg_read_owner;
        if (fh.seg_enabled && (fh.seg_temporal_update || !fh.seg_update_map) &&
            fh.primary_ref_slot < AV1_NUM_REF_FRAMES) {
            auto &pslot = dpb_[fh.primary_ref_slot];
            if (pslot && pslot->activeSegId &&
                pslot->activeSegMiCols == cur->mi_cols && pslot->activeSegMiRows == cur->mi_rows) {
                seg_read_id = pslot->activeSegId;
                seg_read_owner = pslot->segOwner ? pslot->segOwner : pslot;
                relocs.add(base + 33, seg_read_id, 0, true);
                seg_stream_in = true;
            }
        }
        if (fh.seg_enabled && fh.seg_update_map && cur->segIdBuf.id) {
            relocs.add(base + 36, cur->segIdBuf.id, 0, true);
            cur->activeSegId = cur->segIdBuf.id;
            cur->activeSegMiCols = cur->mi_cols;
            cur->activeSegMiRows = cur->mi_rows;
            cur->segOwner = nullptr;
        } else if (fh.seg_enabled && seg_read_id) {
            cur->activeSegId = seg_read_id;
            cur->activeSegMiCols = cur->mi_cols;
            cur->activeSegMiRows = cur->mi_rows;
            cur->segOwner = seg_read_owner;
        }
        relocs.add(base + 56, cur->mvBuf.id, 0, true);

        for (int i = 0; i < 33; i++) {
            relocs.add(base + kScratchSpecs[i].dw, scratch_buf_.id, scratch_slot_offsets_[i], true);
        }
        }

        // 5. AVP_IND_OBJ_BASE_ADDR_STATE
        {
            mhw_vdbox_avp_g12_X::AVP_IND_OBJ_BASE_ADDR_STATE_CMD icmd;
            icmd.AvpIndirectBitstreamObjectMemoryAddressAttributes.DW0.Value = MOCS;
            uint32_t ibase = pushCmd(&icmd, sizeof(icmd));
            relocs.add(ibase + 1, bs_buf_.id, 0, false);
            relocs.add(ibase + 4, bs_buf_.id, (uint32_t)bs_buf_.size, false);
        }

        // 6. AVP_PIC_STATE
        {
            mhw_vdbox_avp_g12_X::AVP_PIC_STATE_CMD pcmd;
            pcmd.DW1.FrameWidthInPixelMinus1 = fh.frame_width - 1u;
            pcmd.DW1.FrameHeightInPixelMinus1 = fh.frame_height - 1u;

            pcmd.DW2.SequenceChromaSubsamplingFormat = 1; // 4:2:0
            pcmd.DW2.SequencePixelBitDepthIdc = (seq.bit_depth == 10) ? 1 : 0;
            pcmd.DW2.SequenceSuperblockSizeUsed = seq.use_128x128_superblock ? 1 : 0;
            pcmd.DW2.SequenceEnableOrderHintFlag = seq.enable_order_hint ? 1 : 0;
            pcmd.DW2.SequenceOrderHintBitsMinus1 = seq.enable_order_hint ? seq.order_hint_bits_minus_1 : 0;
            pcmd.DW2.SequenceEnableFilterIntraFlag = seq.enable_filter_intra ? 1 : 0;
            pcmd.DW2.SequenceEnableIntraEdgeFilterFlag = seq.enable_intra_edge_filter ? 1 : 0;
            pcmd.DW2.SequenceEnableDualFilterFlag = seq.enable_dual_filter ? 1 : 0;
            pcmd.DW2.SequenceEnableInterIntraCompoundFlag = seq.enable_interintra_compound ? 1 : 0;
            pcmd.DW2.SequenceEnableMaskedCompoundFlag = seq.enable_masked_compound ? 1 : 0;
            pcmd.DW2.SequenceEnableJointCompoundFlag = seq.enable_jnt_comp ? 1 : 0;

            pcmd.DW3.AllowScreenContentToolsFlag = fh.allow_screen_content_tools ? 1 : 0;
            pcmd.DW3.ForceIntegerMvFlag = fh.force_integer_mv ? 1 : 0;
            pcmd.DW3.AllowWarpedMotionFlag = fh.allow_warped_motion ? 1 : 0;
            pcmd.DW3.UseCdefFilterFlag = !(fh.coded_lossless || fh.allow_intrabc || !seq.enable_cdef);
            pcmd.DW3.UseSuperResFlag = fh.use_superres ? 1 : 0;
            pcmd.DW3.FrameLevelLoopRestorationFilterEnableFlag =
                (fh.lr_type[0] != 0 || fh.lr_type[1] != 0 || fh.lr_type[2] != 0) ? 1 : 0;
            pcmd.DW3.LargeScaleTileEnableFlag = 0;
            pcmd.DW3.FrameType = fh.frame_type;
            pcmd.DW3.IntraonlyFlag = is_intra_only ? 1 : 0;
            pcmd.DW3.ErrorResilientModeFlag = fh.error_resilient_mode ? 1 : 0;
            pcmd.DW3.AllowIntrabcFlag = fh.allow_intrabc ? 1 : 0;
            pcmd.DW3.PrimaryReferenceFrameIdx = fh.primary_ref_frame;

            pcmd.DW4.SegmentationEnableFlag = fh.seg_enabled ? 1 : 0;
            pcmd.DW4.SegmentationUpdateMapFlag = fh.seg_update_map ? 1 : 0;
            pcmd.DW4.SegmentationTemporalUpdateFlag = is_intra_only ? 0 : (fh.seg_temporal_update ? 1 : 0);
            pcmd.DW4.PreSkipSegmentIdFlag = fh.seg_pre_skip ? 1 : 0;
            pcmd.DW4.LastActiveSegmentId = fh.seg_last_active_id;
            pcmd.DW4.DeltaQPresentFlag = fh.delta_q_present ? 1 : 0;
            pcmd.DW4.DeltaQRes = fh.delta_q_res;
            pcmd.DW4.FrameCodedLosslessMode = fh.all_lossless ? 1 : 0;
            pcmd.DW4.SegmentIdBufferStreamInEnableFlag = seg_stream_in ? 1 : 0;
            pcmd.DW4.SegmentIdBufferStreamOutEnableFlag = (fh.seg_enabled && fh.seg_update_map) ? 1 : 0;
            pcmd.DW4.SegmentMapIsZeroFlag =
                (fh.seg_enabled && (fh.seg_temporal_update || !fh.seg_update_map) && !seg_stream_in) ? 1 : 0;
            pcmd.DW4.BaseQindex = fh.base_q_idx;
            pcmd.DW4.YDcDeltaQ = fh.y_dc_delta_q;

            pcmd.DW5.UDcDeltaQ = fh.u_dc_delta_q;
            pcmd.DW5.UAcDeltaQ = fh.u_ac_delta_q;
            pcmd.DW5.VDcDeltaQ = fh.v_dc_delta_q;
            pcmd.DW5.VAcDeltaQ = fh.v_ac_delta_q;

            pcmd.DW6.AllowHighPrecisionMv = fh.allow_high_precision_mv ? 1 : 0;
            pcmd.DW6.FrameLevelReferenceModeSelect = fh.reference_select ? 1 : 0;
            pcmd.DW6.McompFilterType = fh.interp_filter;
            pcmd.DW6.MotionModeSwitchableFlag = fh.is_motion_mode_switchable ? 1 : 0;
            pcmd.DW6.UseReferenceFrameMvSetFlag = fh.use_ref_frame_mvs ? 1 : 0;
            pcmd.DW6.ReferenceFrameSignBiasI0To7 =
                (sign_bias[1] << 1) | (sign_bias[2] << 2) | (sign_bias[3] << 3) |
                (sign_bias[4] << 4) | (sign_bias[5] << 5) | (sign_bias[6] << 6) | (sign_bias[7] << 7);
            pcmd.DW6.CurrentFrameOrderHint = fh.order_hint;

            pcmd.DW7.ReducedTxSetUsed = fh.reduced_tx_set ? 1 : 0;
            pcmd.DW7.FrameTransformMode = fh.tx_mode;
            pcmd.DW7.SkipModePresentFlag = fh.skip_mode_present ? 1 : 0;
            pcmd.DW7.SkipModeFrame0 = (uint32_t)(skip_mode_frame[0] + 1) & 7u;
            pcmd.DW7.SkipModeFrame1 = (uint32_t)(skip_mode_frame[1] + 1) & 7u;
            pcmd.DW7.RefFrameSide =
                (ref_frame_side[0]) | (ref_frame_side[1] << 1) | (ref_frame_side[2] << 2) |
                (ref_frame_side[3] << 3) | (ref_frame_side[4] << 4) | (ref_frame_side[5] << 5) |
                (ref_frame_side[6] << 6) | (ref_frame_side[7] << 7);

            pcmd.DW8.GlobalMotionType1 = fh.wm[0].wmtype;
            pcmd.DW8.GlobalMotionType2 = fh.wm[1].wmtype;
            pcmd.DW8.GlobalMotionType3 = fh.wm[2].wmtype;
            pcmd.DW8.GlobalMotionType4 = fh.wm[3].wmtype;
            pcmd.DW8.GlobalMotionType5 = fh.wm[4].wmtype;
            pcmd.DW8.GlobalMotionType6 = fh.wm[5].wmtype;
            pcmd.DW8.GlobalMotionType7 = fh.wm[6].wmtype;
            pcmd.DW8.FrameLevelGlobalMotionInvalidFlags =
                ((uint32_t)fh.wm[0].invalid << 1) | ((uint32_t)fh.wm[1].invalid << 2) |
                ((uint32_t)fh.wm[2].invalid << 3) | ((uint32_t)fh.wm[3].invalid << 4) |
                ((uint32_t)fh.wm[4].invalid << 5) | ((uint32_t)fh.wm[5].invalid << 6) |
                ((uint32_t)fh.wm[6].invalid << 7);

            for (int r = 0; r < AV1_REFS_PER_FRAME; r++) {
                int32_t m[6];
                memcpy(m, fh.wm[r].wmmat, sizeof(m));
                uint8_t t = fh.wm[r].wmtype;
                if (t >= 2) {
                    m[2] = (m[2] - (1 << 16)) >> 1;
                    m[3] >>= 1;
                }
                if (t == 3) {
                    m[4] >>= 1;
                    m[5] = (m[5] - (1 << 16)) >> 1;
                } else {
                    m[4] = -m[3];
                    m[5] = m[2];
                }
                if (t >= 1) {
                    int shift = (t == 1) ? (13 + (fh.allow_high_precision_mv ? 0 : 1)) : 10;
                    m[0] >>= shift;
                    m[1] >>= shift;
                }
                pcmd.WarpParametersArrayReference1To7Projectioncoeff0To5[r * 3 + 0] = cat2Shorts(m[0], m[1]);
                pcmd.WarpParametersArrayReference1To7Projectioncoeff0To5[r * 3 + 1] = cat2Shorts(m[2], m[3]);
                pcmd.WarpParametersArrayReference1To7Projectioncoeff0To5[r * 3 + 2] = cat2Shorts(m[4], m[5]);
            }

            pcmd.DW30.ReferenceFrameIdx1 = 1;
            pcmd.DW30.ReferenceFrameIdx2 = 2;
            pcmd.DW30.ReferenceFrameIdx3 = 3;
            pcmd.DW30.ReferenceFrameIdx4 = 4;
            pcmd.DW30.ReferenceFrameIdx5 = 5;
            pcmd.DW30.ReferenceFrameIdx6 = 6;
            pcmd.DW30.ReferenceFrameIdx7 = 7;

            if (is_inter) {
                const uint32_t scaling_factor = (1u << 14); // 16384 per AddAvpDecodePicStateCmd
                pcmd.DW31.Value = cat2Shorts((int32_t)(fh.frame_width - 1u), (int32_t)(fh.frame_height - 1u));
                pcmd.DW39.Value = cat2Shorts((int32_t)scaling_factor, (int32_t)scaling_factor);
                uint32_t *res_dw = &pcmd.DW32.Value;
                uint32_t *scl_dw = &pcmd.DW40.Value;
                for (int i = 0; i < AV1_REFS_PER_FRAME; i++) {
                    auto &rslot = dpb_[fh.ref_dpb_slot[i]] ? dpb_[fh.ref_dpb_slot[i]] : valid_ref;
                    uint32_t rw = rslot->width ? rslot->width : fh.frame_width;
                    uint32_t rh = rslot->height ? rslot->height : fh.frame_height;
                    uint32_t h_sf = (rw * scaling_factor + (fh.frame_width >> 1)) / fh.frame_width;
                    uint32_t v_sf = (rh * scaling_factor + (fh.frame_height >> 1)) / fh.frame_height;
                    if (h_sf < (1u << 10) || h_sf > (1u << 15) || v_sf < (1u << 10) || v_sf > (1u << 15)) {
                        if (intrabc_pb) {
                            IOAccelResourceRelease(intrabcY.res);
                            IOAccelResourceRelease(intrabcUV.res);
                            CVPixelBufferRelease(intrabc_pb);
                        }
                        return false;
                    }
                    res_dw[i] = cat2Shorts((int32_t)(rw - 1u), (int32_t)(rh - 1u));
                    scl_dw[i] = cat2Shorts((int32_t)v_sf, (int32_t)h_sf);
                }
            }

            pcmd.DW47.ReferenceFrameOrderHint0ForIntraFrame = fh.order_hint;
            pcmd.DW47.ReferenceFrameOrderHint1ForLastFrame = ref_order_hints[0];
            pcmd.DW47.ReferenceFrameOrderHint2ForLast2Frame = ref_order_hints[1];
            pcmd.DW47.ReferenceFrameOrderHint3ForLast3Frame = ref_order_hints[2];
            pcmd.DW48.ReferenceFrameOrderHint4ForGoldenFrame = ref_order_hints[3];
            pcmd.DW48.ReferenceFrameOrderHint5ForBwdrefFrame = ref_order_hints[4];
            pcmd.DW48.ReferenceFrameOrderHint6ForAltref2Frame = ref_order_hints[5];
            pcmd.DW48.ReferenceFrameOrderHint7ForAltrefFrame = ref_order_hints[6];
            pushCmd(&pcmd, sizeof(pcmd));
        }

        // 7. AVP_INTER_PRED_STATE
        {
            mhw_vdbox_avp_g12_X::AVP_INTER_PRED_STATE_CMD icmd;
            if (is_inter && seq.enable_order_hint) {
                icmd.DW1.SavedOrderHintsForAllReferences00 = saved_ref_oh[0][0];
                icmd.DW1.SavedOrderHintsForAllReferences01 = saved_ref_oh[0][1];
                icmd.DW1.SavedOrderHintsForAllReferences02 = saved_ref_oh[0][2];
                icmd.DW1.SavedOrderHintsForAllReferences03 = saved_ref_oh[0][3];
                icmd.DW2.SavedOrderHintsForAllReferences04 = saved_ref_oh[0][4];
                icmd.DW2.SavedOrderHintsForAllReferences05 = saved_ref_oh[0][5];
                icmd.DW2.SavedOrderHintsForAllReferences06 = saved_ref_oh[0][6];
                icmd.DW2.ActiveReferenceBitmaskForMotionFieldProjection =
                    (active_mfmv_mask[0]) | (active_mfmv_mask[1] << 1) | (active_mfmv_mask[2] << 2) |
                    (active_mfmv_mask[3] << 3) | (active_mfmv_mask[4] << 4) | (active_mfmv_mask[5] << 5) |
                    (active_mfmv_mask[6] << 6);

                icmd.DW3.SavedOrderHintsForAllReferences10 = saved_ref_oh[1][0];
                icmd.DW3.SavedOrderHintsForAllReferences11 = saved_ref_oh[1][1];
                icmd.DW3.SavedOrderHintsForAllReferences12 = saved_ref_oh[1][2];
                icmd.DW3.SavedOrderHintsForAllReferences13 = saved_ref_oh[1][3];
                icmd.DW4.SavedOrderHintsForAllReferences14 = saved_ref_oh[1][4];
                icmd.DW4.SavedOrderHintsForAllReferences15 = saved_ref_oh[1][5];
                icmd.DW4.SavedOrderHintsForAllReferences16 = saved_ref_oh[1][6];

                icmd.DW5.SavedOrderHintsForAllReferences20 = saved_ref_oh[2][0];
                icmd.DW5.SavedOrderHintsForAllReferences21 = saved_ref_oh[2][1];
                icmd.DW5.SavedOrderHintsForAllReferences22 = saved_ref_oh[2][2];
                icmd.DW5.SavedOrderHintsForAllReferences23 = saved_ref_oh[2][3];
                icmd.DW6.SavedOrderHintsForAllReferences24 = saved_ref_oh[2][4];
                icmd.DW6.SavedOrderHintsForAllReferences25 = saved_ref_oh[2][5];
                icmd.DW6.SavedOrderHintsForAllReferences26 = saved_ref_oh[2][6];

                icmd.DW7.SavedOrderHintsForAllReferences30 = saved_ref_oh[3][0];
                icmd.DW7.SavedOrderHintsForAllReferences31 = saved_ref_oh[3][1];
                icmd.DW7.SavedOrderHintsForAllReferences32 = saved_ref_oh[3][2];
                icmd.DW7.SavedOrderHintsForAllReferences33 = saved_ref_oh[3][3];
                icmd.DW8.SavedOrderHintsForAllReferences34 = saved_ref_oh[3][4];
                icmd.DW8.SavedOrderHintsForAllReferences35 = saved_ref_oh[3][5];
                icmd.DW8.SavedOrderHintsForAllReferences36 = saved_ref_oh[3][6];

                icmd.DW9.SavedOrderHintsForAllReferences40 = saved_ref_oh[4][0];
                icmd.DW9.SavedOrderHintsForAllReferences41 = saved_ref_oh[4][1];
                icmd.DW9.SavedOrderHintsForAllReferences42 = saved_ref_oh[4][2];
                icmd.DW9.SavedOrderHintsForAllReferences43 = saved_ref_oh[4][3];
                icmd.DW10.SavedOrderHintsForAllReferences44 = saved_ref_oh[4][4];
                icmd.DW10.SavedOrderHintsForAllReferences45 = saved_ref_oh[4][5];
                icmd.DW10.SavedOrderHintsForAllReferences46 = saved_ref_oh[4][6];

                icmd.DW11.SavedOrderHintsForAllReferences50 = saved_ref_oh[5][0];
                icmd.DW11.SavedOrderHintsForAllReferences51 = saved_ref_oh[5][1];
                icmd.DW11.SavedOrderHintsForAllReferences52 = saved_ref_oh[5][2];
                icmd.DW11.SavedOrderHintsForAllReferences53 = saved_ref_oh[5][3];
                icmd.DW12.SavedOrderHintsForAllReferences54 = saved_ref_oh[5][4];
                icmd.DW12.SavedOrderHintsForAllReferences55 = saved_ref_oh[5][5];
                icmd.DW12.SavedOrderHintsForAllReferences56 = saved_ref_oh[5][6];

                icmd.DW13.SavedOrderHintsForAllReferences60 = saved_ref_oh[6][0];
                icmd.DW13.SavedOrderHintsForAllReferences61 = saved_ref_oh[6][1];
                icmd.DW13.SavedOrderHintsForAllReferences62 = saved_ref_oh[6][2];
                icmd.DW13.SavedOrderHintsForAllReferences63 = saved_ref_oh[6][3];
                icmd.DW14.SavedOrderHintsForAllReferences64 = saved_ref_oh[6][4];
                icmd.DW14.SavedOrderHintsForAllReferences65 = saved_ref_oh[6][5];
                icmd.DW14.SavedOrderHintsForAllReferences66 = saved_ref_oh[6][6];
            }
            pushCmd(&icmd, sizeof(icmd));
        }

        // 8. AVP_SEGMENT_STATE
        for (uint8_t seg = 0; seg < AV1_MAX_SEGMENTS; seg++) {
            mhw_vdbox_avp_g12_X::AVP_SEGMENT_STATE_CMD scmd;
            scmd.DW1.SegmentId = seg;
            scmd.DW2.SegmentFeatureMask = fh.seg_feature_mask[seg];
            scmd.DW2.SegmentDeltaQindex = fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_Q];
            scmd.DW2.SegmentBlockSkipFlag = fh.seg_feature_data[seg][AV1_SEG_LVL_SKIP];
            scmd.DW2.SegmentBlockGlobalmvFlag = fh.seg_feature_data[seg][AV1_SEG_LVL_GLOBALMV];
            scmd.DW2.SegmentLosslessFlag = fh.seg_lossless[seg] ? 1 : 0;
            uint8_t qm_y = (fh.seg_lossless[seg] || !fh.using_qmatrix) ? 15u : fh.qm_y;
            uint8_t qm_u = (fh.seg_lossless[seg] || !fh.using_qmatrix) ? 15u : fh.qm_u;
            uint8_t qm_v = (fh.seg_lossless[seg] || !fh.using_qmatrix) ? 15u : fh.qm_v;
            scmd.DW2.SegmentLumaYQmLevel = qm_y;
            scmd.DW2.SegmentChromaUQmLevel = qm_u;
            scmd.DW2.SegmentChromaVQmLevel = qm_v;
            scmd.DW3.SegmentDeltaLoopFilterLevelLumaVertical = fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_LF_Y_V];
            scmd.DW3.SegmentDeltaLoopFilterLevelLumaHorizontal = fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_LF_Y_H];
            scmd.DW3.SegmentDeltaLoopFilterLevelChromaU = fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_LF_U];
            scmd.DW3.SegmentDeltaLoopFilterLevelChromaV = fh.seg_feature_data[seg][AV1_SEG_LVL_ALT_LF_V];
            scmd.DW3.SegmentReferenceFrame = fh.seg_feature_data[seg][AV1_SEG_LVL_REF_FRAME];
            pushCmd(&scmd, sizeof(scmd));
            if (!fh.seg_enabled) break;
        }

        // 9..11. Tile `t`
        {
            mhw_vdbox_avp_g12_X::AVP_INLOOP_FILTER_STATE_CMD lf;
                lf.DW1.LumaYDeblockerFilterLevelVertical = fh.filter_level[0];
                lf.DW1.LumaYDeblockerFilterLevelHorizontal = fh.filter_level[1];
                lf.DW1.ChromaUDeblockerFilterLevel = fh.filter_level_u;
                lf.DW1.ChromaVDeblockerFilterLevel = fh.filter_level_v;
                lf.DW1.DeblockerFilterSharpnessLevel = fh.sharpness_level;
                lf.DW1.DeblockerFilterModeRefDeltaEnableFlag = fh.mode_ref_delta_enabled ? 1 : 0;
                lf.DW1.DeblockerDeltaLfResolution = fh.delta_lf_res;
                lf.DW1.DeblockerFilterDeltaLfMultiFlag = fh.delta_lf_multi ? 1 : 0;
                lf.DW1.DeblockerFilterDeltaLfPresentFlag = fh.delta_lf_present ? 1 : 0;
                lf.DW2.DeblockerFilterRefDeltas0 = fh.ref_deltas[0];
                lf.DW2.DeblockerFilterRefDeltas1 = fh.ref_deltas[1];
                lf.DW2.DeblockerFilterRefDeltas2 = fh.ref_deltas[2];
                lf.DW2.DeblockerFilterRefDeltas3 = fh.ref_deltas[3];
                lf.DW3.DeblockerFilterRefDeltas4 = fh.ref_deltas[4];
                lf.DW3.DeblockerFilterRefDeltas5 = fh.ref_deltas[5];
                lf.DW3.DeblockerFilterRefDeltas6 = fh.ref_deltas[6];
                lf.DW3.DeblockerFilterRefDeltas7 = fh.ref_deltas[7];
                lf.DW4.DeblockerFilterModeDeltas0 = fh.mode_deltas[0];
                lf.DW4.DeblockerFilterModeDeltas1 = fh.mode_deltas[1];
                lf.DW5.CdefYStrength0 = fh.cdef_y_strengths[0];
                lf.DW5.CdefYStrength1 = fh.cdef_y_strengths[1];
                lf.DW5.CdefYStrength2 = fh.cdef_y_strengths[2];
                lf.DW5.CdefYStrength3 = fh.cdef_y_strengths[3];
                lf.DW5.CdefBits = fh.cdef_bits;
                lf.DW5.CdefFilterDampingFactorMinus3 = fh.cdef_damping_minus_3;
                lf.DW6.CdefYStrength4 = fh.cdef_y_strengths[4];
                lf.DW6.CdefYStrength5 = fh.cdef_y_strengths[5];
                lf.DW6.CdefYStrength6 = fh.cdef_y_strengths[6];
                lf.DW6.CdefYStrength7 = fh.cdef_y_strengths[7];
                lf.DW7.CdefUvStrength0 = fh.cdef_uv_strengths[0];
                lf.DW7.CdefUvStrength1 = fh.cdef_uv_strengths[1];
                lf.DW7.CdefUvStrength2 = fh.cdef_uv_strengths[2];
                lf.DW7.CdefUvStrength3 = fh.cdef_uv_strengths[3];
                lf.DW8.CdefUvStrength4 = fh.cdef_uv_strengths[4];
                lf.DW8.CdefUvStrength5 = fh.cdef_uv_strengths[5];
                lf.DW8.CdefUvStrength6 = fh.cdef_uv_strengths[6];
                lf.DW8.CdefUvStrength7 = fh.cdef_uv_strengths[7];
                lf.DW9.SuperResUpscaledFrameWidthMinus1 = fh.upscaled_width - 1u;
                lf.DW9.SuperResDenom = fh.use_superres ? fh.superres_scale_denominator : 8u;
                lf.DW10.FrameLoopRestorationFilterTypeForLumaY = fh.lr_type[0];
                lf.DW10.FrameLoopRestorationFilterTypeForChromaU = fh.lr_type[1];
                lf.DW10.FrameLoopRestorationFilterTypeForChromaV = fh.lr_type[2];
                if (fh.lr_type[0] || fh.lr_type[1] || fh.lr_type[2]) {
                    lf.DW10.LoopRestorationUnitSizeForLumaY = fh.lr_unit_shift + 1u;
                    if (fh.lr_type[1] || fh.lr_type[2]) {
                        lf.DW10.UseSameLoopRestorationUnitSizeForChromasUvFlag = (fh.lr_uv_shift == 0) ? 1 : 0;
                    }
                }
                if (fh.use_superres) {
                    lf.DW11.LumaPlaneXStepQn = (uint32_t)luma_xstep;
                    lf.DW12.LumaPlaneX0Qn = (uint32_t)luma_x0[td.tile_col];
                    lf.DW13.ChromaPlaneXStepQn = (uint32_t)chroma_xstep;
                    lf.DW14.ChromaPlaneX0Qn = (uint32_t)chroma_x0[td.tile_col];
                }
                pushCmd(&lf, sizeof(lf));
            }
            {
                mhw_vdbox_avp_g12_X::AVP_TILE_CODING_CMD tc;
                uint32_t tile_id = (uint32_t)td.tile_row * fh.tile_cols + td.tile_col;
                tc.DW1.FrameTileId = tile_id;
                tc.DW1.TgTileNum = td.tg_tile_num;
                tc.DW1.TileGroupId = td.tile_group_id;
                tc.DW2.TileColumnPositionInSbUnit = fh.tile_col_start_sb[td.tile_col];
                tc.DW2.TileRowPositionInSbUnit = fh.tile_row_start_sb[td.tile_row];
                tc.DW3.TileWidthInSuperblockUnitMinus1 = fh.width_in_sbs_minus_1[td.tile_col];
                tc.DW3.TileHeightInSuperblockUnitMinus1 = fh.height_in_sbs_minus_1[td.tile_row];
                tc.DW4.IslasttileofcolumnFlag = (td.tile_row == fh.tile_rows - 1) ? 1 : 0;
                tc.DW4.IslasttileofrowFlag = (td.tile_col == fh.tile_cols - 1) ? 1 : 0;
                tc.DW4.IsstarttileoftilegroupFlag = (td.tg_tile_num == 0) ? 1 : 0;
                tc.DW4.IsendtileoftilegroupFlag = td.last_in_group ? 1 : 0;
                tc.DW4.IslasttileofframeFlag = (td.tile_col == fh.tile_cols - 1 && td.tile_row == fh.tile_rows - 1) ? 1 : 0;
                tc.DW4.DisableCdfUpdateFlag = fh.disable_cdf_update ? 1 : 0;
                tc.DW4.DisableFrameContextUpdateFlag = (fh.disable_frame_end_update_cdf || tile_id != fh.context_update_tile_id) ? 1 : 0;
                tc.DW5.NumberOfActiveBePipes = 1;
                tc.DW5.NumOfTileColumnsMinus1InAFrame = fh.tile_cols - 1u;
                tc.DW5.NumOfTileRowsMinus1InAFrame = fh.tile_rows - 1u;
                pushCmd(&tc, sizeof(tc));
            }
            {
                mhw_vdbox_avp_g12_X::AVP_BSD_OBJECT_CMD bc;
                bc.DW1.TileIndirectBsdDataLength = td.bs_size;
                bc.DW2.TileIndirectDataStartAddress = td.bs_offset;
                pushCmd(&bc, sizeof(bc));
            }

        // 12. Epilog
        db[n++] = 0x718a0001; db[n++] = 0; db[n++] = 4; // VD_CONTROL_STATE memoryImplicitFlush (avp=1)
        db[n++] = 0x77800000; db[n++] = 0x00100030;      // VD_PIPELINE_FLUSH (AVP + CmdMsgParser)
        db[n++] = 0x13000002; db[n++] = 0; db[n++] = 0; db[n++] = 0;

        // 13. Status + batch end
        db[n++] = 0x10000002;
        uint32_t rel_st = n;
        db[n++] = 0; db[n++] = 0;
        db[n++] = 0x41563144u;
        relocs.add(rel_st, st_buf_.id, 0, true);
        db[n++] = 0x13000002; db[n++] = 0; db[n++] = 0; db[n++] = 0;
        db[n++] = 0x05000000;
        if (n & 1u) db[n++] = 0;
        db[n++] = 0; db[n++] = 0;

        // Pick next free fence index
        uint32_t fidx = (fence_idx_ + 1u) % max_fences_;
        fence_idx_ = fidx;
        if (*(volatile uint32_t *)((uint8_t *)f1_ + fidx * 16u) != 0) {
            IOAccelVideoContextFinishFenceEvent(ctx_, fidx);
        }
        *(volatile uint32_t *)((uint8_t *)f1_ + fidx * 16u) = 1;

        uint8_t *sb = (uint8_t *)sb_base_;
        uint32_t tok_dw = 3u + (uint32_t)relocs.ents.size() + 5u;
        const size_t sb_needed = 0x18u + (size_t)(3u + tok_dw + 5u) * 4u;
        if (!sb || sb_needed > sb_size_) {
            all_ok = false;
            break;
        }
        *(uint64_t *)(sb + 0x10) = 0x20100u;
        uint32_t *sc = (uint32_t *)(sb + 0x18);
        sc[0] = 0x00030000u; sc[1] = 0; sc[2] = dbId; sc += 3;
        sc[0] = 0x8200u | (tok_dw << 16); sc[1] = 0; sc[2] = 0;
        if (!relocs.ents.empty()) {
            memcpy(sc + 3, relocs.ents.data(), relocs.ents.size() * 4u);
        }
        memset(sc + 3 + relocs.ents.size(), 0, 20);
        sc += tok_dw;
        sc[0] = 0x00038000u; sc[1] = fidx; sc[2] = fidx; sc += 3;
        sc[0] = 0x0200u; sc[1] = n; sc += 2;
        *(uint32_t *)(sb + 8) = (uint32_t)((uint8_t *)sc - (sb + 0x10)) / 4u;

        IOAccelVideoContextSetDataBufferClassUsedBytes(ctx_, 0, n * 4u);
        uint32_t flags = 0, outErr = 0;
        int rs = IOAccelVideoContextSubmitDataBuffers(ctx_, 0, &flags, &outErr);
        int rf = IOAccelVideoContextFinishFenceEvent(ctx_, fidx);
        if (rs != 0 || outErr != 0 || rf != 0) {
            all_ok = false;
            break;
        }
    }

    if (intrabc_pb) {
        IOAccelResourceRelease(intrabcY.res);
        IOAccelResourceRelease(intrabcUV.res);
        CVPixelBufferRelease(intrabc_pb);
    }

    if (!all_ok) return false;

    // Update HW DPB slots per refresh_frame_flags
    for (int s = 0; s < AV1_NUM_REF_FRAMES; s++) {
        if (fh.refresh_frame_flags & (1u << s)) dpb_[s] = cur;
    }

    if (fh.show_frame) {
        *out_pb = CVPixelBufferRetain(cur->pb);
    }
    return true;
}

} // namespace xeav1
