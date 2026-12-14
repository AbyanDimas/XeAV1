#include "xe_av1_vt.h"
#include "av1_parser.h"
#include "avp_hw.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <VideoToolbox/VTErrors.h>
#include <mutex>
#include <new>
#include <string.h>
#include <vector>

namespace {

constexpr FourCharCode kCodecTypeAV1 = 'av01';

struct XeAv1DecoderStorage {
    VTVideoDecoderSession session;
    xeav1::Av1Parser *parser;
    xeav1::AvpHwDecoder *hw;
    std::mutex *mtx;
    int32_t width;
    int32_t height;
    uint8_t bit_depth;
    bool full_range;
    bool invalidated;
};

static bool extractAv1CAtom(CMFormatDescriptionRef fmt, const uint8_t **out_bytes, size_t *out_len) {
    if (!fmt) return false;
    CFDictionaryRef atoms = (CFDictionaryRef)CMFormatDescriptionGetExtension(
        fmt, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms);
    if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID()) return false;
    CFDataRef av1c = (CFDataRef)CFDictionaryGetValue(atoms, CFSTR("av1C"));
    if (!av1c || CFGetTypeID(av1c) != CFDataGetTypeID()) return false;
    CFIndex len = CFDataGetLength(av1c);
    if (len < 4) return false;
    *out_bytes = CFDataGetBytePtr(av1c);
    *out_len = (size_t)len;
    return true;
}

static bool extractFullRangeExt(CMFormatDescriptionRef fmt) {
    if (!fmt) return false;
    CFBooleanRef fr = (CFBooleanRef)CMFormatDescriptionGetExtension(
        fmt, kCMFormatDescriptionExtension_FullRangeVideo);
    if (fr && CFGetTypeID(fr) == CFBooleanGetTypeID()) {
        return CFBooleanGetValue(fr);
    }
    return false;
}

static void applyPixelBufferAttributes(XeAv1DecoderStorage *st) {
    if (!st || !st->session) return;

    OSType pixfmt = (st->bit_depth == 10)
        ? (st->full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange)
        : (st->full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);

    CFMutableDictionaryRef attrs = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef io_props = CFDictionaryCreate(
        kCFAllocatorDefault, nullptr, nullptr, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    int32_t fmt32 = (int32_t)pixfmt;
    int32_t w = st->width > 0 ? st->width : 64;
    int32_t h = st->height > 0 ? st->height : 64;
    int32_t align = 64;

    CFNumberRef cf_fmt = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmt32);
    CFNumberRef cf_w = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &w);
    CFNumberRef cf_h = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &h);
    CFNumberRef cf_align = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &align);

    CFDictionarySetValue(attrs, kCVPixelBufferPixelFormatTypeKey, cf_fmt);
    CFDictionarySetValue(attrs, kCVPixelBufferWidthKey, cf_w);
    CFDictionarySetValue(attrs, kCVPixelBufferHeightKey, cf_h);
    CFDictionarySetValue(attrs, kCVPixelBufferBytesPerRowAlignmentKey, cf_align);
    CFDictionarySetValue(attrs, kCVPixelBufferIOSurfacePropertiesKey, io_props);
    CFDictionarySetValue(attrs, kCVPixelBufferMetalCompatibilityKey, kCFBooleanTrue);

    VTDecoderSessionSetPixelBufferAttributes(st->session, attrs);

    CFRelease(cf_fmt);
    CFRelease(cf_w);
    CFRelease(cf_h);
    CFRelease(cf_align);
    CFRelease(io_props);
    CFRelease(attrs);
}

static Boolean base_equal(CMBaseObjectRef a, CMBaseObjectRef b) {
    return a == b;
}

static OSStatus base_invalidate(CMBaseObjectRef obj) {
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage(obj);
    if (!st) return noErr;
    if (st->mtx) {
        std::lock_guard<std::mutex> lk(*st->mtx);
        st->invalidated = true;
        if (st->hw) st->hw->teardown();
    }
    return noErr;
}

