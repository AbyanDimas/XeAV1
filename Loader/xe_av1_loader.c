#include <dlfcn.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static volatile int g_loaded = 0;
static volatile int g_hooked = 0;

static const char *const kSkippedProcs[] = {
    "WindowServer",
    "loginwindow",
    "launchd",
    "amfid",
    "syspolicyd",
    "kernelmanagerd",
    "mds",
    "mds_stores",
    "MTLCompilerService",
    "SCNMtlCompilerService",
    "talagent",
    "coreservicesd",
    "notifyd",
    "securityd",
    "trustd",
    "Finder",
    "Dock",
    "SystemUIServer",
    "ControlCenter",
    "NotificationCenter",
};

static bool is_disabled(void) {
    const char *env = getenv("XEAV1_DISABLE");
    if (env && env[0] == '1' && env[1] == '\0') return true;
    if (access("/Library/GPUBundles/XeAV1.disabled", F_OK) == 0) return true;

    char bootargs[1024];
    memset(bootargs, 0, sizeof(bootargs));
    size_t len = sizeof(bootargs) - 1;
    if (sysctlbyname("kern.bootargs", bootargs, &len, NULL, 0) == 0) {
        if (strstr(bootargs, "-xeav1off") != NULL) return true;
    }

    const char *prog = getprogname();
    if (prog) {
        size_t count = sizeof(kSkippedProcs) / sizeof(kSkippedProcs[0]);
        for (size_t i = 0; i < count; i++) {
            if (strcmp(prog, kSkippedProcs[i]) == 0) return true;
        }
    }
    return false;
}

static void xeav1_loader_init(void);

static void try_load_bundle(void) {
    if (__sync_val_compare_and_swap(&g_loaded, 0, 1) != 0) {
        return;
    }

    if (!dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo")) {
        __sync_lock_test_and_set(&g_loaded, 0);
        return;
    }

    if (!issetugid()) {
        const char *override_path = getenv("XEAV1_BUNDLE_PATH");
        if (override_path && override_path[0] != '\0') {
            if (dlopen(override_path, RTLD_LAZY | RTLD_LOCAL) != NULL) {
                return;
            }
        }
    }

    Dl_info info;
    if (dladdr((const void *)&xeav1_loader_init, &info) != 0 && info.dli_fname) {
        const char *slash1 = strrchr(info.dli_fname, '/');
        if (slash1) {
            /* Loader lives in .../AppleIntelTGLGraphicsMTLDriver.bundle/Contents/MacOS/XeAV1Loader */
            int dir_len = (int)(slash1 - info.dli_fname);
            char sibling[PATH_MAX];
            int n = snprintf(sibling, sizeof(sibling), "%.*s/../../../XeAV1.bundle/Contents/MacOS/XeAV1",
                             dir_len, info.dli_fname);
            if (n > 0 && (size_t)n < sizeof(sibling)) {
                if (dlopen(sibling, RTLD_LAZY | RTLD_LOCAL) != NULL) {
                    return;
                }
            }
        }
    }

    dlopen("/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1", RTLD_LAZY | RTLD_LOCAL);
}

static void on_image_added(const struct mach_header *mh, intptr_t vmaddr_slide) {
    (void)vmaddr_slide;
    if (__sync_val_compare_and_swap(&g_loaded, 1, 1) != 0) {
        return;
    }
    Dl_info info;
    if (mh && dladdr((const void *)mh, &info) != 0 && info.dli_fname) {
        if (strstr(info.dli_fname, "VideoToolbox") != NULL) {
            try_load_bundle();
        }
    }
}

__attribute__((constructor))
static void xeav1_loader_init(void) {
    if (is_disabled()) return;

    try_load_bundle();
    if (__sync_val_compare_and_swap(&g_loaded, 1, 1) == 0) {
        if (__sync_val_compare_and_swap(&g_hooked, 0, 1) == 0) {
            _dyld_register_func_for_add_image(on_image_added);
        }
    }
}
