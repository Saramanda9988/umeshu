OUT_DIR ?= ../../target/harness/guest-pe
CC_X86 ?= $(if $(LLVM_MINGW),$(LLVM_MINGW)/bin/i686-w64-mingw32-clang,$(or $(shell command -v i686-w64-mingw32-clang),i686-w64-mingw32-gcc))
CC_X64 ?= $(if $(LLVM_MINGW),$(LLVM_MINGW)/bin/x86_64-w64-mingw32-clang,$(or $(shell command -v x86_64-w64-mingw32-clang),x86_64-w64-mingw32-gcc))
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror

empty :=
space := $(empty) $(empty)
out := $(subst $(space),\$(space),$(OUT_DIR))

PROBE_SRCS := guest_probe.c basic.c advanced.c ipc.c fault_ops.S
LAUNCHER_SRCS := launcher_x64.c ipc.c fault_ops.S
HDRS := common.h

X86_RELOC := $(out)/x86/guest_probe_x86.exe
X86_LAA := $(out)/x86-laa/guest_probe_x86_laa.exe
X86_NORELOC := $(out)/x86-noreloc/guest_probe_x86_noreloc.exe
X64_RELOC := $(out)/x64/guest_probe_x64.exe
X64_NORELOC := $(out)/x64-noreloc/guest_probe_x64_noreloc.exe
MIXED_LAUNCHER := $(out)/mixed-x64-x86/guest_launcher_x64.exe
MIXED_X86 := $(out)/mixed-x64-x86/guest_probe_x86.exe
MIXED_X86_LAA := $(out)/mixed-x64-x86/guest_probe_x86_laa.exe
MIXED_X86_NORELOC := $(out)/mixed-x64-x86/guest_probe_x86_noreloc.exe

ALL_BINS := $(X86_RELOC) $(X86_LAA) $(X86_NORELOC) $(X64_RELOC) $(X64_NORELOC) \
            $(MIXED_LAUNCHER) $(MIXED_X86) $(MIXED_X86_LAA) $(MIXED_X86_NORELOC)

.PHONY: all x86 x64 mixed manifest verify clean
all: $(ALL_BINS) manifest
x86: $(X86_RELOC) $(X86_LAA) $(X86_NORELOC)
x64: $(X64_RELOC) $(X64_NORELOC)
mixed: $(MIXED_LAUNCHER) $(MIXED_X86) $(MIXED_X86_LAA) $(MIXED_X86_NORELOC)

$(out)/x86 $(out)/x86-laa $(out)/x86-noreloc $(out)/x64 $(out)/x64-noreloc $(out)/mixed-x64-x86:
	mkdir -p "$@"

$(X86_RELOC): $(PROBE_SRCS) $(HDRS) Makefile | $(out)/x86
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -msse2 -mconsole \
		-Wl,--enable-reloc-section,--dynamicbase,--image-base=0x00400000 $(LDFLAGS) \
		$(PROBE_SRCS) -o "$@" -lkernel32

$(X86_LAA): $(PROBE_SRCS) $(HDRS) Makefile | $(out)/x86-laa
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -msse2 -mconsole \
		-Wl,--enable-reloc-section,--dynamicbase,--large-address-aware,--image-base=0x00400000 $(LDFLAGS) \
		$(PROBE_SRCS) -o "$@" -lkernel32

$(X86_NORELOC): $(PROBE_SRCS) $(HDRS) Makefile | $(out)/x86-noreloc
	"$(CC_X86)" $(CPPFLAGS) $(CFLAGS) -msse2 -mconsole \
		-Wl,--disable-reloc-section,--disable-dynamicbase,--image-base=0x00400000 $(LDFLAGS) \
		$(PROBE_SRCS) -o "$@" -lkernel32

$(X64_RELOC): $(PROBE_SRCS) $(HDRS) Makefile | $(out)/x64
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole \
		-Wl,--enable-reloc-section,--dynamicbase,--high-entropy-va,--image-base=0x140000000 $(LDFLAGS) \
		$(PROBE_SRCS) -o "$@" -lkernel32

$(X64_NORELOC): $(PROBE_SRCS) $(HDRS) Makefile | $(out)/x64-noreloc
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole \
		-Wl,--disable-reloc-section,--disable-dynamicbase,--disable-high-entropy-va,--image-base=0x140000000 $(LDFLAGS) \
		$(PROBE_SRCS) -o "$@" -lkernel32

$(MIXED_LAUNCHER): $(LAUNCHER_SRCS) $(HDRS) Makefile | $(out)/mixed-x64-x86
	"$(CC_X64)" $(CPPFLAGS) $(CFLAGS) -mconsole \
		-Wl,--enable-reloc-section,--dynamicbase,--high-entropy-va,--image-base=0x140000000 $(LDFLAGS) \
		$(LAUNCHER_SRCS) -o "$@" -lkernel32

$(MIXED_X86): $(X86_RELOC) | $(out)/mixed-x64-x86
	cp "$<" "$@"

$(MIXED_X86_LAA): $(X86_LAA) | $(out)/mixed-x64-x86
	cp "$<" "$@"

$(MIXED_X86_NORELOC): $(X86_NORELOC) | $(out)/mixed-x64-x86
	cp "$<" "$@"

manifest: $(ALL_BINS) verify_pe.py
	python3 verify_pe.py --out-dir "$(OUT_DIR)" --write-manifest

verify: all
	python3 verify_pe.py --out-dir "$(OUT_DIR)" --check-scenarios

clean:
	$(RM) $(ALL_BINS) "$(OUT_DIR)/manifest.json"
