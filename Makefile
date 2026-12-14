CXX          ?= clang++
MKDIR        := mkdir -p
BUILD        := build
VERSION      ?= 1.0.0

MACKERNELSDK ?= deps/MacKernelSDK
LILU_RES     ?= deps/Lilu

CXXFLAGS := -std=c++17 -O2 -arch x86_64 -mmacosx-version-min=13.0 \
            -Wall -Wextra -Wno-unused-parameter -fPIC -MMD -MP \
            -ISrc -IThirdParty/Intel

LDFLAGS  := -arch x86_64 -mmacosx-version-min=13.0 \
            -F/System/Library/PrivateFrameworks \
            -framework VideoToolbox -framework CoreMedia \
            -framework CoreVideo -framework IOSurface \
            -framework CoreFoundation -framework IOKit \
            -framework IOAccelerator

LIB_SRCS := ThirdParty/Intel/mhw_vdbox_avp_hwcmd_g12_X.cpp \
            Src/av1_cdf.cpp \
            Src/av1_parser.cpp \
            Src/avp_hw.cpp \
            Src/xe_av1_vt.cpp \
            Src/xe_av1_register.cpp

LIB_OBJS := $(patsubst %.cpp,$(BUILD)/%.o,$(LIB_SRCS))
DEPS     := $(LIB_OBJS:.o=.d)
DYLIB    := $(BUILD)/XeAV1.dylib
BUNDLE   := $(BUILD)/XeAV1.bundle
LOADER   := $(BUILD)/XeAV1Ldr
KEXT     := $(BUILD)/XeAV1.kext
TEST_BIN := $(BUILD)/test_av1_parser $(BUILD)/test_vt_av1 $(BUILD)/test_kext_policy

KEXT_CXXFLAGS := -arch x86_64 -std=c++17 -O2 -g -fapple-kext -fno-exceptions -fno-rtti \
                 -fno-stack-protector -fno-builtin -fno-asynchronous-unwind-tables \
                 -mno-red-zone -nostdinc -mmacosx-version-min=10.6 \
                 -DKERNEL -DKERNEL_PRIVATE -D__APPLE__ -D__MACH__ \
                 -DAPPLE_KEXT_ASSERTIONS=1 -DDRIVER_PRIVATE -DAPPLE -DNeXT \
                 -DPRODUCT_NAME=XeAV1 -DMODULE_VERSION=$(VERSION) \
                 -fno-common -fasm-blocks -mmmx -msse -msse2 -msse3 -mssse3 \
                 -mfpmath=sse -ftree-vectorize -fno-non-call-exceptions \
                 -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations \
                 -I$(MACKERNELSDK)/Headers -I$(LILU_RES) -IKext

.PHONY: all lib bundle loader kext tests test clean dist pkg

all: lib bundle loader tests

lib: $(DYLIB)

bundle: $(BUNDLE)/Contents/MacOS/XeAV1 $(BUNDLE)/Contents/Info.plist

loader: $(LOADER)

kext: $(KEXT)/Contents/MacOS/XeAV1 $(KEXT)/Contents/Info.plist

tests: $(TEST_BIN)

test: tests
	./$(BUILD)/test_av1_parser
	./$(BUILD)/test_kext_policy

-include $(DEPS)

$(BUILD)/%.o: %.cpp
	@$(MKDIR) $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(DYLIB): $(LIB_OBJS)
	$(CXX) -dynamiclib -install_name @rpath/XeAV1.dylib $(LDFLAGS) $(LIB_OBJS) -o $@

$(BUNDLE)/Contents/MacOS/XeAV1: $(LIB_OBJS)
	@$(MKDIR) $(dir $@)
	$(CXX) -bundle $(LDFLAGS) $(LIB_OBJS) -o $@

$(BUNDLE)/Contents/Info.plist: Bundle/Info.plist
	@$(MKDIR) $(dir $@)
	cp $< $@

$(LOADER): Loader/xe_av1_loader.c
	@$(MKDIR) $(dir $@)
	$(CC) -O2 -arch x86_64 -mmacosx-version-min=13.0 -Wall -Wextra -Werror \
		-dynamiclib -install_name @loader_path/XeAV1Ldr -headerpad_max_install_names \
		$< -o $@

$(BUILD)/Kext/kern_start.o: Kext/kern_start.cpp Kext/kern_av1_policy.hpp
	@$(MKDIR) $(dir $@)
	$(CXX) $(KEXT_CXXFLAGS) -c $< -o $@

$(BUILD)/Kext/plugin_start.o: $(LILU_RES)/Library/plugin_start.cpp
	@$(MKDIR) $(dir $@)
	$(CXX) $(KEXT_CXXFLAGS) -c $< -o $@

$(KEXT)/Contents/MacOS/XeAV1: $(BUILD)/Kext/kern_start.o $(BUILD)/Kext/plugin_start.o
	@$(MKDIR) $(dir $@)
	ld -arch x86_64 -kext -undefined dynamic_lookup -no_fixup_chains -macos_version_min 10.6 \
		-o $@ $(BUILD)/Kext/kern_start.o $(BUILD)/Kext/plugin_start.o \
		$(MACKERNELSDK)/Library/x86_64/libkmod.a
	strip -S $@

$(KEXT)/Contents/Info.plist: Kext/Info.plist
	@$(MKDIR) $(dir $@)
	cp $< $@

$(BUILD)/test_av1_parser: Tests/test_av1_parser.cpp $(BUILD)/Src/av1_parser.o
	$(CXX) $(CXXFLAGS) -arch x86_64 -mmacosx-version-min=13.0 $^ -o $@

$(BUILD)/test_kext_policy: Tests/test_kext_policy.cpp Kext/kern_av1_policy.hpp
	$(CXX) $(CXXFLAGS) -arch x86_64 -mmacosx-version-min=13.0 Tests/test_kext_policy.cpp -o $@

$(BUILD)/test_vt_av1: Tests/test_vt_av1.cpp Tests/test_vectors.h Src/xe_av1_vt.h $(DYLIB)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -Wl,-rpath,@executable_path Tests/test_vt_av1.cpp $(DYLIB) -o $@

pkg: bundle loader
	VERSION=$(VERSION) BUILD_DIR=$(BUILD) OUT_DIR=$(BUILD)/dist bash Tools/build_pkg.sh

dist: all kext pkg
	@$(MKDIR) $(BUILD)/dist/XeAV1-v$(VERSION)/Tools
	cp -R $(KEXT) $(BUILD)/dist/XeAV1-v$(VERSION)/
	cp -R $(BUNDLE) $(BUILD)/dist/XeAV1-v$(VERSION)/
	cp $(DYLIB) $(BUILD)/dist/XeAV1-v$(VERSION)/
	cp $(LOADER) $(BUILD)/dist/XeAV1-v$(VERSION)/
	cp Tools/install.sh Tools/mtl_dep.py $(BUILD)/dist/XeAV1-v$(VERSION)/Tools/
	cp README.md LICENSE $(BUILD)/dist/XeAV1-v$(VERSION)/
	cd $(BUILD)/dist && zip -ry -q XeAV1-v$(VERSION)-macOS.zip XeAV1-v$(VERSION)
	cd $(BUILD)/dist && shasum -a 256 XeAV1-v$(VERSION)-macOS.zip XeAV1-v$(VERSION)-macOS.pkg > SHA256SUMS

clean:
	rm -rf $(BUILD)
