# XeAV1

Hardware-accelerated AV1 (av01) VideoToolbox decoder and Lilu kernel companion (XeAV1.kext) for Intel Gen12+ (Tiger Lake, Alder Lake, Raptor Lake) iGPUs on macOS via AppleIntelTGLGraphics (IGAccelVideoContextMedia 0x101) and the AVP VDBOX engine.

Tested on Intel UHD Graphics (8086:46b3, Alder Lake-U i3-1215U, macOS Sonoma 14.8.9 / 23J631) across synthetic vectors, dav1d 1.6.0 pixel comparisons, 4K multi-tile/10-bit tests, and Chrome YouTube AV1 playback into zero-copy IOSurface-backed CVPixelBufferRef. See [Docs/hp14s-notes.md](Docs/hp14s-notes.md) for HP 14s-dq5xxx v1.0.5 and 2026-12-25 bundle notes.

## Architecture

Apple's AppleGVA / AppleIntelTGLGraphicsVADriver do not expose AV1 even though Gen12 silicon includes the fixed-function AVP decoder on VCS0 / VDBOX0. XeAV1 bridges that in four pieces:

1. AV1 bitstream and sequence parser (Src/av1_parser.{h,cpp})
   - Parses av1C (SampleDescriptionExtensionAtoms), OBU_SEQUENCE_HEADER, OBU_FRAME_HEADER, OBU_FRAME, OBU_TILE_GROUP, and OBU_METADATA types 1 (HDR_CLL) and 2 (HDR_MDCV).
   - Tracks the 8-slot DPB (AV1_NUM_REF_FRAMES), order_hint relative distance and set_frame_refs, quantization deltas, segmentation, loop filter, CDEF, Loop Restoration, SkipMode, MotionFieldProjection, Global Motion (Identity, Translation, RotZoom, Affine), and Super-Resolution.
   - Converts HDR10 metadata to CTA-861.3 / CoreVideo format, copies upscaled/render dimensions on show_existing_frame, and clears stale HDR state on resetDpb() or HDR-to-SDR transitions.
2. Gen12 AVP engine (Src/avp_hw.{h,cpp}, Src/av1_cdf.{h,cpp})
   - Opens IntelAccelerator (GVA property) with video context 0x101 (IGAccelVideoContextMedia) and zero-copy IOSurface plane bindings (420v / x420).
   - Emits AVP_PIPE_MODE_SELECT, AVP_SURFACE_STATE, AVP_PIPE_BUF_ADDR_STATE (33 scratch slots sized per Intel GetAv1BufferSize, 4-Q-context 16 KB default CDF tables, backward adaptation CDF, temporal MV and segment ID buffers), AVP_IND_OBJ_BASE_ADDR_STATE, AVP_PIC_STATE, AVP_INTER_PRED_STATE, AVP_SEGMENT_STATE, AVP_INLOOP_FILTER_STATE, AVP_TILE_CODING, and AVP_BSD_OBJECT.
   - Submits one self-contained batch buffer per tile (re-emitting frame/picture states before AVP_TILE_CODING + AVP_BSD_OBJECT) to avoid VCS0 multi-tile stalls.
   - Includes bounds/null guards on bs_buf_.cpu and sb_size_, one-shot hw->init() recovery after sleep/wake or GPU reset, 128-byte pitch alignment, and deferred IOObjectRelease(svc) until after IOAccelContextCreate.
3. VideoToolbox plug-in and auto-loader (Src/vt_abi.h, Src/xe_av1_vt.cpp, Src/xe_av1_register.cpp, Loader/xe_av1_loader.c)
   - Registers av01 via VTRegisterVideoDecoderWithInfo (VTIsHardwareAccelerated = true, VTRating = 500) once VideoToolbox.framework is loaded.
   - Supports read/write kVTDecompressionPropertyKey_OutputPoolRequestedMinimumBufferCount clamped to [0, 64].
   - XeAV1Ldr links only libSystem.B.dylib, skips non-video daemons (such as WindowServer), and dlopens XeAV1.bundle lazily when VideoToolbox loads.
   - Tools/mtl_dep.py and Tools/install.sh attach @loader_path/XeAV1Ldr to AppleIntelTGLGraphicsMTLDriver.bundle with backup and uninstall support.
4. Lilu kernel companion (Kext/kern_start.cpp, Kext/kern_av1_policy.hpp)
   - Adds a scoped Sandbox.kext read/exec-mmap allow rule (_hook_vnode_check_open, _hook_file_check_mmap) for /Library/GPUBundles/XeAV1.bundle/... while keeping AMFI code signing intact and blocking writes/path traversal.
   - Defers the Sandbox hook automatically when WhateverXe (WhateverXeGraphicsABI or WhateverXeDataAccessSymbols) is detected unless -xeav1sandbox is passed.

## Codec scope

| Feature | Support |
|---|---|
| Profile | AV1 Main Profile (seq_profile = 0) |
| Bit depth | 8-bit (420v / 420f) and 10-bit (x420 / xf20) |
| Chroma | 4:2:0 (subsampling_x = 1, subsampling_y = 1) |
| Frame types | KEY_FRAME, INTER_FRAME, INTRA_ONLY_FRAME, SWITCH_FRAME, show_existing_frame |
| Tools | 64x64 and 128x128 superblocks, multi-tile, IntraBC, super-res, CDEF, loop restoration, SkipMode, Global Motion, temporal MV projection |
| HDR10 / color | CLL/MDCV metadata, chroma location, CleanAperture, stale-HDR reset |
| Film grain | Rejected (apply_grain) for caller fallback |

