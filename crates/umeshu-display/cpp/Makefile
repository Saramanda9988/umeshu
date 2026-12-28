ifeq ($(origin CXX),default)
CXX := $(if $(filter Darwin,$(shell uname -s)),clang++,c++)
endif
OUT := ../../../target/display-cpp
LIB := libumeshu_display_vk_layer.dylib
SOURCES := umeshu_vk_layer.cpp umeshu_vk_display_core.cpp
HEADERS := damage_regions.hpp umeshu_vk_display_core.hpp ../include/umeshu_display.h $(wildcard ../shaders/*_spv.h)
HEADER_DIRS := $(addsuffix /include,$(VULKAN_SDK) /opt/homebrew /usr/local /usr)
INCLUDE := $(firstword $(foreach dir,$(HEADER_DIRS),\
    $(if $(and $(wildcard $(dir)/vulkan/vulkan.h),$(wildcard $(dir)/vulkan/vk_layer.h)),$(dir))))
FLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -fPIC -fvisibility=hidden -I../include -I../shaders $(addprefix -I,$(INCLUDE))
ifeq ($(USE_RUST_DISPLAY),1)
RUST_LIB_DIR ?= ../../../target/release
RUST := -DUMESHU_HAS_RUST_DISPLAY -L$(RUST_LIB_DIR) -lumeshu_display
endif

.PHONY: macos-layer host-test clean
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

host-test: $(SOURCES) $(HEADERS) test_vk_layer.cpp $(TEST_HEADERS) | $(OUT)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(TEST_FLAGS) $(FLAGS) -pthread $(SOURCES) test_vk_layer.cpp $(RUST) $(LDFLAGS) -o $(OUT)/test_vk_layer
	cd $(OUT) && ./test_vk_layer

clean:
	$(RM) $(OUT)/$(LIB) $(OUT)/umeshu_display_layer.json $(OUT)/test_vk_layer
	$(RM) $(OUT)/mock/vulkan/vulkan.h $(OUT)/mock/vulkan/vk_layer.h
