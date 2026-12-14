#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <IOKit/IORegistryEntry.h>
#include <libkern/OSAtomic.h>
#include <string.h>

#include "kern_av1_policy.hpp"

namespace {

const char *kSandboxPaths[] = {
    "/System/Library/Extensions/Sandbox.kext/Contents/MacOS/Sandbox"
};

KernelPatcher::KextInfo kSandboxInfo {
    "com.apple.security.sandbox",
    kSandboxPaths,
    arrsize(kSandboxPaths),
    {true},
    {},
    KernelPatcher::KextInfo::Unloaded
};

void *(*fnCurrentProc)() = nullptr;
void *(*fnFileVnode)(void *) = nullptr;
int (*fnGetPath)(void *, char *, int *) = nullptr;
int (*fnCsValid)(void *) = nullptr;

using VnodeCheckOpenFn = int (*)(void *, void *, void *, int);
using FileCheckMmapFn = int (*)(void *, void *, void *, int, int, uint64_t, int *);

VnodeCheckOpenFn origOpen = nullptr;
FileCheckMmapFn origMap = nullptr;

bool gSymbolsReady = false;
bool gPolicyReady = false;
volatile SInt32 gOpenGrants = 0;
volatile SInt32 gMapGrants = 0;

bool knownOS() {
    const auto v = getKernelVersion();
    return v >= KernelVersion::BigSur && v <= KernelVersion::Tahoe;
}

bool shouldAdmitVnode(void *vnode, bool executable) {
    if (!gPolicyReady || !vnode || !fnGetPath || !fnCurrentProc) return false;
    char path[1024];
    int len = sizeof(path);
    if (fnGetPath(vnode, path, &len) != 0) return false;
    if (!XeAV1Policy::hasAllowedTargetPath(path, executable)) return false;

    void *proc = fnCurrentProc();
    if (!proc) return false;
    if (fnCsValid && fnCsValid(proc) == 0) return false;
    return true;
}

int hookedVnodeCheckOpen(void *cred, void *vnode, void *label, int mode) {
    const int res = origOpen(cred, vnode, label, mode);
    if (res == 1 && XeAV1Policy::isReadOnlyOpen(mode) && shouldAdmitVnode(vnode, false)) {
        if (OSIncrementAtomic(&gOpenGrants) < 4) {
            SYSLOG("xeav1", "admitted read open for XeAV1 bundle");
        }
        return 0;
    }
    return res;
}

int hookedFileCheckMmap(void *cred, void *file, void *label, int prot, int flags, uint64_t offset, int *maxprot) {
    const int res = origMap(cred, file, label, prot, flags, offset, maxprot);
    if (res == 1 && XeAV1Policy::isExecuteMap(prot) && fnFileVnode && shouldAdmitVnode(fnFileVnode(file), true)) {
        if (OSIncrementAtomic(&gMapGrants) < 4) {
            SYSLOG("xeav1", "admitted exec mmap for XeAV1 bundle");
        }
        return 0;
    }
    return res;
}

void onPatcherReady(void *, KernelPatcher &kp) {
    if (!knownOS()) return;
    fnCurrentProc = reinterpret_cast<decltype(fnCurrentProc)>(kp.solveSymbol(KernelPatcher::KernelID, "_current_proc"));
    kp.clearError();
    fnFileVnode = reinterpret_cast<decltype(fnFileVnode)>(kp.solveSymbol(KernelPatcher::KernelID, "_fg_get_vnode"));
    kp.clearError();
    fnGetPath = reinterpret_cast<decltype(fnGetPath)>(kp.solveSymbol(KernelPatcher::KernelID, "_vn_getpath"));
    kp.clearError();
    fnCsValid = reinterpret_cast<decltype(fnCsValid)>(kp.solveSymbol(KernelPatcher::KernelID, "_cs_valid"));
    kp.clearError();

    gSymbolsReady = (fnCurrentProc != nullptr && fnFileVnode != nullptr && fnGetPath != nullptr);
    if (auto *root = IORegistryEntry::getRegistryRoot()) {
        root->setProperty("XeAV1Supported", true);
        root->setProperty("XeAV1SandboxSymbols", gSymbolsReady);
    }
}

void onKextLoaded(void *, KernelPatcher &kp, size_t index, mach_vm_address_t address, size_t size) {
    if (index != kSandboxInfo.loadIndex) return;
    if (!gSymbolsReady) return;

    char force_sandbox[16] = {};
    const bool force = PE_parse_boot_argn("-xeav1sandbox", force_sandbox, sizeof(force_sandbox));
    if (!force) {
        if (auto *root = IORegistryEntry::getRegistryRoot()) {
            if (root->getProperty("WhateverXeGraphicsABI") != nullptr ||
                root->getProperty("WhateverXeDataAccessSymbols") != nullptr) {
                root->setProperty("XeAV1SandboxPolicy", false);
                root->setProperty("XeAV1SandboxDeferredToWhateverXe", true);
                SYSLOG("xeav1", "WhateverXe detected; deferring Sandbox hook to WhateverXe");
                return;
            }
        }
    }

    const auto openSym = kp.solveSymbol<mach_vm_address_t>(index, "_hook_vnode_check_open", address, size);
    kp.clearError();
    const auto mapSym = kp.solveSymbol<mach_vm_address_t>(index, "_hook_file_check_mmap", address, size);
    kp.clearError();

    static const uint8_t kOpenPrefix[] {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x81,0xec};
    static const uint8_t kMapPrefix[] {0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x53,0x48,0x81,0xec};
    const bool validPrologues = size >= 32 &&
        openSym >= address && mapSym >= address &&
        openSym - address <= size - 32 && mapSym - address <= size - 32 &&
        memcmp(reinterpret_cast<const void *>(openSym), kOpenPrefix, sizeof(kOpenPrefix)) == 0 &&
        memcmp(reinterpret_cast<const void *>(mapSym), kMapPrefix, sizeof(kMapPrefix)) == 0;

    if (validPrologues) {
        KernelPatcher::RouteRequest routes[] {
            {"_hook_vnode_check_open", hookedVnodeCheckOpen, origOpen},
            {"_hook_file_check_mmap", hookedFileCheckMmap, origMap},
        };
        gPolicyReady = kp.routeMultiple(index, routes, arrsize(routes), address, size);
        kp.clearError();
    }

    if (auto *root = IORegistryEntry::getRegistryRoot()) {
        root->setProperty("XeAV1SandboxPolicy", gPolicyReady);
    }
    SYSLOG("xeav1", "Sandbox bundle policy ready=%d", gPolicyReady);
}

void initXeAV1Kext() {
    if (!knownOS()) {
        DBGLOG("xeav1", "Unsupported kernel version for XeAV1 sandbox policy");
        return;
    }
    lilu.onPatcherLoadForce(onPatcherReady);
    lilu.onKextLoadForce(&kSandboxInfo, 1, onKextLoaded);
}

} // namespace

static const char *bootargOff[] { "-xeav1off" };
static const char *bootargDebug[] { "-xeav1dbg" };
static const char *bootargBeta[] { "-xeav1beta" };

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff,
    arrsize(bootargOff),
    bootargDebug,
    arrsize(bootargDebug),
    bootargBeta,
    arrsize(bootargBeta),
    KernelVersion::BigSur,
    KernelVersion::Tahoe,
    []() {
        initXeAV1Kext();
    }
};

extern "C" {
extern kern_return_t _start(kmod_info_t *, void *);
extern kern_return_t _stop(kmod_info_t *, void *);
extern kern_return_t XeAV1_kern_start(kmod_info_t *, void *);
extern kern_return_t XeAV1_kern_stop(kmod_info_t *, void *);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(com.abyan.XeAV1, "1.0.0", _start, _stop)
__attribute__((visibility("hidden"))) kmod_start_func_t *_realmain = XeAV1_kern_start;
__attribute__((visibility("hidden"))) kmod_stop_func_t *_antimain = XeAV1_kern_stop;
__attribute__((visibility("hidden"))) int _kext_apple_cc = __APPLE_CC__;
}
