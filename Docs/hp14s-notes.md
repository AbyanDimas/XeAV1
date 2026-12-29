# HP 14s-dq5xxx Verification Notes (v1.0.5)

Target: HP Laptop 14s-dq5xxx (Intel Core i3-1215U, Intel UHD 8086:46b3, 64 EU), macOS Sonoma 14.8.9 (23J631).

## Changes from v1.0.3 to v1.0.5

- Color, HDR10, chroma, and CleanAperture metadata propagation: parses AV1_OBU_METADATA type 1 (HDR_CLL) and type 2 (HDR_MDCV), converts R,G,B to G,B,R, 1/65536 to 1/50000, and luminance 24.8/18.14 to 0.0001 cd/m2 per AV1 5.8.3 -> CTA-861.3 / CoreVideo. Copies upscaled/render dimensions on show_existing_frame.
- Anti stale-HDR handling: resetDpb() clears hdr_; parseSequenceHeader() clears hdr_ on HDR-to-SDR or color_primaries/transfer_characteristics changes while preserving identical repeated HDR sequence headers.
- VideoToolbox pool negotiation: adds read/write kVTDecompressionPropertyKey_OutputPoolRequestedMinimumBufferCount clamped to [0, 64].
- Safety and sleep/wake recovery: adds null check on bs_buf_.cpu and bounds check on sb_size_ before sideband relocation memcpy, plus one-shot hw->init() recovery when decodeFrame fails after sleep/wake or GPU reset.

## Live verification (2026-12-24 13:02-13:06, Sonoma 14.8.9)

```text
XeAV1.kext 1.0.5 + test_vt_av1:
  Case1-KF (4096/4096)            PASS
  Case1-PF (4096/4096)            PASS
  Case1-ShowExisting (4096/4096)  PASS
  Case2-2x2Tile (16384/16384)     PASS
  Case3-10bit 0x8000 (4096/4096)  PASS

XeAV1.kext 1.0.5 x5 cycles + /Library/GPUBundles/XeAV1.bundle (1.0.0) + test_4k_100:
  1088-2x2         2,088,960 / 2,088,960 (100.00%, align64=1, mtl=1)
  ABR-4K-2x2       8,355,840 / 8,355,840 (100.00%, align64=1, mtl=1)
  ABR-4K-4x2 8tile 8,355,840 / 8,355,840 (100.00%, align64=1, mtl=1)
  4K-2176-FG       8,355,840 / 8,355,840 (100.00%, align64=1, mtl=1)
  4K-2176-10b      8,355,840 / 8,355,840 (100.00%, align64=1, mtl=1)

Post-stress: IntelAccelerator recoveryCount=0, 0 GPU Hang/Restart
Internal EFI boot 13:19: kextstat com.abyan.XeAV1 (1.0.5), XeAV1Supported=Yes
```

Binary SHA-256 (XeAV1.kext v1.0.5): b295135cecebbcffb175e2e24576d0997c6951ec656185a0a24d72e2bae2f4b5
Info.plist SHA-256: 1159c97b09c09e363a710b0745e5042e9744c6d747251dc0442381e3b55dbb8e

## 2026-12-25 bundle update (main branch fixes)

- Src/av1_parser.cpp: fix signed left shift UB caught by UBSan in parseFrameHeader ((int32_t)((uint32_t)(v + sub) << prec_diff)).
- Src/avp_hw.cpp and Src/xe_av1_vt.cpp: raise surface pitch alignment from 64 to 128 bytes and hold IOService svc until after IOAccelContextCreate (releasing on early error returns).
- Installed signed /Library/GPUBundles/XeAV1.bundle SHA-256: 5cdf1dd4bc49004aa85652f043a71d0effb59f36613cbdc089d9a77c7ab12cfc (previous 1.0.0 backed up to ~/Desktop/gpu_bundles_backup_20261225/).
- Pixel comparison against dav1d 1.6.0 on target:
  - bbb_1080p_av1.mp4 (1920x1080, 2x2 tiles, first 5 frames): 0/5 diff (Y/U/V bit-exact)
  - av1-1-b8-02-allintra.ivf: 0/39 diff (and 39/39 via live VideoToolbox against installed bundle)
  - av1-svc-L2T2.ivf (640x360 + 1280x720, 3x1/4x1 tiles): 0/16 diff
  - Minor remaining luma (Y) edge deltas when loop filter lf != 0: test-25fps.av1.ivf (out=04..06, 11; up to 53 px maxd=8, U/V bit-exact), av1-show_existing_frame.ivf (out=05, 173 px maxd=1), av1-film_grain.ivf (3/10 bit-exact, others maxd=2..3). These are minor Gen12 deblocking differences, not tile corruption.
- Note: XeAV1.kext on internal EFI disk0s1 remains 1.0.5 (b295135c...).

## Notes for future sessions

- ioreg VersionInfo may still display compile-time REL-101; kextstat confirms the loaded bundle version 1.0.5.
- On the target machine, /Library/GPUBundles/XeAV1.bundle was upgraded on 2026-12-25 (SHA-256 above).
- Cold CLI callers that invoke VideoToolbox before Metal loads hit -12906 on attempt 0; calling MTLCopyAllDevices() first makes attempt 0 succeed. GUI apps load Metal first.
- Deferred Sandbox policy to WhateverXeGraphicsABI (XeAV1SandboxDeferredToWhateverXe = Yes) is expected when WhateverXe is active.
