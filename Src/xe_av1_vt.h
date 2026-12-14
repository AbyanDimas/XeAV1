#pragma once
#include "vt_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

OSStatus XeAV1_CreateInstance(FourCharCode codecType, CFAllocatorRef allocator, VTVideoDecoderRef *out);
void XeAV1RegisterDecoder(void);

#ifdef __cplusplus
}
#endif