static void base_finalize(CMBaseObjectRef obj) {
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage(obj);
    if (!st) return;
    if (st->hw) {
        delete st->hw;
        st->hw = nullptr;
    }
    if (st->parser) {
        delete st->parser;
        st->parser = nullptr;
    }
    if (st->mtx) {
        delete st->mtx;
        st->mtx = nullptr;
    }
    st->session = nullptr;
}

static CFStringRef base_copy_debug_desc(CMBaseObjectRef obj) {
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage(obj);
    if (!st) return CFSTR("XeAV1Decoder(null)");
    return CFStringCreateWithFormat(
        kCFAllocatorDefault, nullptr,
        CFSTR("XeAV1Decoder(%dx%d, %u-bit)"),
        st->width, st->height, (unsigned)st->bit_depth);
}

static OSStatus base_copy_property(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *valueOut) {
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage(obj);
    if (!st || !key || !valueOut) return kVTParameterErr;

    if (CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder)) {
        *(CFTypeRef *)valueOut = CFRetain(kCFBooleanTrue);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_PixelBufferPoolIsShared)) {
        *(CFTypeRef *)valueOut = CFRetain(kCFBooleanFalse);
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_NumberOfFramesBeingDecoded)) {
        int32_t zero = 0;
        *(CFTypeRef *)valueOut = CFNumberCreate(alloc ? alloc : kCFAllocatorDefault, kCFNumberSInt32Type, &zero);
        return noErr;
    }
    return kVTPropertyNotSupportedErr;
}

static OSStatus base_set_property(CMBaseObjectRef, CFStringRef key, CFTypeRef) {
    if (!key) return kVTParameterErr;
    if (CFEqual(key, kVTDecompressionPropertyKey_RealTime) ||
        CFEqual(key, kVTDecompressionPropertyKey_ThreadCount) ||
        CFEqual(key, kVTDecompressionPropertyKey_MaximizePowerEfficiency) ||
        CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder)) {
        return noErr;
    }
    return kVTPropertyNotSupportedErr;
}

