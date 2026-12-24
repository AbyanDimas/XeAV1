# XeAV1

Hardware-accelerated **AV1 (`'av01'`) VideoToolbox decoder** and accompanying **Lilu kernel companion (`XeAV1.kext`)** for **Intel Gen12+ (Tiger Lake / Alder Lake / Raptor Lake) iGPUs** on macOS via Apple's `AppleIntelTGLGraphics` (`IGAccelVideoContextMedia` `0x101`) AVP VDBOX pipeline.

> **Status**: Hardware decode verified in userspace on Intel UHD Graphics (`8086:46b3`, Alder Lake-U i3-1215U, macOS 14.8.9) across synthetic conformance vectors and real AV1 MP4 streams (8-bit 1280x720 1800-frame multi-SB/CDEF/Inter streams, 8-bit 320x240 SB128+Wiener/GlobalMotion streams, and 10-bit 320x180 `P010` `'x420'` streams) directly into zero-copy `IOSurface`-backed `CVPixelBufferRef`.  
> Includes userspace Metal-bundle auto-loader (`XeAV1Ldr` + `Tools/install.sh`) verified in isolated staging, plus `XeAV1.kext` (`Lilu` + scoped `Sandbox` admission) ready for system integration. Latest HP 14s-dq5xxx v1.0.5 verification notes and logs: [Docs/hp14s-notes.md](Docs/hp14s-notes.md).

---

## Architecture

Apple's `AppleGVA` / `AppleIntelTGLGraphicsVADriver` does not expose AV1 (`'av01'`), even though Intel Gen12 silicon contains the hardware **AVP** fixed-function decoder in `VCS0` / `VDBOX0`. `XeAV1` bridges that gap cleanly in three layers:

1. **AV1 Bitstream & Sequence Parser (`Src/av1_parser.{h,cpp}`)**
   - Parses `av1C` atom (`SampleDescriptionExtensionAtoms`), `OBU_SEQUENCE_HEADER`, `OBU_FRAME_HEADER`, `OBU_FRAME`, and `OBU_TILE_GROUP`.
   - Tracks the 8-slot Decoded Picture Buffer (`AV1_NUM_REF_FRAMES`), `order_hint` relative distance & `set_frame_refs`, quantization deltas, segmentation, loop-filter, CDEF, Loop Restoration, `SkipMode`, `MotionFieldProjection`, Global Motion (`Identity`/`Translation`/`RotZoom`/`Affine`), and Super-Resolution.
2. **Gen12 AVP Hardware Engine (`Src/avp_hw.{h,cpp}`, `Src/av1_cdf.{h,cpp}`)**
   - Opens `IntelAccelerator` (`"GVA"` API property) with video context `0x101` (`IGAccelVideoContextMedia`) and zero-copy `IOSurface` plane bindings (`'420v'` / `'x420'`).
   - Builds Gen12 `AVP_PIPE_MODE_SELECT`, `AVP_SURFACE_STATE`, `AVP_PIPE_BUF_ADDR_STATE` (33 scratch slots sized per Intel `GetAv1BufferSize` + 4-Q-context 16 KB default CDF tables + backward adaptation CDF + temporal MV & segment ID buffers), `AVP_IND_OBJ_BASE_ADDR_STATE`, `AVP_PIC_STATE`, `AVP_INTER_PRED_STATE`, `AVP_SEGMENT_STATE`, `AVP_INLOOP_FILTER_STATE`, `AVP_TILE_CODING`, and `AVP_BSD_OBJECT`.
   - Submits **1 self-contained batch buffer per tile** per Gen12 AVP hardware stateless requirement (each tile re-emits frame/picture states before `AVP_TILE_CODING` + `AVP_BSD_OBJECT`, preventing VCS0 multi-tile stalls).
3. **VideoToolbox Plugin & Auto-Loader (`Src/vt_abi.h`, `Src/xe_av1_vt.cpp`, `Src/xe_av1_register.cpp`, `Loader/xe_av1_loader.c`)**
   - Registers `'av01'` via `VTRegisterVideoDecoderWithInfo` (`VTIsHardwareAccelerated = true`, `VTRating = 500`) automatically when `VideoToolbox.framework` is mapped.
   - `XeAV1Ldr` links only `libSystem.B.dylib`, skips non-video system daemons (`WindowServer`, `loginwindow`, etc.), and lazy-`dlopen`s `XeAV1.bundle` once `VideoToolbox` is loaded.
   - `Tools/mtl_dep.py` & `Tools/install.sh` attach `@loader_path/XeAV1Ldr` cleanly to `AppleIntelTGLGraphicsMTLDriver.bundle` (using `AppleIntelTGLGraphicsMTLDriver` or `CS` when header padding is occupied), with full backup and `remove` support.
   - Respects `XEAV1_DISABLE=1`, `/Library/GPUBundles/XeAV1.disabled`, and `-xeav1off`.
4. **Lilu Kernel Companion (`Kext/kern_start.cpp`, `Kext/kern_av1_policy.hpp`)**
   - Strictly scoped `Sandbox.kext` read/executable-mmap exception (`_hook_vnode_check_open`, `_hook_file_check_mmap`) for `/Library/GPUBundles/XeAV1.bundle/...` while preserving AMFI code-signing validation and blocking writes/path traversal.
   - Publishes `XeAV1Supported`, `XeAV1SandboxSymbols`, and `XeAV1SandboxPolicy` on `IORegistryEntry::getRegistryRoot()`.

