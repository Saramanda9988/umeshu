OUT_DIR ?= ../../target/dxvk-probe
CC_X86 ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
CC_X64 ?= $(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc)
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wno-cast-function-type

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

PROBES := dxvk_probe_d3d11 dxvk_probe_d3d10 dxvk_probe_d3d9 dxvk_probe_d3d8

.PHONY: all x86 x64 mixed-wsi indexed d3d11-map clean
all: x86 x64
mixed-wsi: $(out)/wsi_launcher_x64.exe $(out)/dxvk_probe_d3d9.exe
indexed: $(out)/dxvk_probe_d3d9_indexed.exe $(out)/dxvk_probe_d3d9_indexed_x64.exe
d3d11-map: $(out)/dxvk_probe_d3d11_map.exe $(out)/dxvk_probe_d3d11_map_x64.exe
x86: $(foreach p,$(PROBES),$(out)/$(p).exe)
x64: $(foreach p,$(PROBES),$(out)/$(p)_x64.exe)

$(out):
	mkdir -p "$@"

$(foreach p,dxvk_probe_d3d10 dxvk_probe_d3d11,$(out)/$(p).exe $(out)/$(p)_x64.exe): triangle_dxbc.h

$(out)/dxvk_probe_d3d9_indexed.exe $(out)/dxvk_probe_d3d9_indexed_x64.exe: dxvk_probe_d3d9.c Makefile arm64ec.h | $(out)
	"$(if $(filter %_x64.exe,$@),$(CC_X64),$(CC_X86))" $(CPPFLAGS) $(CFLAGS) -DPROBE_D3D9_INDEXED -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

$(out)/%.exe: %.c Makefile arm64ec.h | $(out)
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

$(out)/%_x64.exe: %.c Makefile arm64ec.h | $(out)
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

clean:
	$(RM) "$(OUT_DIR)/dxvk_probe_d3d9_indexed.exe" "$(OUT_DIR)/dxvk_probe_d3d9_indexed_x64.exe"
	$(RM) "$(OUT_DIR)/dxvk_probe_d3d11_map.exe" "$(OUT_DIR)/dxvk_probe_d3d11_map_x64.exe"
	$(RM) "$(OUT_DIR)/wsi_launcher_x64.exe" $(foreach p,$(PROBES),"$(OUT_DIR)/$(p).exe" "$(OUT_DIR)/$(p)_x64.exe")
