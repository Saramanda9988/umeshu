ifeq ($(origin CXX),default)
CXX := $(if $(filter Darwin,$(shell uname -s)),clang++,c++)
endif
OUT := ../../../target/display-cpp
LIB := libumeshu_display_vk_layer.dylib
SOURCES := umeshu_vk_layer.cpp umeshu_vk_display_core.cpp
HEADERS := damage_regions.hpp frame_pacer.hpp macos_frame_sender.hpp macos_host_present.hpp umeshu_vk_display_core.hpp \
           ../include/umeshu_display.h ../include/adaptive_passthrough.hpp \
           ../../umeshu-protocol/include/umeshu_protocol.h ../../umeshu-protocol/include/umeshu_diagnostic.h \
           ../../umeshu-protocol/include/umeshu_diagnostic_unix.h $(wildcard ../shaders/*_spv.h)
HEADER_DIRS := $(addsuffix /include,$(VULKAN_SDK) /opt/homebrew /usr/local /usr)
INCLUDE := $(firstword $(foreach dir,$(HEADER_DIRS),\
    $(if $(and $(wildcard $(dir)/vulkan/vulkan.h),$(wildcard $(dir)/vulkan/vk_layer.h)),$(dir))))
FLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -I../include -I../shaders -I../../umeshu-protocol/include $(addprefix -I,$(INCLUDE))
ifeq ($(USE_RUST_DISPLAY),1)
macos-layer: RUST_LIB_DIR ?= ../../../target/release
RUST = -DUMESHU_HAS_RUST_DISPLAY -L$(RUST_LIB_DIR) -lumeshu_display
endif

.PHONY: macos-layer host-test host-test-rust clean
macos-layer: $(SOURCES) $(HEADERS) umeshu_display_layer.json | $(OUT)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(FLAGS) -shared -install_name @rpath/$(LIB) $(SOURCES) $(RUST) $(LDFLAGS) -o $(OUT)/$(LIB)
	cp umeshu_display_layer.json $(OUT)/

$(OUT):
	mkdir -p $@

# The test-only declarations are never on the layer library's include path.
ifeq ($(INCLUDE),)
TEST_HEADERS := $(OUT)/mock/vulkan/vulkan.h
TEST_FLAGS := -I$(OUT)/mock
$(TEST_HEADERS): test_vk_layer.cpp | $(OUT)
	mkdir -p $(@D)
	sed -n '/^\/\/ BEGIN MOCK HEADER$$/,/^\/\/ END MOCK HEADER$$/p' $< > $@
	printf '#include "vulkan.h"\n' > $(@D)/vk_layer.h
endif

TEST_BUILD = $(CXX) $(CPPFLAGS) $(CXXFLAGS) $(TEST_FLAGS) $(FLAGS) -pthread $(SOURCES) test_vk_layer.cpp
host-test host-test-rust: $(SOURCES) $(HEADERS) test_vk_layer.cpp $(TEST_HEADERS) | $(OUT)

host-test: test_frame_sender.cpp
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(FLAGS) -pthread test_frame_sender.cpp $(LDFLAGS) -o $(OUT)/test_frame_sender
	$(OUT)/test_frame_sender
	$(TEST_BUILD) $(LDFLAGS) -o $(OUT)/test_vk_layer
	cd $(OUT) && ./test_vk_layer

ifeq ($(shell uname -s),Darwin)
TEST_LIB := libumeshu_display.dylib
TEST_RPATH := @executable_path/rust
else
TEST_LIB := libumeshu_display.so
TEST_RPATH := $$ORIGIN/rust
endif

# Cargo's Darwin install name can be absolute. Relocate a private copy so
# running the test never changes Cargo artifacts or loads a stale deps build.
host-test-rust: RUST_LIB_DIR ?= ../../../target/debug
host-test-rust:
	mkdir -p $(OUT)/rust
	cp "$(RUST_LIB_DIR)/$(TEST_LIB)" $(OUT)/rust/
ifeq ($(shell uname -s),Darwin)
	install_name_tool -id @rpath/$(TEST_LIB) $(OUT)/rust/$(TEST_LIB)
	codesign --force --sign - $(OUT)/rust/$(TEST_LIB)
endif
	$(TEST_BUILD) -DUMESHU_HAS_RUST_DISPLAY -L$(OUT)/rust -lumeshu_display \
	    -Wl,-rpath,'$(TEST_RPATH)' $(LDFLAGS) -o $(OUT)/test_vk_layer_rust
	cd $(OUT) && ./test_vk_layer_rust

clean:
	$(RM) $(OUT)/$(LIB) $(OUT)/umeshu_display_layer.json $(OUT)/test_vk_layer
	$(RM) $(OUT)/test_frame_sender $(OUT)/test_vk_layer_rust $(OUT)/rust/$(TEST_LIB)
	$(RM) $(OUT)/mock/vulkan/vulkan.h $(OUT)/mock/vulkan/vk_layer.h