static OSStatus vd_start_session(VTVideoDecoderRef dec, VTVideoDecoderSession session, CMVideoFormatDescriptionRef fmt) {
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage((CMBaseObjectRef)dec);
    if (!st || !session || !fmt) return kVTParameterErr;

    if (CMFormatDescriptionGetMediaType(fmt) != kCMMediaType_Video ||
        CMFormatDescriptionGetMediaSubType(fmt) != kCodecTypeAV1) {
        return kVTVideoDecoderUnsupportedDataFormatErr;
    }

    if (!st->mtx) st->mtx = new (std::nothrow) std::mutex();
    if (!st->parser) st->parser = new (std::nothrow) xeav1::Av1Parser();
    if (!st->hw) st->hw = new (std::nothrow) xeav1::AvpHwDecoder();
    if (!st->mtx || !st->parser || !st->hw) return kVTAllocationFailedErr;

    std::lock_guard<std::mutex> lk(*st->mtx);
    st->session = session;
    st->invalidated = false;

    CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(fmt);
    st->width = dims.width > 0 ? dims.width : 64;
    st->height = dims.height > 0 ? dims.height : 64;
    st->bit_depth = 8;
    st->full_range = extractFullRangeExt(fmt);

    const uint8_t *av1c = nullptr;
    size_t av1c_len = 0;
    if (extractAv1CAtom(fmt, &av1c, &av1c_len)) {
        uint8_t profile = 0, depth = 8, cx = 1, cy = 1;
        bool mono = false;
        if (!st->parser->parseAv1C(av1c, av1c_len, &profile, &depth, &mono, &cx, &cy)) {
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
        if (profile != 0 || mono || !cx || !cy || (depth != 8 && depth != 10)) {
            return kVTVideoDecoderUnsupportedDataFormatErr;
        }
        st->bit_depth = depth;
        if (st->parser->seq().valid) {
            st->full_range = st->parser->seq().color_range;
        }
    }

    if (!st->hw->init()) {
        return kVTVideoDecoderNotAvailableNowErr;
    }

    applyPixelBufferAttributes(st);
    return noErr;
}

static OSStatus vd_decode_frame(VTVideoDecoderRef dec, VTVideoDecoderFrame frame, CMSampleBufferRef sbuf,
                                VTDecodeFrameFlags frameFlags, VTDecodeInfoFlags *infoFlagsOut) {
    if (infoFlagsOut) *infoFlagsOut = 0;
    auto *st = (XeAv1DecoderStorage *)CMBaseObjectGetDerivedStorage((CMBaseObjectRef)dec);
    if (!st || !st->mtx || !sbuf) return kVTParameterErr;

    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sbuf);
    if (!bb) {
        if (st->session) VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderBadDataErr, 0, nullptr);
        return kVTVideoDecoderBadDataErr;
    }

    size_t total_len = CMBlockBufferGetDataLength(bb);
    if (total_len == 0) {
        if (st->session) VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderBadDataErr, 0, nullptr);
        return kVTVideoDecoderBadDataErr;
    }

    char *contig_ptr = nullptr;
    size_t len_at_offset = 0;
    std::vector<uint8_t> scratch;
    const uint8_t *sample_bytes = nullptr;

    OSStatus bbst = CMBlockBufferGetDataPointer(bb, 0, &len_at_offset, nullptr, &contig_ptr);
    if (bbst == noErr && contig_ptr && len_at_offset >= total_len) {
        sample_bytes = (const uint8_t *)contig_ptr;
    } else {
        scratch.resize(total_len);
        if (CMBlockBufferCopyDataBytes(bb, 0, total_len, scratch.data()) != noErr) {
            if (st->session) VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderBadDataErr, 0, nullptr);
            return kVTVideoDecoderBadDataErr;
        }
        sample_bytes = scratch.data();
    }

    std::lock_guard<std::mutex> lk(*st->mtx);
    if (st->invalidated || !st->parser || !st->hw || !st->session) {
        return kVTVideoDecoderNotAvailableNowErr;
    }

    xeav1::Av1Sample tu;
    if (!st->parser->parseSample(sample_bytes, total_len, tu) || tu.frames.empty()) {
        VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderBadDataErr, 0, nullptr);
        return kVTVideoDecoderBadDataErr;
    }

    const auto &seq = st->parser->seq();
    if (!seq.valid || seq.seq_profile != 0 || seq.mono_chrome || !seq.subsampling_x || !seq.subsampling_y ||
        (seq.bit_depth != 8 && seq.bit_depth != 10)) {
        VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderUnsupportedDataFormatErr, 0, nullptr);
        return kVTVideoDecoderUnsupportedDataFormatErr;
    }

    // Update pool attributes if sequence header discovered different bit depth / range / size
    int32_t new_w = (int32_t)tu.frames.back().upscaled_width;
    int32_t new_h = (int32_t)tu.frames.back().frame_height;
    if (seq.bit_depth != st->bit_depth || seq.color_range != st->full_range ||
        (new_w > 0 && new_w != st->width) || (new_h > 0 && new_h != st->height)) {
        st->bit_depth = seq.bit_depth;
        st->full_range = seq.color_range;
        if (new_w > 0) st->width = new_w;
        if (new_h > 0) st->height = new_h;
        applyPixelBufferAttributes(st);
    }

    CVPixelBufferPoolRef vt_pool = VTDecoderSessionGetPixelBufferPool(st->session);
    CVPixelBufferRef shown_pb = nullptr;

    for (size_t i = 0; i < tu.frames.size(); i++) {
        CVPixelBufferRef pb = nullptr;
        if (!st->hw->decodeFrame(seq, tu.frames[i], tu.frame_tiles[i],
                                 sample_bytes, total_len, vt_pool, st->full_range, &pb)) {
            if (shown_pb) CVPixelBufferRelease(shown_pb);
            VTDecoderSessionEmitDecodedFrame(st->session, frame, kVTVideoDecoderMalfunctionErr, 0, nullptr);
            return kVTVideoDecoderMalfunctionErr;
        }
        if (pb) {
            if (shown_pb) CVPixelBufferRelease(shown_pb);
            shown_pb = pb;
        }
    }

    if (shown_pb && !(frameFlags & kVTDecodeFrame_DoNotOutputFrame)) {
        OSStatus emit_st = VTDecoderSessionEmitDecodedFrame(st->session, frame, noErr, 0, shown_pb);
        CVPixelBufferRelease(shown_pb);
        return emit_st;
    }
    if (shown_pb) {
        CVPixelBufferRelease(shown_pb);
    }

    // Temporal unit had only non-displayed frames or kVTDecodeFrame_DoNotOutputFrame set:
    VTDecodeInfoFlags dropped = kVTDecodeInfo_FrameDropped;
    if (infoFlagsOut) *infoFlagsOut |= dropped;
    return VTDecoderSessionEmitDecodedFrame(st->session, frame, noErr, dropped, nullptr);
}

