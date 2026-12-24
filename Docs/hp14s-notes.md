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

## Notes for future sessions

- ioreg VersionInfo may still display compile-time REL-101; kextstat confirms the loaded bundle version 1.0.5.
- On the target machine, /Library/GPUBundles/XeAV1.bundle is still 1.0.0 (codesign valid, 100.00% 4K/FG/10-bit pass). Upgrading it to the signed 1.0.5 bundle is optional.
- Deferred Sandbox policy to WhateverXeGraphicsABI (XeAV1SandboxDeferredToWhateverXe = Yes) is expected when WhateverXe is active.
