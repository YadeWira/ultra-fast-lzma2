/*
 * A two byte repeat that begins at the end of one block and runs into the next
 * one. The match finder left those positions with a match length of 0, and the
 * compressor never got past them: compression did not return.
 *
 * Exits nonzero on any failure. A hang is ended by alarm() where it exists.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include "fast-lzma2.h"

#define BOUNDARY ((size_t)1 << 20)
#define SRC_SIZE (2 * BOUNDARY)
#define PATTERN_SIZE 601

static int checks = 0;
static int failures = 0;

static void check_roundtrip(const unsigned char* src, unsigned char* cmp, size_t cap,
    unsigned char* out, int offset, unsigned threads)
{
    size_t cSize;
    size_t dSize;

    ++checks;
#if !defined(_WIN32)
    alarm(300);
#endif
    cSize = FL2_compressMt(cmp, cap, src, SRC_SIZE, 1, threads);
#if !defined(_WIN32)
    alarm(0);
#endif
    dSize = FL2_isError(cSize) ? cSize : FL2_decompress(out, SRC_SIZE, cmp, cSize);
    if (FL2_isError(dSize) || dSize != SRC_SIZE || memcmp(out, src, SRC_SIZE) != 0) {
        printf("FAIL: offset %d, %u thread(s): %s\n", offset, threads,
            FL2_isError(dSize) ? FL2_getErrorName(dSize) : "wrong output");
        ++failures;
    }
}

int main(void)
{
    size_t const cap = FL2_compressBound(SRC_SIZE) + 1024;
    unsigned char* const src = malloc(SRC_SIZE);
    unsigned char* const cmp = malloc(cap);
    unsigned char* const out = malloc(SRC_SIZE);
    unsigned char saved[PATTERN_SIZE];
    unsigned long long s = 0x9E3779B97F4A7C15ULL;
    size_t i;
    int offset;

    if (src == NULL || cmp == NULL || out == NULL) {
        printf("FAIL: out of memory\n");
        return 1;
    }
    for (i = 0; i < SRC_SIZE; ++i) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        src[i] = (unsigned char)(s >> 56);
    }
    /* The phase of the repeat decides which start position is affected */
    for (offset = -4; offset <= 1; ++offset) {
        unsigned char* const at = src + BOUNDARY + offset;
        memcpy(saved, at, PATTERN_SIZE);
        for (i = 0; i < PATTERN_SIZE; ++i)
            at[i] = (i & 1) ? '1' : ' ';
        check_roundtrip(src, cmp, cap, out, offset, 1);
        check_roundtrip(src, cmp, cap, out, offset, 4);
        memcpy(at, saved, PATTERN_SIZE);
    }
    free(src);
    free(cmp);
    free(out);
    printf("repeat_boundary_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
