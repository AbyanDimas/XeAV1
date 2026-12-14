#include "test_vectors.h"
#include "xe_av1_vt.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace {

struct DecodedFrameCapture {
    OSStatus status = -1;
    VTDecodeInfoFlags infoFlags = 0;
    CVPixelBufferRef pb = nullptr;
    int calls = 0;
};

static void onFrameDecoded(void *decompressionOutputRefCon, void *sourceFrameRefCon, OSStatus status,
                           VTDecodeInfoFlags infoFlags, CVImageBufferRef imageBuffer,
                           CMTime presentationTimeStamp, CMTime presentationDuration) {
    (void)sourceFrameRefCon;
    (void)presentationTimeStamp;
    (void)presentationDuration;
    auto *cap = (DecodedFrameCapture *)decompressionOutputRefCon;
    cap->calls++;
    cap->status = status;
    cap->infoFlags = infoFlags;
    if (cap->pb) {
        CVPixelBufferRelease(cap->pb);
        cap->pb = nullptr;
    }
    if (imageBuffer) {
        cap->pb = CVPixelBufferRetain(imageBuffer);
    }
}

static CMVideoFormatDescriptionRef makeAv1FormatDesc(int32_t w, int32_t h, const uint8_t *av1c, size_t av1c_len) {
    CFDataRef av1c_data = CFDataCreate(kCFAllocatorDefault, av1c, (CFIndex)av1c_len);
    const void *atom_keys[] = { CFSTR("av1C") };
    const void *atom_vals[] = { av1c_data };
    CFDictionaryRef atoms = CFDictionaryCreate(
        kCFAllocatorDefault, atom_keys, atom_vals, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    const void *ext_keys[] = { kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms };
    const void *ext_vals[] = { atoms };
    CFDictionaryRef exts = CFDictionaryCreate(
        kCFAllocatorDefault, ext_keys, ext_vals, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    CMVideoFormatDescriptionRef fmt = nullptr;
    OSStatus st = CMVideoFormatDescriptionCreate(
        kCFAllocatorDefault, 'av01', w, h, exts, &fmt);
    assert(st == noErr && fmt != nullptr);

    CFRelease(exts);
    CFRelease(atoms);
    CFRelease(av1c_data);
    return fmt;
}

static CMSampleBufferRef makeSampleBuffer(CMVideoFormatDescriptionRef fmt, const uint8_t *data, size_t len, int64_t pts_ms) {
    CMBlockBufferRef bb = nullptr;
    OSStatus st = CMBlockBufferCreateWithMemoryBlock(
        kCFAllocatorDefault, nullptr, len, kCFAllocatorDefault, nullptr, 0, len, 0, &bb);
    assert(st == noErr && bb != nullptr);
    st = CMBlockBufferReplaceDataBytes(data, bb, 0, len);
    assert(st == noErr);

    CMSampleTimingInfo timing = {};
    timing.duration = CMTimeMake(33, 1000);
    timing.presentationTimeStamp = CMTimeMake(pts_ms, 1000);
    timing.decodeTimeStamp = kCMTimeInvalid;

    CMSampleBufferRef sbuf = nullptr;
    st = CMSampleBufferCreateReady(
        kCFAllocatorDefault, bb, fmt, 1, 1, &timing, 1, &len, &sbuf);
    assert(st == noErr && sbuf != nullptr);
    CFRelease(bb);
    return sbuf;
}

static void assertPlane8Uniform(CVPixelBufferRef pb, size_t plane, uint8_t expected, const char *label) {
    CVReturn lr = CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    assert(lr == kCVReturnSuccess);
    size_t w = CVPixelBufferGetWidthOfPlane(pb, plane);
    size_t h = CVPixelBufferGetHeightOfPlane(pb, plane);
    size_t bpr = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
    const uint8_t *p = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, plane);
    assert(p != nullptr);
    size_t match = 0;
    for (size_t y = 0; y < h; y++) {
        for (size_t x = 0; x < w; x++) {
            if (p[y * bpr + x] == expected) match++;
        }
    }
    printf("  [%s] plane %zu (%zux%zu bpr=%zu): sample[0..3]=%02x %02x %02x %02x match(0x%02x)=%zu/%zu\n",
           label, plane, w, h, bpr, p[0], p[1], p[2], p[3], expected, match, w * h);
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    assert(match == w * h);
}

static void checkUsingHw(VTDecompressionSessionRef session, const char *label) {
    CFBooleanRef using_hw = nullptr;
    OSStatus st = VTSessionCopyProperty(
        session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
        kCFAllocatorDefault, &using_hw);
    assert(st == noErr && using_hw != nullptr);
    Boolean hw = CFBooleanGetValue(using_hw);
    CFRelease(using_hw);
    printf("  [%s] UsingHardwareAcceleratedVideoDecoder=%s\n", label, hw ? "TRUE" : "FALSE");
    assert(hw == true);
}

} // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    XeAV1RegisterDecoder();

    Boolean hw_sup = VTIsHardwareDecodeSupported('av01');
    printf("VTIsHardwareDecodeSupported('av01') = %s\n", hw_sup ? "TRUE" : "FALSE");
    assert(hw_sup == true);

    // Case 1: 8-bit 64x64 Keyframe -> Inter P-frame -> show_existing_frame
    {
        printf("Running Case 1: 8-bit 64x64 KF + Inter P-frame + show_existing_frame\n");
        CMVideoFormatDescriptionRef fmt = makeAv1FormatDesc(
            64, 64, kAv1C_64x64_8bit, sizeof(kAv1C_64x64_8bit));
        DecodedFrameCapture cap;
        VTDecompressionOutputCallbackRecord cb = { onFrameDecoded, &cap };
        VTDecompressionSessionRef session = nullptr;
        OSStatus st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, nullptr, nullptr, &cb, &session);
        printf("  VTDecompressionSessionCreate = %d\n", (int)st);
        assert(st == noErr && session != nullptr);
        checkUsingHw(session, "Case1");

        // 1a. Keyframe (DC -> 0x81)
        {
            CMSampleBufferRef sb = makeSampleBuffer(fmt, kSample_KF_64x64_8bit_DC81, sizeof(kSample_KF_64x64_8bit_DC81), 0);
            VTDecodeInfoFlags flags = 0;
            st = VTDecompressionSessionDecodeFrame(session, sb, 0, nullptr, &flags);
            CFRelease(sb);
            assert(st == noErr && cap.status == noErr && cap.pb != nullptr);
            assert(CVPixelBufferGetWidth(cap.pb) == 64 && CVPixelBufferGetHeight(cap.pb) == 64);
            assertPlane8Uniform(cap.pb, 0, 0x81, "Case1-KF-Y");
        }

        // 1b. Inter P-frame (skip=1 LAST_FRAME zero MV -> 0x81 from DPB)
        {
            CMSampleBufferRef sb = makeSampleBuffer(fmt, kSample_PF_64x64_8bit_SkipInter, sizeof(kSample_PF_64x64_8bit_SkipInter), 33);
            VTDecodeInfoFlags flags = 0;
            st = VTDecompressionSessionDecodeFrame(session, sb, 0, nullptr, &flags);
            CFRelease(sb);
            assert(st == noErr && cap.status == noErr && cap.pb != nullptr);
            assertPlane8Uniform(cap.pb, 0, 0x81, "Case1-PF-Y");
        }

        // 1c. show_existing_frame slot 0 -> 0x81
        {
            CMSampleBufferRef sb = makeSampleBuffer(fmt, kSample_ShowExisting_Slot0, sizeof(kSample_ShowExisting_Slot0), 66);
            VTDecodeInfoFlags flags = 0;
            st = VTDecompressionSessionDecodeFrame(session, sb, 0, nullptr, &flags);
            CFRelease(sb);
            assert(st == noErr && cap.status == noErr && cap.pb != nullptr);
            assertPlane8Uniform(cap.pb, 0, 0x81, "Case1-ShowExisting-Y");
        }

        if (cap.pb) { CVPixelBufferRelease(cap.pb); cap.pb = nullptr; }
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
        CFRelease(fmt);
    }

    // Case 2: 8-bit 128x128 2x2-Tile Keyframe
    {
        printf("Running Case 2: 8-bit 128x128 2x2-Tile Keyframe\n");
        CMVideoFormatDescriptionRef fmt = makeAv1FormatDesc(
            128, 128, kAv1C_128x128_8bit, sizeof(kAv1C_128x128_8bit));
        DecodedFrameCapture cap;
        VTDecompressionOutputCallbackRecord cb = { onFrameDecoded, &cap };
        VTDecompressionSessionRef session = nullptr;
        OSStatus st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, nullptr, nullptr, &cb, &session);
        assert(st == noErr && session != nullptr);
        checkUsingHw(session, "Case2");

        CMSampleBufferRef sb = makeSampleBuffer(fmt, kSample_KF_128x128_2x2Tiles_DC81, sizeof(kSample_KF_128x128_2x2Tiles_DC81), 0);
        VTDecodeInfoFlags flags = 0;
        st = VTDecompressionSessionDecodeFrame(session, sb, 0, nullptr, &flags);
        CFRelease(sb);
        assert(st == noErr && cap.status == noErr && cap.pb != nullptr);
        assert(CVPixelBufferGetWidth(cap.pb) == 128 && CVPixelBufferGetHeight(cap.pb) == 128);
        assertPlane8Uniform(cap.pb, 0, 0x81, "Case2-2x2Tile-Y");

        if (cap.pb) { CVPixelBufferRelease(cap.pb); cap.pb = nullptr; }
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
        CFRelease(fmt);
    }

    // Case 3: 10-bit 64x64 Keyframe (P010 'x420')
    {
        printf("Running Case 3: 10-bit 64x64 Keyframe\n");
        CMVideoFormatDescriptionRef fmt = makeAv1FormatDesc(
            64, 64, kAv1C_64x64_10bit, sizeof(kAv1C_64x64_10bit));
        DecodedFrameCapture cap;
        VTDecompressionOutputCallbackRecord cb = { onFrameDecoded, &cap };
        VTDecompressionSessionRef session = nullptr;
        OSStatus st = VTDecompressionSessionCreate(kCFAllocatorDefault, fmt, nullptr, nullptr, &cb, &session);
        assert(st == noErr && session != nullptr);
        checkUsingHw(session, "Case3");

        CMSampleBufferRef sb = makeSampleBuffer(fmt, kSample_KF_64x64_10bit_Skip, sizeof(kSample_KF_64x64_10bit_Skip), 0);
        VTDecodeInfoFlags flags = 0;
        st = VTDecompressionSessionDecodeFrame(session, sb, 0, nullptr, &flags);
        CFRelease(sb);
        assert(st == noErr && cap.status == noErr && cap.pb != nullptr);
        OSType pf = CVPixelBufferGetPixelFormatType(cap.pb);
        assert(pf == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange ||
               pf == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange);

        CVPixelBufferLockBaseAddress(cap.pb, kCVPixelBufferLock_ReadOnly);
        size_t w = CVPixelBufferGetWidthOfPlane(cap.pb, 0);
        size_t h = CVPixelBufferGetHeightOfPlane(cap.pb, 0);
        size_t bpr = CVPixelBufferGetBytesPerRowOfPlane(cap.pb, 0);
        const uint16_t *p = (const uint16_t *)CVPixelBufferGetBaseAddressOfPlane(cap.pb, 0);
        uint16_t v0 = p[0];
        size_t match = 0;
        for (size_t y = 0; y < h; y++) {
            const uint16_t *row = (const uint16_t *)((const uint8_t *)p + y * bpr);
            for (size_t x = 0; x < w; x++) {
                if (row[x] == v0) match++;
            }
        }
        printf("  [Case3-10bit-Y] fmt=0x%08x (%zux%zu bpr=%zu): sample[0..3]=%04x %04x %04x %04x match=%zu/%zu\n",
               (unsigned)pf, w, h, bpr, p[0], p[1], p[2], p[3], match, w * h);
        CVPixelBufferUnlockBaseAddress(cap.pb, kCVPixelBufferLock_ReadOnly);
        assert(match == w * h && (v0 == 0x8000u || v0 == 0x0200u));

        if (cap.pb) { CVPixelBufferRelease(cap.pb); cap.pb = nullptr; }
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
        CFRelease(fmt);
    }

    printf("PASS: test_vt_av1 all hardware VideoToolbox tests succeeded!\n");
    return 0;
}
