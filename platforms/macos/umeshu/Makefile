ROOT := ../../..
OUT := $(ROOT)/target/macos-platform
CRATES := $(ROOT)/crates
DISPLAY := $(CRATES)/umeshu-display
FW := $(OUT)/UmeshuRuntime.framework
VERSION := $(FW)/Versions/A
APP := $(OUT)/UmeshuPlayer.app
CONTENTS := $(APP)/Contents
BIN := $(CONTENTS)/MacOS
LAYER := $(CONTENTS)/Resources/runtime/display
CARGO_FLAGS := $(if $(filter 1,$(RELEASE)),--release)
RUST := $(OUT)/cargo/$(if $(CARGO_FLAGS),release,debug)
LIBS := libumeshu_host.dylib libumeshu_display.dylib
HEADERS := $(CRATES)/umeshu-host/include/umeshu_host.h $(DISPLAY)/include/umeshu_display.h \
           $(CRATES)/umeshu-protocol/include/umeshu_protocol.h
CXX := clang++
FLAGS := -std=c++17 -fobjc-arc -Wall -Wextra -Werror -O2 -fvisibility=hidden \
         -I$(ROOT)/platforms/android/umeshu/src/main/cpp/host
NATIVE := -DUMESHU_MACOS_INTERNAL -Iinclude $(addprefix -I,$(dir $(HEADERS))) \
          src/umeshu_macos_compositor.mm src/umeshu_macos_host.mm -L$(OUT) -lumeshu_host -lumeshu_display
SYSTEM := -framework AppKit -framework QuartzCore -framework Metal -framework IOSurface \
          -framework CoreGraphics -framework Foundation
LINK := -F$(OUT) -framework UmeshuRuntime $(SYSTEM)
CODESIGN ?= codesign
CODESIGN_IDENTITY ?= -
CODESIGN_ID := $(strip $(CODESIGN_IDENTITY))
ifeq ($(CODESIGN_ID),)
CODESIGN_ID := -
endif
SIGN := $(CODESIGN) --force --sign "$(CODESIGN_ID)"
ifeq ($(CODESIGN_ID),-)
SIGN_EXEC := $(SIGN)
else
SIGN_EXEC := $(SIGN) --options runtime
endif
export MACOSX_DEPLOYMENT_TARGET := 14.0
export CARGO_TARGET_DIR := $(abspath $(OUT)/cargo)
# Stripping Mach-O symbols can misalign __LINKEDIT in Rust proc-macro dylibs.
export CARGO_PROFILE_RELEASE_STRIP := none

.PHONY: rust-libs framework player-app host-test clean

player-app: framework
	cargo build --locked -p umeshu-cli $(CARGO_FLAGS)
	mkdir -p $(BIN) $(CONTENTS)/Frameworks $(LAYER)
	cp Info.plist.in $(CONTENTS)/Info.plist
	# Replacing a previously mapped signed image in place can leave stale
	# signature pages on Apple Silicon. Stage fresh inodes on every build.
	ditto $(FW) $(CONTENTS)/Frameworks/UmeshuRuntime.framework
	install -m 755 $(addprefix $(OUT)/,$(LIBS)) $(CONTENTS)/Frameworks/
	install -m 755 $(RUST)/umeshu-backend $(BIN)/
	$(CXX) $(FLAGS) src/umeshu_player_main.mm $(LINK) -Wl,-rpath,@executable_path/../Frameworks -o $(BIN)/umeshu-player
	$(MAKE) -C $(DISPLAY)/cpp macos-layer USE_RUST_DISPLAY=1 RUST_LIB_DIR=$(abspath $(OUT)) \
	    OUT=$(abspath $(LAYER)) LDFLAGS=-Wl,-rpath,@loader_path/../../../Frameworks
	$(SIGN) $(LAYER)/libumeshu_display_vk_layer.dylib
	$(SIGN_EXEC) $(BIN)/umeshu-backend
	$(SIGN_EXEC) --entitlements entitlements.plist $(APP)

rust-libs:
	cargo build --locked -p umeshu-host -p umeshu-display $(CARGO_FLAGS)
	for lib in $(LIBS); do \
	    install -m 755 $(RUST)/$$lib $(OUT)/$$lib && \
	    install_name_tool -id @rpath/$$lib $(OUT)/$$lib && \
	    $(SIGN) $(OUT)/$$lib || exit 1; \
	done

framework: rust-libs
	mkdir -p $(VERSION)/Headers $(VERSION)/Modules $(VERSION)/Resources
	cp $(HEADERS) $(VERSION)/Headers/
	sed '/^#ifdef UMESHU_MACOS_INTERNAL/,/^#endif/d' include/umeshu_macos.h > $(VERSION)/Headers/umeshu_macos.h
	cp module.modulemap $(VERSION)/Modules/
	sed -e 's/io.umeshu.player/io.umeshu.runtime/' -e 's/umeshu-player/UmeshuRuntime/' \
	    -e 's/UmeshuPlayer/UmeshuRuntime/' -e 's/APPL/FMWK/' -e '/NSPrincipalClass/d' \
	    Info.plist.in > $(VERSION)/Resources/Info.plist
	ln -sfn A $(FW)/Versions/Current
	for item in Headers Modules Resources UmeshuRuntime; do ln -sfn Versions/Current/$$item $(FW)/$$item; done
	$(CXX) $(FLAGS) -dynamiclib $(NATIVE) $(SYSTEM) -Wl,-rpath,@loader_path/../../.. \
	    -install_name @rpath/UmeshuRuntime.framework/Versions/A/UmeshuRuntime -o $(VERSION)/UmeshuRuntime
	$(SIGN) $(FW)

host-test: player-app
	$(CXX) $(FLAGS) -DUMESHU_MACOS_TEST $(NATIVE) tests/test_macos_host.mm $(SYSTEM) -Wl,-rpath,@executable_path -o $(OUT)/test_macos_host
	$(OUT)/test_macos_host
	$(BIN)/umeshu-player --self-test
	$(BIN)/umeshu-player --help
	@if test -f "$(ROOT)/upstream/wine/configure.ac"; then \
	    python3 "$(ROOT)/tests/macos-host/run.py" --framework-dir "$(abspath $(OUT))" --skip-if-restricted; \
	else echo "Skipping native macdrv integration (Wine submodule unavailable)"; fi

clean:
	$(RM) -r $(OUT)
