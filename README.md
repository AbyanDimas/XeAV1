# XeAV1

Hardware-accelerated **AV1 (`'av01'`) VideoToolbox decoder** and accompanying **Lilu kernel companion (`XeAV1.kext`)** for **Intel Gen12+ (Tiger Lake / Alder Lake / Raptor Lake) iGPUs** on macOS via Apple's `AppleIntelTGLGraphics` (`IGAccelVideoContextMedia` `0x101`) AVP VDBOX pipeline.

> **Status**: Hardware decode verified in userspace on Intel UHD Graphics (`8086:46b3`, Alder Lake-U i3-1215U, macOS 14.8.9) across 8-bit Keyframes, 8-bit Inter P-frames (`LAST_FRAME` DPB reference), `show_existing_frame`, 2x2 multi-tile keyframes, and 10-bit (`P010` `'x420'`) keyframes directly into zero-copy `IOSurface`-backed `CVPixelBufferRef`.  
> Process-wide sandbox injection (`XeAV1.kext` / `XeAV1.bundle`) builds cleanly and is ready for integration testing.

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
3. **VideoToolbox Plugin (`Src/vt_abi.h`, `Src/xe_av1_vt.cpp`, `Src/xe_av1_register.cpp`)**
   - Registers `'av01'` via `VTRegisterVideoDecoderWithInfo` (`VTIsHardwareAccelerated = true`, `VTRating = 500`) automatically at load time (or via `_dyld_register_func_for_add_image` when `VideoToolbox.framework` is mapped).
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
# Build dylib, bundle, and run CPU unit tests
make all test

# Build XeAV1.kext (provide paths to MacKernelSDK & Lilu Resources)
make kext MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources

# Package release zip + SHA256SUMS
make dist MACKERNELSDK=/path/to/MacKernelSDK LILU_RES=/path/to/Lilu.kext/Contents/Resources
```

### Verification Tests

- `build/test_av1_parser` — Unit tests for `av1C`, `OBU_SEQUENCE_HEADER`, 10-bit multi-tile `OBU_FRAME`, and `show_existing_frame`.
- `build/test_kext_policy` — Unit tests for `XeAV1Policy` read/execute permissions and bundle path allowlist.
- `build/test_vt_av1` — End-to-end hardware decode through `VTDecompressionSessionCreate('av01')` covering 8-bit Keyframe, 8-bit Inter P-frame referencing DPB, `show_existing_frame`, 2x2 multi-tile `128x128`, and 10-bit `P010` `'x420'`.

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
