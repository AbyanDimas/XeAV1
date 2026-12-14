#include "../Kext/kern_av1_policy.hpp"
#include <assert.h>
#include <stdio.h>

using namespace XeAV1Policy;

int main() {
    assert(isReadOnlyOpen(kFRead));
    assert(!isReadOnlyOpen(kFRead | kFWrite));
    assert(!isReadOnlyOpen(kFWrite));
    assert(!isReadOnlyOpen(0));

    assert(isExecuteMap(kProtExec));
    assert(isExecuteMap(kProtExec | 0x01));
    assert(!isExecuteMap(kProtExec | kProtWrite));
    assert(!isExecuteMap(0x01));

    assert(hasAllowedTargetPath("/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1", true));
    assert(hasAllowedTargetPath("/Library/GPUBundles/XeAV1.bundle/Contents/MacOS/XeAV1.dylib", true));
    assert(!hasAllowedTargetPath("/Library/GPUBundles/XeAV1.bundle/Contents/Info.plist", true));
    assert(hasAllowedTargetPath("/Library/GPUBundles/XeAV1.bundle/Contents/Info.plist", false));
    assert(hasAllowedTargetPath("/Library/GPUBundles/XeAV1.disabled", false));
    assert(!hasAllowedTargetPath("/Library/GPUBundles/XeAV1.bundle/../evil.dylib", true));
    assert(!hasAllowedTargetPath("/etc/passwd", false));

    printf("PASS: test_kext_policy all assertions succeeded\n");
    return 0;
}
