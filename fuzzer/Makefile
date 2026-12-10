SRC = $(wildcard ../*.c) datagen.c fuzzer.c
OBJ = $(SRC:.c=.o)
DEP = $(OBJ:.o=.d)

# Use -fPIC for obj compatibility with shared lib build
CFLAGS:=-Wall -O2 -pthread -fPIC
CC:=gcc

ASFLAGS:=

x86_64:=0
arm64:=0
EXT:=

# Cross-compiling to Windows with mingw on Linux: $(OS) is not Windows_NT there, and the
# build would take the Unix branch: no DLL export macro, no .exe, and the assembler decoder
# built for the System V calling convention. A mingw compiler is a Windows build either way.
ifneq (,$(findstring mingw,$(CC)))
	OS:=Windows_NT
	PROCESSOR_ARCHITECTURE:=$(if $(findstring x86_64,$(CC)),AMD64,x86)
endif

ifeq ($(OS),Windows_NT)
	override CFLAGS+=-DUF2_DLL_EXPORT=1
	EXT:=.exe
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

ifeq ($(x86_64),1)
	override CFLAGS+=-DLZMA2_DEC_OPT
	OBJ+=../lzma_dec_x86_64.o
endif

ifeq ($(arm64),1)
	override CFLAGS+=-DLZMA2_DEC_OPT
	OBJ+=../lzma_dec_arm64.o
endif

fuzzer : $(OBJ)
	$(CC) $(CFLAGS) -pthread -o fuzzer$(EXT) $(OBJ)

-include $(DEP)

%.d: %.c
	@$(CC) $(CFLAGS) $< -MM -MT $(@:.d=.o) >$@

clean:
	rm -f fuzzer$(EXT) $(OBJ) $(DEP)
