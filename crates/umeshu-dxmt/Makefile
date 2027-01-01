CC       ?= cc
CXX      ?= c++
CC_X86   ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
OUT_DIR  ?= ../../target/dxmt-native

DXMT_DIR ?= ../../target/macos-runtime/dxmt

COMMON_CFLAGS   := -std=c11 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -Iinclude -Ipe
COMMON_CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude -Iunix

UNIX_OBJS := $(patsubst unix/%.cpp,$(OUT_DIR)/%.o,$(filter-out %mock.cpp,$(wildcard unix/*.cpp)))
TEST_OBJS := $(filter-out $(OUT_DIR)/unix_dispatch.o,$(UNIX_OBJS)) $(OUT_DIR)/test_dispatch.o \
             $(patsubst unix/%.cpp,$(OUT_DIR)/%.o,$(wildcard unix/*mock.cpp))
PE_OBJS := $(patsubst pe/%.c,$(OUT_DIR)/%.o,pe/proxy_common.c $(wildcard pe/*_proxy.c))
HEADERS := $(wildcard include/*.h unix/*.hpp pe/*.h tests/*.h \
    ../umeshu-guest/include/*.h ../umeshu-guest/include/*.hpp \
    ../umeshu-display/cpp/macos_frame_sender.hpp ../umeshu-display/cpp/frame_pacer.hpp \
    ../umeshu-protocol/include/umeshu_protocol.h ../../upstream/dxmt/src/winemetal/umeshu_wsi.h)
COM_TESTS := test_com_proxy_e2e test_com_d3d10_e2e test_com_d3d9_e2e test_com_d3d8_e2e
TESTS := test_abi_layout test_native_backend test_host_present_e2e $(COM_TESTS)
LIBS := -lpthread -ldl
COMMON_CXXFLAGS += -fPIC -fvisibility=hidden
# The host presentation test resolves its mock Wine driver via dlsym(RTLD_DEFAULT, ...).
ifeq ($(shell uname -s),Darwin)
HOST_PRESENT_EXPORTS := -Wl,-export_dynamic
else
HOST_PRESENT_EXPORTS := -Wl,--export-dynamic
endif

.PHONY: all host-test native-test gpu-test unix-dylib pe-x86 clean
all: host-test

$(OUT_DIR):
	mkdir -p "$@"

$(OUT_DIR)/%.o: unix/%.cpp $(HEADERS) | $(OUT_DIR)
	$(CXX) $(COMMON_CXXFLAGS) -c "$<" -o "$@"

$(OUT_DIR)/test_dispatch.o: unix/unix_dispatch.cpp $(HEADERS) | $(OUT_DIR)
	$(CXX) $(COMMON_CXXFLAGS) -DUMESHU_DXMT_HOST_TEST -c "$<" -o "$@"

# d3d8.dll and d3d9.dll independently export DebugSetMute on Windows.
$(OUT_DIR)/d3d8_proxy.o: COMMON_CFLAGS += -DDebugSetMute=DebugSetMute8
$(OUT_DIR)/%.o: pe/%.c $(HEADERS) | $(OUT_DIR)
	$(CC) $(COMMON_CFLAGS) -DUMESHU_DXMT_HOST_TEST -c "$<" -o "$@"

$(OUT_DIR)/test_abi_layout: tests/test_abi_layout.c $(HEADERS) | $(OUT_DIR)
	$(CC) $(COMMON_CFLAGS) -Wpadded "$<" -o "$@"
ifeq ($(shell uname -s),Darwin)
	clang $(COMMON_CFLAGS) -Wpadded -target i686-w64-windows-gnu -ffreestanding -fsyntax-only "$<"
endif

$(OUT_DIR)/dxmt_fixture.dylib: tests/dxmt_fixture.cpp $(HEADERS) $(wildcard ../../upstream/wine/dlls/winemac.drv/umeshu_macdrv_metal.h) | $(OUT_DIR)
	$(CXX) $(COMMON_CXXFLAGS) -fvisibility=default -shared "$<" -o "$@"

$(OUT_DIR)/test_native_backend: tests/test_native_backend.cpp $(TEST_OBJS) $(OUT_DIR)/proxy_common.o $(OUT_DIR)/dxmt_fixture.dylib
	$(CXX) $(COMMON_CXXFLAGS) -Ipe -DDXMT_FIXTURE='"$(abspath $(OUT_DIR))/dxmt_fixture.dylib"' \
		$< $(filter %.o,$^) $(LIBS) -o "$@"

$(OUT_DIR)/test_host_present_e2e: tests/test_host_present_e2e.cpp $(UNIX_OBJS) $(PE_OBJS) $(wildcard ../../tests/dxvk-probe/triangle_dxbc.h)
	$(CXX) $(COMMON_CXXFLAGS) -Ipe $(HOST_PRESENT_EXPORTS) $< $(filter %.o,$^) $(LIBS) -o "$@"

$(OUT_DIR)/test_com_%.o: tests/test_com_%.c $(HEADERS) | $(OUT_DIR)
	$(CC) $(COMMON_CFLAGS) -DUMESHU_DXMT_HOST_TEST -c "$<" -o "$@"

$(addprefix $(OUT_DIR)/,$(COM_TESTS)): $(OUT_DIR)/%: $(OUT_DIR)/%.o $(TEST_OBJS) $(PE_OBJS)
	$(CXX) $^ $(LIBS) -o "$@"

$(OUT_DIR)/test_dxmt_loader: tests/test_dxmt_loader.cpp $(HEADERS) | $(OUT_DIR)
	$(CXX) $(COMMON_CXXFLAGS) "$<" $(LIBS) -o "$@"

host-test: $(addprefix $(OUT_DIR)/,$(TESTS))
	@set -e; for test in $(TESTS); do "$(OUT_DIR)/$$test"; done

# Exercise the installed Wine Unix module, never the mock-enabled test binary.
native-test: $(OUT_DIR)/test_dxmt_loader
	"$<" "$(DXMT_DIR)" dxmt
	"$<" "$(DXMT_DIR)" auto
	"$<" "$(DXMT_DIR)" missing-library
	"$<" "$(DXMT_DIR)" mock
	"$<" "$(DXMT_DIR)" metal

gpu-test: native-test $(OUT_DIR)/test_host_present_e2e
	DXMT_LOG_PATH=none UMESHU_DXMT_NATIVE_BACKEND=dxmt UMESHU_DXMT_NATIVE_DIR="$(DXMT_DIR)" "$(OUT_DIR)/test_host_present_e2e" --require-gpu

unix-dylib: $(UNIX_OBJS)
	$(CXX) -dynamiclib $^ $(LIBS) -Wl,-install_name,@loader_path/libwine_dxmt_native.dylib -o "$(OUT_DIR)/libwine_dxmt_native.dylib"
	codesign --force --sign - "$(OUT_DIR)/libwine_dxmt_native.dylib"
	cp "$(OUT_DIR)/libwine_dxmt_native.dylib" "$(OUT_DIR)/dxmt_native.so"

PE_X86_CFLAGS   ?= -std=c11 -Os -Wall -Wextra -Werror -Wno-cast-function-type -D_WIN32_WINNT=0x0601
PE_X86_CFLAGS   += -fpatchable-function-entry=8,6

pe-x86: | $(OUT_DIR)
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -shared \
		pe/dxmt_native_bridge.c pe/dxmt_native_bridge.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxmt_native.dll" -lkernel32
	python3 pe/stamp_wine_builtin.py "$(OUT_DIR)/dxmt_native.dll"
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/dxgi_proxy.c pe/dxgi.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxgi.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d11_proxy.c pe/d3d11.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d11.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d10core_proxy.c pe/d3d10core.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10core.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/d3d10_proxy.c pe/d3d10.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/d3d10_proxy.c pe/d3d10_1.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10_1.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d9_proxy.c pe/d3d9.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d9.dll" -lkernel32 -luser32 -lgdi32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d8_proxy.c pe/d3d8.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d8.dll" -lkernel32 -luser32 -lgdi32

clean:
	rm -rf "$(OUT_DIR)"

GUEST_TEST_OBJECTS := $(TEST_OBJS)
GUEST_TEST_FLAGS := -DTEST_DXMT
include ../umeshu-guest/tests/d3d.mk
