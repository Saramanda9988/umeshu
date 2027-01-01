CC       ?= cc
CXX      ?= c++
CC_X86   ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
OUT_DIR  ?= ../../target/dxvk-native

COMMON_CFLAGS   := -std=c11 -O2 -Wall -Wextra -Werror -Wno-cast-function-type -Iinclude -Ipe
COMMON_CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude -Iunix

UNIX_SRCS := \
	unix/unix_dispatch.cpp \
	unix/backend_mock.cpp \
	unix/backend_dxvk.cpp \
	unix/backend_d3d10_dxvk.cpp \
	unix/backend_d3d10_mock.cpp \
	unix/backend_d3d9_dxvk.cpp \
	unix/backend_d3d9_mock.cpp \
	unix/backend_d3d8_dxvk.cpp \
	unix/backend_d3d8_mock.cpp

UNIX_OBJS := \
	$(OUT_DIR)/unix_dispatch.o \
	$(OUT_DIR)/backend_mock.o \
	$(OUT_DIR)/backend_dxvk.o \
	$(OUT_DIR)/backend_d3d10_dxvk.o \
	$(OUT_DIR)/backend_d3d10_mock.o \
	$(OUT_DIR)/backend_d3d9_dxvk.o \
	$(OUT_DIR)/backend_d3d9_mock.o \
	$(OUT_DIR)/backend_d3d8_dxvk.o \
	$(OUT_DIR)/backend_d3d8_mock.o

.PHONY: all host-test unix-so pe-x86 clean

all: host-test

$(OUT_DIR):
	mkdir -p "$(OUT_DIR)"

$(OUT_DIR)/%.o: unix/%.cpp $(wildcard include/*.h) $(wildcard unix/*.hpp) ../umeshu-guest/include/umeshu_guest.h ../umeshu-guest/include/umeshu_guest_bridge.hpp | $(OUT_DIR)
	"$(CXX)" $(COMMON_CXXFLAGS) -c "$<" -o "$@"

host-test: $(UNIX_OBJS) | $(OUT_DIR)
	"$(CC)" $(COMMON_CFLAGS) -Wpadded tests/test_abi_layout.c -o "$(OUT_DIR)/test_abi_layout"
	"$(OUT_DIR)/test_abi_layout"
	"$(CXX)" $(COMMON_CXXFLAGS) $(UNIX_OBJS) tests/test_native_backend.cpp -lpthread -ldl -o "$(OUT_DIR)/test_native_backend"
	"$(OUT_DIR)/test_native_backend"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/proxy_common.c -o "$(OUT_DIR)/proxy_common.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/dxgi_proxy.c -o "$(OUT_DIR)/dxgi_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d11_proxy.c -o "$(OUT_DIR)/d3d11_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d10core_proxy.c -o "$(OUT_DIR)/d3d10core_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d10_proxy.c -o "$(OUT_DIR)/d3d10_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d9_proxy.c -o "$(OUT_DIR)/d3d9_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d8_proxy.c -o "$(OUT_DIR)/d3d8_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c tests/test_com_proxy_e2e.c -o "$(OUT_DIR)/test_com_proxy_e2e.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c tests/test_com_d3d10_e2e.c -o "$(OUT_DIR)/test_com_d3d10_e2e.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c tests/test_com_d3d9_e2e.c -o "$(OUT_DIR)/test_com_d3d9_e2e.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c tests/test_com_d3d8_e2e.c -o "$(OUT_DIR)/test_com_d3d8_e2e.o"
	"$(CXX)" $(COMMON_CXXFLAGS) \
		$(UNIX_OBJS) \
		"$(OUT_DIR)/proxy_common.o" "$(OUT_DIR)/dxgi_proxy.o" "$(OUT_DIR)/d3d11_proxy.o" \
		"$(OUT_DIR)/test_com_proxy_e2e.o" -lpthread -ldl -o "$(OUT_DIR)/test_com_proxy_e2e"
	"$(OUT_DIR)/test_com_proxy_e2e"
	"$(CXX)" $(COMMON_CXXFLAGS) \
		$(UNIX_OBJS) \
		"$(OUT_DIR)/proxy_common.o" "$(OUT_DIR)/dxgi_proxy.o" "$(OUT_DIR)/d3d11_proxy.o" \
		"$(OUT_DIR)/d3d10core_proxy.o" "$(OUT_DIR)/d3d10_proxy.o" \
		"$(OUT_DIR)/test_com_d3d10_e2e.o" -lpthread -ldl -o "$(OUT_DIR)/test_com_d3d10_e2e"
	"$(OUT_DIR)/test_com_d3d10_e2e"
	"$(CXX)" $(COMMON_CXXFLAGS) \
		$(UNIX_OBJS) \
		"$(OUT_DIR)/proxy_common.o" "$(OUT_DIR)/d3d9_proxy.o" \
		"$(OUT_DIR)/test_com_d3d9_e2e.o" -lpthread -ldl -o "$(OUT_DIR)/test_com_d3d9_e2e"
	"$(OUT_DIR)/test_com_d3d9_e2e"
	"$(CXX)" $(COMMON_CXXFLAGS) \
		$(UNIX_OBJS) \
		"$(OUT_DIR)/proxy_common.o" "$(OUT_DIR)/d3d8_proxy.o" \
		"$(OUT_DIR)/test_com_d3d8_e2e.o" -lpthread -ldl -o "$(OUT_DIR)/test_com_d3d8_e2e"
	"$(OUT_DIR)/test_com_d3d8_e2e"

UNIX_LDFLAGS    ?= -pthread -ldl
PE_X86_CFLAGS   ?= -std=c11 -Os -Wall -Wextra -Werror -Wno-cast-function-type -D_WIN32_WINNT=0x0601

unix-so: | $(OUT_DIR)
	"$(CXX)" $(COMMON_CXXFLAGS) -fPIC -shared -fvisibility=hidden \
		$(UNIX_SRCS) $(UNIX_LDFLAGS) -Wl,-soname,libwine_dxvk_native.so \
		-o "$(OUT_DIR)/libwine_dxvk_native.so"

pe-x86: | $(OUT_DIR)
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -shared \
		pe/dxvk_native_bridge.c pe/dxvk_native_bridge.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxvk_native.dll" -lkernel32
	python3 pe/stamp_wine_builtin.py "$(OUT_DIR)/dxvk_native.dll"
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/dxgi_proxy.c pe/dxgi.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxgi.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d11_proxy.c pe/d3d11.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d11.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d10core_proxy.c pe/d3d10core.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10core.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/d3d10_proxy.c pe/d3d10.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/d3d10_proxy.c pe/d3d10_1.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d10_1.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d9_proxy.c pe/d3d9.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d9.dll" -lkernel32 -luser32
	"$(CC_X86)" $(PE_X86_CFLAGS) -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d8_proxy.c pe/d3d8.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d8.dll" -lkernel32 -luser32

clean:
	rm -rf "$(OUT_DIR)"

GUEST_TEST_OBJECTS := $(UNIX_OBJS)
include ../umeshu-guest/tests/d3d.mk
