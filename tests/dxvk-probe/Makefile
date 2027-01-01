OUT_DIR ?= ../../target/dxvk-probe
CC_X86 ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
CC_X64 ?= $(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc)
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -Wno-cast-function-type

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

PROBES := dxvk_probe_d3d11 dxvk_probe_d3d10 dxvk_probe_d3d9 dxvk_probe_d3d8

.PHONY: all x86 x64 mixed-wsi clean
all: x86 x64
mixed-wsi: $(out)/wsi_launcher_x64.exe $(out)/dxvk_probe_d3d9.exe
x86: $(foreach p,$(PROBES),$(out)/$(p).exe)
x64: $(foreach p,$(PROBES),$(out)/$(p)_x64.exe)

$(out):
	mkdir -p "$@"

$(foreach p,dxvk_probe_d3d10 dxvk_probe_d3d11,$(out)/$(p).exe $(out)/$(p)_x64.exe): triangle_dxbc.h

$(out)/%.exe: %.c Makefile | $(out)
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

$(out)/%_x64.exe: %.c Makefile | $(out)
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole $(LDFLAGS) "$<" -o "$@" -luser32 -lkernel32

clean:
	$(RM) "$(OUT_DIR)/wsi_launcher_x64.exe" $(foreach p,$(PROBES),"$(OUT_DIR)/$(p).exe" "$(OUT_DIR)/$(p)_x64.exe")
