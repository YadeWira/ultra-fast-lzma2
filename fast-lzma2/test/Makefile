OBJ=file_test.o
LIB:=-L../ -lfast-lzma2

CFLAGS:=-Wall -O1 -pthread
CC:=gcc

EXT:=
ifeq ($(OS),Windows_NT)
	EXT:=.exe
	LIB:=../libfast-lzma2.dll
else
# -static does not mix with the sanitizer runtimes
ifeq (,$(findstring sanitize,$(CFLAGS)))
	LIB+=-static
endif
endif
# `override`: a CFLAGS= on the command line replaces the assignment above, and
# without it the include path was dropped.
override CFLAGS+=-I../

file_test : $(OBJ)
	$(CC) $(CFLAGS) -pthread -o file_test$(EXT) $(OBJ) $(LIB)

stream_init_test : stream_init_test.o
	$(CC) $(CFLAGS) -pthread -o stream_init_test$(EXT) stream_init_test.o $(LIB)

repeat_boundary_test : repeat_boundary_test.o
	$(CC) $(CFLAGS) -pthread -o repeat_boundary_test$(EXT) repeat_boundary_test.o $(LIB)

clean:
	rm -f file_test$(EXT) stream_init_test$(EXT) repeat_boundary_test$(EXT) $(OBJ) stream_init_test.o repeat_boundary_test.o
