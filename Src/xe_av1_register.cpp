#include "xe_av1_vt.h"

#include <atomic>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace {

std::atomic<bool> g_registered{false};
std::atomic<bool> g_hook_installed{false};

bool isDisabledByEnvironment() {
    const char *env = getenv("XEAV1_DISABLE");
    if (env && env[0] == '1' && env[1] == '\0') return true;
    if (access("/Library/GPUBundles/XeAV1.disabled", F_OK) == 0) return true;

    char bootargs[1024] = {};
    size_t len = sizeof(bootargs) - 1;
    if (sysctlbyname("kern.bootargs", bootargs, &len, nullptr, 0) == 0) {
        if (strstr(bootargs, "-xeav1off") != nullptr) return true;
    }
    return false;
}

void tryRegisterNow() {
    if (g_registered.load(std::memory_order_acquire)) return;

    using FnType = OSStatus (*)(FourCharCode, CFDictionaryRef, VTVideoDecoderFactory);
    FnType fn = (FnType)dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo");
    if (!fn) return;

    bool expected = false;
    if (!g_registered.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    int32_t rating = 500;
    CFNumberRef cf_rating = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &rating);
    CFMutableDictionaryRef info = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(info, CFSTR("VTIsHardwareAccelerated"), kCFBooleanTrue);
    CFDictionarySetValue(info, CFSTR("VTRating"), cf_rating);
    CFDictionarySetValue(info, CFSTR("DecoderName"), CFSTR("XeAV1 AVP Hardware Decoder"));
    CFDictionarySetValue(info, CFSTR("CMClassImplementationID"), CFSTR("com.abyan.XeAV1.av01"));

    OSStatus st = fn('av01', info, XeAV1_CreateInstance);
    CFRelease(info);
    CFRelease(cf_rating);

    if (st != noErr) {
        g_registered.store(false, std::memory_order_release);
    }
}

void onImageAdded(const struct mach_header *, intptr_t) {
    if (!g_registered.load(std::memory_order_acquire)) {
        tryRegisterNow();
    }
}

} // namespace

extern "C" void XeAV1RegisterDecoder(void) {
    if (isDisabledByEnvironment()) return;
    tryRegisterNow();
    if (!g_registered.load(std::memory_order_acquire)) {
        bool expected = false;
        if (g_hook_installed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            _dyld_register_func_for_add_image(onImageAdded);
        }
    }
}

__attribute__((constructor))
static void xeav1AutoInit(void) {
    XeAV1RegisterDecoder();
}