static OSStatus vd_copy_supported_properties(VTVideoDecoderRef, CFDictionaryRef *out) {
    if (!out) return kVTParameterErr;
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef empty = CFDictionaryCreate(
        kCFAllocatorDefault, nullptr, nullptr, 0,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(dict, kVTDecompressionPropertyKey_RealTime, empty);
    CFDictionarySetValue(dict, kVTDecompressionPropertyKey_ThreadCount, empty);
    CFDictionarySetValue(dict, kVTDecompressionPropertyKey_MaximizePowerEfficiency, empty);
    CFDictionarySetValue(dict, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, empty);
    CFDictionarySetValue(dict, kVTDecompressionPropertyKey_PixelBufferPoolIsShared, empty);
    CFRelease(empty);
    *out = dict;
    return noErr;
}

static OSStatus vd_set_properties(VTVideoDecoderRef dec, CFDictionaryRef props) {
    (void)dec;
    (void)props;
    return noErr;
}

static Boolean vd_can_accept(VTVideoDecoderRef, CMFormatDescriptionRef fmt) {
    if (!fmt) return false;
    if (CMFormatDescriptionGetMediaType(fmt) != kCMMediaType_Video ||
        CMFormatDescriptionGetMediaSubType(fmt) != kCodecTypeAV1) {
        return false;
    }
    const uint8_t *av1c = nullptr;
    size_t av1c_len = 0;
    if (extractAv1CAtom(fmt, &av1c, &av1c_len)) {
        xeav1::Av1Parser probe;
        uint8_t profile = 0, depth = 8, cx = 1, cy = 1;
        bool mono = false;
        if (!probe.parseAv1C(av1c, av1c_len, &profile, &depth, &mono, &cx, &cy)) {
            return false;
        }
        if (profile != 0 || mono || !cx || !cy || (depth != 8 && depth != 10)) {
            return false;
        }
    }
    return true;
}

static OSStatus vd_finish_delayed_frames(VTVideoDecoderRef) {
    return noErr;
}

static const CMBaseClass g_base_class = {
    1,
    sizeof(XeAv1DecoderStorage),
    base_equal,
    base_invalidate,
    base_finalize,
    base_copy_debug_desc,
    base_copy_property,
    base_set_property,
    nullptr,
    nullptr,
};

static const VTVideoDecoderClass g_vd_class = {
    1,
    vd_start_session,
    vd_decode_frame,
    vd_copy_supported_properties,
    vd_set_properties,
    nullptr,
    vd_can_accept,
    vd_finish_delayed_frames,
    {},
};

static const VTVideoDecoderVTable g_vt_vtable = {
    { nullptr, &g_base_class },
    &g_vd_class,
};

} // namespace

extern "C" OSStatus XeAV1_CreateInstance(FourCharCode codecType, CFAllocatorRef allocator, VTVideoDecoderRef *out) {
    if (!out) return kVTParameterErr;
    *out = nullptr;
    if (codecType != kCodecTypeAV1) {
        return kVTVideoDecoderUnsupportedDataFormatErr;
    }
    CMBaseObjectRef obj = nullptr;
    OSStatus st = CMDerivedObjectCreate(
        allocator ? allocator : kCFAllocatorDefault,
        (const CMBaseVTable *)&g_vt_vtable,
        VTVideoDecoderGetClassID(),
        &obj);
    if (st != noErr || !obj) return st ? st : kVTAllocationFailedErr;
    *out = (VTVideoDecoderRef)obj;
    return noErr;
}
