OUT_DIR ?= ../../target/dxvk-probe
CC_X86 ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
CC_X64 ?= $(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc)
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

.PHONY: all x86 x64 clean
all: x86 x64
x86: $(out)/dxvk_probe_d3d11.exe
x64: $(out)/dxvk_probe_d3d11_x64.exe

$(out):
	mkdir -p "$@"

$(out)/dxvk_probe_d3d11.exe: dxvk_probe_d3d11.c Makefile | $(out)
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

$(out)/dxvk_probe_d3d11_x64.exe: dxvk_probe_d3d11.c Makefile | $(out)
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

clean:
	$(RM) "$(OUT_DIR)/dxvk_probe_d3d11.exe" "$(OUT_DIR)/dxvk_probe_d3d11_x64.exe"