---

## Supported Codec Scope

| Feature | Support |
|---|---|
| Profile | AV1 Main Profile (`seq_profile = 0`) |
| Bit Depth | 8-bit (`'420v'` / `'420f'`) & 10-bit (`'x420'` / `'xf20'`) |
| Chroma | 4:2:0 (`subsampling_x = 1, subsampling_y = 1`) |
| Frame Types | `KEY_FRAME`, `INTER_FRAME`, `INTRA_ONLY_FRAME`, `SWITCH_FRAME`, `show_existing_frame` |
| Tools | Superblock 64x64 & 128x128, Multi-Tile, IntraBC, Super-Resolution, CDEF, Loop Restoration, SkipMode, Global Motion, Temporal MV Projection |
| Film Grain | Rejected cleanly (`apply_grain`) for caller fallback |

---

## Building

Requires macOS Xcode Command Line Tools (`clang++`, `make`, `ld`). Building `XeAV1.kext` also requires Acidanthera's `MacKernelSDK` and `Lilu` headers.

```bash
# Build dylib, bundle, auto-loader, and run CPU unit tests
make all test

# Build XeAV1.kext (provide paths to MacKernelSDK & Lilu Resources)
make kext MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources

# Package release zip, macOS .pkg installer, + SHA256SUMS
make dist MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources

# Or build only the .pkg userspace installer (stages XeAV1.bundle + XeAV1Ldr into /Library/Application Support/XeAV1)
make pkg VERSION=1.0.3

# Install userspace bundle + Metal auto-loader via GUI/CLI .pkg (or manually via Tools/install.sh)
sudo installer -pkg build/dist/XeAV1-v1.0.3-macOS.pkg -target /
# Or manual CLI install (auto-detects Software Signing / VP9 cert, or override with SIGN_IDENTITY=...):
sudo SIGN_IDENTITY="Your Signing Identity" Tools/install.sh install

# Uninstall / restore original GPU bundle files backed up under /Library/XeAV1-backup:
sudo "/Library/Application Support/XeAV1/Tools/install.sh" remove
```

### Verification Tests

- `build/test_av1_parser` — Unit tests for `av1C`, `OBU_SEQUENCE_HEADER`, 10-bit multi-tile `OBU_FRAME`, `show_existing_frame`, and `Remap_Lr_Type` loop restoration remapping.
- `build/test_kext_policy` — Unit tests for `XeAV1Policy` read/execute permissions and bundle path allowlist.
- `build/test_vt_av1` — End-to-end hardware decode through `VTDecompressionSessionCreate('av01')` covering 8-bit Keyframe (`disable_frame_end_update_cdf` inheritance), 8-bit Inter P-frame referencing DPB, `show_existing_frame`, 2x2 multi-tile `128x128`, and 10-bit `P010` `'x420'`.

---

## Proof of Concept (macOS 14.x / Intel Alder Lake-U Gen12 iGPU)

All screenshots below are window-only captures taken directly on the target Intel Gen12 Hackintosh after installing `XeAV1.kext`, `XeAV1.bundle`, and `XeAV1Ldr`:

- **YouTube `av01` Playback (Stats for Nerds — `av01.0.13M.08` itag `401`, 60fps):**

  ![YouTube AV1 Stats for Nerds](Docs/poc/youtube-av01-stats.png)

- **Google Chrome `chrome://gpu` — Video Acceleration (`Decode av1 profile main` up to `8192x8192`):**

  ![Chrome GPU Video Acceleration AV1](Docs/poc/chrome-gpu-av1.png)

- **Google Chrome `chrome://media-internals` — `VideoToolboxVideoDecoder` selected for `av1`:**

  ![Chrome Media Internals VideoToolboxVideoDecoder AV1](Docs/poc/chrome-media-internals-av1.png)

- **Kernel & Userspace Runtime (`com.abyan.XeAV1`, `XeAV1Supported = Yes`, `VTIsHardwareDecodeSupported('av01') = 1`, `IGAccelVideoContextMedia`):**

  ![Terminal XeAV1 Hardware Verification](Docs/poc/terminal-xeav1-status.png)

---

## Boot Arguments (`XeAV1.kext`)

- `-xeav1off`: Disable `XeAV1.kext` completely.
- `-xeav1dbg`: Enable debug logging.
- `-xeav1beta`: Allow loading on unsupported/beta macOS kernel versions.

---

## Credits & References

- **Intel `media-driver`** (`ThirdParty/Intel/mhw_vdbox_avp_hwcmd_g12_X.{h,cpp}`) — Gen12 AVP hardware command structures, buffer sizing rules, and default CDF layouts (MIT).
- **ctytech `arcxe`** (`Src/vt_abi.h`) — macOS `VideoToolbox` `VTRegisterVideoDecoderWithInfo` / `CMBaseVTable` ABI layout.
- **Acidanthera `Lilu` & `MacKernelSDK`** — Kernel patcher plugin framework.
- **b00t0x `WhateverXe`** — `Sandbox.kext` `mpo_vnode_check_open` / `mpo_file_check_mmap` scoped GPU bundle admission pattern.

---

## License

MIT — see [LICENSE](LICENSE).
