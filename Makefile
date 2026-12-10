SRC = $(wildcard *.c)
OBJ = $(SRC:.c=.o)
DEP = $(OBJ:.o=.d)

CFLAGS:=-Wall -O2 -pthread -fPIC -fvisibility=hidden
CC:=gcc
AR:=ar -rcs
RM:=rm -rf

ASFLAGS :=

SONAME:=libuf-lzma2.so.1
REAL_NAME:=libuf-lzma2.so.1.0
LINKER_NAME=libuf-lzma2.so
STATIC_LIBNAME=libuf-lzma2.a

# Shared-library link flags. GNU ld (Linux, and mingw on Windows) take -soname;
# macOS ld takes -install_name and names the library .dylib. Overridden for
# Darwin in the Unix branch below.
SHARED_FLAGS=-shared -pthread -Wl,-soname,$(SONAME)

x86_64:=0
arm64:=0

# runs the test programs through a wrapper, for example RUN=qemu-aarch64 after a cross build
RUN:=

# Cross-compiling to Windows with mingw on Linux: $(OS) is not Windows_NT there, and the
# build would take the Unix branch: no DLL export macro, no .exe, and the assembler decoder
# built for the System V calling convention. A mingw compiler is a Windows build either way.
ifneq (,$(findstring mingw,$(CC)))
	OS:=Windows_NT
	PROCESSOR_ARCHITECTURE:=$(if $(findstring x86_64,$(CC)),AMD64,x86)
endif

ifeq ($(OS),Windows_NT)
	override CFLAGS+=-DUF2_DLL_EXPORT=1
	LINKER_NAME=libuf-lzma2.dll
	SONAME:=$(LINKER_NAME)
	REAL_NAME:=$(LINKER_NAME)
ifeq ($(PROCESSOR_ARCHITECTURE),AMD64)
	ASFLAGS+=-DMS_x64_CALL=1
	x86_64:=1
endif
else
	PROC_ARCH:=$(shell uname -p)
ifneq ($(PROC_ARCH),x86_64)
	PROC_ARCH:=$(shell uname -m)
endif
ifneq ($(arm64),1)
ifeq ($(PROC_ARCH),x86_64)
	ASFLAGS+=-DMS_x64_CALL=0
	x86_64:=1
endif
endif
ifeq ($(PROC_ARCH),aarch64)
	arm64:=1
endif
ifeq ($(PROC_ARCH),arm64)
	arm64:=1
endif
endif

# macOS: a shared library is a .dylib linked with -install_name, not -soname.
# On Apple Silicon the arch detection above already selects the ARM64 assembler
# decoder, whose source has the Mach-O symbol name under __APPLE__.
ifeq ($(shell uname -s),Darwin)
	REAL_NAME:=libuf-lzma2.1.0.dylib
	SONAME:=libuf-lzma2.1.dylib
	LINKER_NAME:=libuf-lzma2.dylib
	SHARED_FLAGS:=-dynamiclib -pthread -install_name $(SONAME)
endif

# macOS Intel is not supported: the x86_64 assembler decoder is GNU as syntax, which
# clang (the only assembler macOS has) rejects, and it has no Mach-O symbol name.
ifeq ($(shell uname -s),Darwin)
ifeq ($(PROC_ARCH),x86_64)
$(error macOS Intel (x86_64) is not supported)
endif
endif

# `override`: a CFLAGS= on the command line replaces the assignments above, and
# without it these two were dropped too. The build then compiled the C decoder
# with the assembler object sitting next to it, and exported every symbol.
ifeq ($(x86_64),1)
	override CFLAGS+=-DLZMA2_DEC_OPT
	OBJ+=lzma_dec_x86_64.o
endif

ifeq ($(arm64),1)
	override CFLAGS+=-DLZMA2_DEC_OPT
	OBJ+=lzma_dec_arm64.o
endif

libuf-lzma2 : $(OBJ)
	@echo "Build static & dynamic library."
	$(CC) $(SHARED_FLAGS) -o $(REAL_NAME) $(OBJ)
	$(AR) $(STATIC_LIBNAME) $(OBJ)
	@echo "Library build SUCCESS."

