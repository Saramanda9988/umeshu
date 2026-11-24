OUT_DIR ?= .
CC_X86 ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
CC_X64 ?= $(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc)
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

.PHONY: all x86 x64 clean
all: x86 x64
x86: $(out)/gdi_probe_x86.exe
x64: $(out)/gdi_probe_x64.exe

$(out):
	mkdir -p "$@"

$(out)/gdi_probe_x86.exe: gdi_probe.c Makefile | $(out)
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -mwindows $(LDFLAGS) "$<" -o "$@" -lgdi32 -luser32 -lkernel32

$(out)/gdi_probe_x64.exe: gdi_probe.c Makefile | $(out)
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mwindows $(LDFLAGS) "$<" -o "$@" -lgdi32 -luser32 -lkernel32

clean:
	$(RM) "$(OUT_DIR)/gdi_probe_x86.exe" "$(OUT_DIR)/gdi_probe_x64.exe"
