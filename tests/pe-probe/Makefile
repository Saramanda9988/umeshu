OUT_DIR ?= ../../target/stage0-pe
CC_X86 ?= $(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc)
CC_X64 ?= $(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc)
CFLAGS ?= -O2 -Wall -Wextra

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

.PHONY: all
all: $(out)/stage0_probe_x86.exe $(out)/stage0_probe_x64.exe

$(out):
	mkdir -p "$@"

$(out)/stage0_probe_x86.exe: stage0_pe_probe.c Makefile | $(out)
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -std=c11 -mconsole $(LDFLAGS) "$<" -o "$@" -lkernel32

$(out)/stage0_probe_x64.exe: stage0_pe_probe.c Makefile | $(out)
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -std=c11 -mconsole $(LDFLAGS) "$<" -o "$@" -lkernel32