# The test and bug-report command line.
ifeq ($(OS),Windows_NT)
EXE:=.exe
endif
CLI:=uflzma2$(EXE)
.PHONY: cli
cli: $(CLI)
$(CLI): tools/uflzma2.c libuf-lzma2
	$(CC) $(CFLAGS) -UUF2_DLL_EXPORT -I. -o $@ tools/uflzma2.c $(STATIC_LIBNAME) -pthread

.PHONY: check-cli
check-cli: $(CLI)
	RUN="$(RUN)" sh test/cli_check.sh ./$(CLI)
	
-include $(DEP)

%.d: %.c
	@$(CC) $(CFLAGS) $< -MM -MT $(@:.d=.o) >$@

DESTDIR:=
PREFIX:=/usr/local
LIBDIR:=$(DESTDIR)$(PREFIX)/lib

.PHONY: install
install:
ifeq ($(OS),Windows_NT)
	strip -g $(REAL_NAME)
else
	mkdir -p $(LIBDIR)
	cp $(REAL_NAME) $(LIBDIR)/$(REAL_NAME)
	strip -g $(LIBDIR)/$(REAL_NAME)
	chmod 0755 $(LIBDIR)/$(REAL_NAME)
	cd $(LIBDIR) && ln -sf $(REAL_NAME) $(LINKER_NAME)
	command -v ldconfig >/dev/null 2>&1 && ldconfig $(LIBDIR) || true
	mkdir -p $(DESTDIR)$(PREFIX)/include
	cp uf-lzma2.h $(DESTDIR)$(PREFIX)/include/
	cp uf2_errors.h $(DESTDIR)$(PREFIX)/include/
endif

.PHONY: uninstall
uninstall:
ifeq ($(OS),Windows_NT)
	rm -f libuf-lzma2.dll
else
	rm -f $(LIBDIR)/$(LINKER_NAME)
	rm -f $(LIBDIR)/$(REAL_NAME)
	command -v ldconfig >/dev/null 2>&1 && ldconfig $(LIBDIR) || true
	rm -f $(DESTDIR)$(PREFIX)/include/uf-lzma2.h
	rm -f $(DESTDIR)$(PREFIX)/include/uf2_errors.h
endif

.PHONY: test
test:libuf-lzma2
	$(MAKE) -C ./test file_test
	$(RUN) test/file_test radix_engine.h
	@echo "File compression/decompression test completed."

# The .xz reader and writer, one-shot and streaming, against files written by
# xz and 7-Zip (test/xz) and against the library's own output; then xz itself
# tests some of that output, if it is installed.
XZ_OUT:=test/xz_out

.PHONY: check
check: test
	$(CC) $(CFLAGS) -I. -o test/crc_check test/crc_check.c $(STATIC_LIBNAME) -pthread
	$(RUN) test/crc_check
	$(CC) $(CFLAGS) -I. -o test/misaligned_crc test/misaligned_crc.c $(STATIC_LIBNAME) -pthread
	$(RUN) test/misaligned_crc
	$(CC) $(CFLAGS) -I. -o test/xz_check test/xz_check.c $(STATIC_LIBNAME) -pthread
	$(RM) $(XZ_OUT) && mkdir -p $(XZ_OUT)
	$(RUN) test/xz_check test/xz $(XZ_OUT)
	@if command -v xz >/dev/null 2>&1; then \
		for f in $(XZ_OUT)/*.xz; do xz -t "$$f" || exit 1; done; \
		echo "xz accepts every .xz file written."; \
	else \
		echo "xz is not installed: the output was not tested with xz."; \
	fi
	@echo "All checks passed."

.PHONY: clean
clean:
	$(RM) $(REAL_NAME) $(STATIC_LIBNAME) $(OBJ) $(DEP) $(CLI)
	$(RM) test/crc_check test/xz_check test/misaligned_crc $(XZ_OUT)
	$(MAKE) -C ./test clean