## Recent updates

- v1.0.5 (2026-12-24): HDR10/color/CleanAperture metadata, anti stale-HDR reset, OutputPoolRequestedMinimumBufferCount [0, 64], bounds/null guards, and one-shot sleep/wake recovery.
- main (2026-12-25): signed left-shift UB fix in Src/av1_parser.cpp, 128-byte pitch alignment in Src/avp_hw.cpp and Src/xe_av1_vt.cpp, deferred IOObjectRelease(svc). Userspace XeAV1.bundle was rebuilt and installed on HP 14s; XeAV1.kext remains 1.0.5.

## Building and installing

Requires macOS Xcode Command Line Tools (clang++, make, ld). Building XeAV1.kext also needs Acidanthera MacKernelSDK and Lilu headers.

```sh
# Build dylib, bundle, loader, and run unit tests
make all test

# Build XeAV1.kext
make kext MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources

# Package zip, macOS .pkg installer, and SHA256SUMS (default VERSION=1.0.5)
make dist MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources

# Build only the .pkg userspace installer
make pkg VERSION=1.0.5

# Install userspace bundle + Metal loader via .pkg or manually
sudo installer -pkg build/dist/XeAV1-v1.0.5-macOS.pkg -target /
sudo SIGN_IDENTITY="Your Signing Identity" Tools/install.sh install

# Remove and restore backed-up GPU bundle files from /Library/XeAV1-backup
sudo "/Library/Application Support/XeAV1/Tools/install.sh" remove
```

### Tests

- build/test_av1_parser: av1C, OBU_SEQUENCE_HEADER, 10-bit multi-tile OBU_FRAME, show_existing_frame, and Remap_Lr_Type.
- build/test_kext_policy: XeAV1Policy read/execute flags and bundle path allowlist.
- build/test_vt_av1: VideoToolbox hardware decode check via VTDecompressionSessionCreate(av01) covering 8-bit KF/PF, show_existing_frame, 2x2 tile 128x128, and 10-bit P010 x420.

## Proof of Concept (macOS 14.8.9, Intel Alder Lake-U)

- YouTube av01 playback (av01.0.13M.08 itag 401, 60 fps):

  ![YouTube AV1 Stats for Nerds](Docs/poc/youtube-av01-stats.png)

- Chrome chrome://gpu (Decode av1 profile main up to 8192x8192):

  ![Chrome GPU Video Acceleration AV1](Docs/poc/chrome-gpu-av1.png)

- Chrome chrome://media-internals (VideoToolboxVideoDecoder for av1):

  ![Chrome Media Internals VideoToolboxVideoDecoder AV1](Docs/poc/chrome-media-internals-av1.png)

- Runtime check (com.abyan.XeAV1, XeAV1Supported = Yes, VTIsHardwareDecodeSupported(av01) = 1, IGAccelVideoContextMedia):

  ![Terminal XeAV1 Hardware Verification](Docs/poc/terminal-xeav1-status.png)

## Boot-args, env vars and IORegistry keys

Boot-args (XeAV1.kext):
- -xeav1off: disable XeAV1.kext completely
- -xeav1dbg: enable debug logs
- -xeav1beta: allow loading on unsupported/beta macOS kernels
- -xeav1sandbox: force installing XeAV1's own Sandbox.kext hook even when WhateverXe is detected

Userspace env vars and disable file:
- XEAV1_DISABLE=1: disable loader and VideoToolbox registration
- XEAV1_BUNDLE_PATH=/path/to/XeAV1.bundle: override bundle path in XeAV1Ldr
- /Library/GPUBundles/XeAV1.disabled: disable loader without editing env vars

IORegistry keys published on root:
- XeAV1Supported, XeAV1SandboxSymbols, XeAV1SandboxPolicy, XeAV1SandboxDeferredToWhateverXe

## Troubleshooting and notes

- Cold CLI callers running VideoToolbox before Metal loads return -12906 on attempt 0. Calling MTLCopyAllDevices() first makes attempt 0 succeed. GUI apps (Chrome, QuickLook, Preview) load Metal first.
- ioreg VersionInfo can still show compile-time REL-101; check kextstat for the loaded bundle version (1.0.5).
- Minor luma-only edge deltas appear on some vectors when loop filter lf != 0 (chroma U/V stays bit-exact); see [Docs/hp14s-notes.md](Docs/hp14s-notes.md) for dav1d 1.6.0 comparison numbers.
- XeAV1SandboxDeferredToWhateverXe = Yes is expected when WhateverXe handles GPU bundle Sandbox access.

## Credits

- Intel media-driver (ThirdParty/Intel/mhw_vdbox_avp_hwcmd_g12_X.{h,cpp}): Gen12 AVP structures, buffer sizing rules, and default CDF layouts (MIT).
- ctytech arcxe (Src/vt_abi.h): macOS VideoToolbox VTRegisterVideoDecoderWithInfo / CMBaseVTable ABI layout.
- Acidanthera Lilu and MacKernelSDK: kernel plugin framework.
- b00t0x WhateverXe: Sandbox.kext mpo_vnode_check_open / mpo_file_check_mmap scoped bundle pattern.

## License

MIT, see [LICENSE](LICENSE).
