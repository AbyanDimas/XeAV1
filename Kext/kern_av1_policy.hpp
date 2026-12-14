#pragma once
#include <stddef.h>
#include <stdint.h>

namespace XeAV1Policy {

// Minimal fcntl.h / mman.h flags kept SDK-independent for both kernel and unit tests.
constexpr int kFRead = 0x0001;
constexpr int kFWrite = 0x0002;
constexpr int kProtExec = 0x04;
constexpr int kProtWrite = 0x02;

inline bool isReadOnlyOpen(int mode) {
    return (mode & kFRead) != 0 && (mode & kFWrite) == 0;
}

inline bool isExecuteMap(int prot) {
    return (prot & kProtExec) != 0 && (prot & kProtWrite) == 0;
}

inline bool strEquals(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (*a != *b) return false;
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

inline bool hasAllowedTargetPath(const char *path, bool executable) {
    if (!path) return false;
    static const char *const kAllowedExec[] = {
        "/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1",
        "/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1.dylib",
    };
    static const char *const kAllowedRead[] = {
        "/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1",
        "/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1.dylib",
        "/Library/GPUBundles/XeAV1.bundle/Contents/Info.plist",
        "/Library/GPUBundles/XeAV1.disabled",
    };
    if (executable) {
        for (size_t i = 0; i < sizeof(kAllowedExec) / sizeof(kAllowedExec[0]); i++) {
            if (strEquals(path, kAllowedExec[i])) return true;
        }
        return false;
    }
    for (size_t i = 0; i < sizeof(kAllowedRead) / sizeof(kAllowedRead[0]); i++) {
        if (strEquals(path, kAllowedRead[i])) return true;
    }
    return false;
}

} // namespace XeAV1Policy
