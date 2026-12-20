CC       ?= cc
CXX      ?= c++
CC_X86   ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
OUT_DIR  ?= ../target/dxvk-native

COMMON_CFLAGS   := -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -Ipe
COMMON_CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Werror -Iinclude -Iunix

UNIX_SRCS := unix/unix_dispatch.cpp unix/backend_mock.cpp unix/backend_dxvk.cpp

.PHONY: all host-test unix-so pe-x86 clean

all: host-test

$(OUT_DIR):
	mkdir -p "$(OUT_DIR)"

host-test: | $(OUT_DIR)
	"$(CC)" $(COMMON_CFLAGS) tests/test_abi_layout.c -o "$(OUT_DIR)/test_abi_layout"
	"$(OUT_DIR)/test_abi_layout"
	"$(CXX)" $(COMMON_CXXFLAGS) $(UNIX_SRCS) tests/test_native_backend.cpp -lpthread -ldl -o "$(OUT_DIR)/test_native_backend"
	"$(OUT_DIR)/test_native_backend"
	"$(CXX)" $(COMMON_CXXFLAGS) -c unix/unix_dispatch.cpp -o "$(OUT_DIR)/unix_dispatch.o"
	"$(CXX)" $(COMMON_CXXFLAGS) -c unix/backend_mock.cpp -o "$(OUT_DIR)/backend_mock.o"
	"$(CXX)" $(COMMON_CXXFLAGS) -c unix/backend_dxvk.cpp -o "$(OUT_DIR)/backend_dxvk.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/proxy_common.c -o "$(OUT_DIR)/proxy_common.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/dxgi_proxy.c -o "$(OUT_DIR)/dxgi_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c pe/d3d11_proxy.c -o "$(OUT_DIR)/d3d11_proxy.o"
	"$(CC)" $(COMMON_CFLAGS) -DUMESHU_DXVK_HOST_TEST -c tests/test_com_proxy_e2e.c -o "$(OUT_DIR)/test_com_proxy_e2e.o"
	"$(CXX)" $(COMMON_CXXFLAGS) \
		"$(OUT_DIR)/unix_dispatch.o" "$(OUT_DIR)/backend_mock.o" "$(OUT_DIR)/backend_dxvk.o" \
		"$(OUT_DIR)/proxy_common.o" "$(OUT_DIR)/dxgi_proxy.o" "$(OUT_DIR)/d3d11_proxy.o" \
		"$(OUT_DIR)/test_com_proxy_e2e.o" -lpthread -ldl -o "$(OUT_DIR)/test_com_proxy_e2e"
	"$(OUT_DIR)/test_com_proxy_e2e"

unix-so: | $(OUT_DIR)
	"$(CXX)" $(COMMON_CXXFLAGS) -fPIC -shared -fvisibility=hidden \
		$(UNIX_SRCS) -ldl -lpthread -Wl,-soname,libwine_dxvk_native.so \
		-o "$(OUT_DIR)/libwine_dxvk_native.so"

pe-x86: | $(OUT_DIR)
	"$(CC_X86)" -std=c11 -Os -Wall -Wextra -Werror -Iinclude -shared \
		pe/dxvk_native_bridge.c pe/dxvk_native_bridge.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxvk_native.dll" -lkernel32
	python3 pe/stamp_wine_builtin.py "$(OUT_DIR)/dxvk_native.dll"
	"$(CC_X86)" -std=c11 -Os -Wall -Wextra -Werror -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/dxgi_proxy.c pe/dxgi.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/dxgi.dll" -lkernel32 -luser32
	"$(CC_X86)" -std=c11 -Os -Wall -Wextra -Werror -Iinclude -Ipe -shared \
		pe/proxy_common.c pe/d3d11_proxy.c pe/d3d11.def \
		-Wl,--enable-stdcall-fixup -Wl,--kill-at -Wl,--file-alignment,0x200 \
		-o "$(OUT_DIR)/d3d11.dll" -lkernel32 -luser32

clean:
	rm -rf "$(OUT_DIR)"
