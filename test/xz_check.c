/*
 * Copyright (c) 2026, the uf-lzma2 authors
 * All rights reserved.
 *
 * This source code is licensed under both the BSD-style license (found in the
 * LICENSE file in the root directory of this source tree) and the GPLv2 (found
 * in the COPYING file in the root directory of this source tree).
 */

/* xz_check: the .xz reader and writer, one-shot and streaming.
 *
 *     xz_check <fixture dir> [output dir]
 *
 * The fixtures in test/xz were written by xz 5.8.3 and 7-Zip 26.03 from
 * data.txt, empty.orig and one.orig. Every one is decoded one-shot on one and
 * four threads and streamed in several chunk sizes, and must give its original
 * or fail with the expected error. Then the library's own .xz output, one-shot
 * and streamed through every streaming API, is decoded every way. Last, the
 * framing of two files is mutated and truncated: no mutation may decode to
 * completion with wrong data.
 *
 * With an output dir, a few of the files written are saved there so that
 * `make check` can have xz itself test them. Exits nonzero on any failure. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "uf-lzma2.h"
#include "uf2_errors.h"
#if !defined(_WIN32)
#include <unistd.h>
#endif
#ifndef UF2_SINGLETHREAD
#include "uf2_threading.h"
#if !defined(_WIN32)
#include <time.h>
#endif
#endif

#define MIN_LEN(a, b) ((a) < (b) ? (a) : (b))

typedef struct {
    unsigned char *data;
    size_t size;
} buffer;

static int failures = 0;
static int cases = 0;

#define FAIL(...) do { printf("FAIL: " __VA_ARGS__); printf("\n"); ++failures; } while (0)

/* A call that must fail with a given error code. */
#define EXPECT_ERR(what, call, err) do { \
    size_t const r_ = (call); \
    if (!UF2_isError(r_) || UF2_getErrorCode(r_) != (err)) \
        FAIL("%s: gave %s, expected " #err, what, UF2_isError(r_) ? UF2_getErrorName(r_) : "no error"); \
} while (0)

static buffer readFile(const char *dir, const char *name)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        perror(path);
        exit(2);
    }
    buffer b;
    fseek(f, 0, SEEK_END);
    b.size = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b.data = malloc(b.size + 1);
    if (b.data == NULL || (b.size && fread(b.data, 1, b.size, f) != b.size)) {
        perror(path);
        exit(2);
    }
    fclose(f);
    return b;
}

static void writeFile(const char *dir, const char *name, buffer b)
{
    if (dir == NULL)
        return;
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (f == NULL || fwrite(b.data, 1, b.size, f) != b.size) {
        perror(path);
        exit(2);
    }
    fclose(f);
}

static buffer concat(buffer a, buffer b)
{
    buffer c;
    c.size = a.size + b.size;
    c.data = malloc(c.size + 1);
    memcpy(c.data, a.data, a.size);
    memcpy(c.data + a.size, b.data, b.size);
    return c;
}

/* Deterministic test input: word-like text with long repeats, then a stretch
 * of incompressible bytes, so that blocks see both kinds of data. */
static buffer makeInput(size_t size)
{
    static const char *const words[] = { "radix", "match", "finder", "literal", "chunk", "dictionary",
        "stream", "block", "index", "check", "LZMA2", "encoder", "decoder", "0123", "\n", " " };
    buffer b;
    b.data = malloc(size + 1);
    b.size = size;
    unsigned long long s = 0x9E3779B97F4A7C15ULL;
    size_t pos = 0;
    while (pos < size) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        if (pos > 4096 && (s >> 60) == 0) {
            /* repeat an earlier stretch */
            size_t const len = MIN_LEN(size - pos, 64 + (size_t)((s >> 20) & 1023));
            size_t const from = (size_t)((s >> 32) % (pos - len));
            memmove(b.data + pos, b.data + from, len);
            pos += len;
        }
        else if (pos > size * 7 / 8) {
            b.data[pos++] = (unsigned char)(s >> 56);
        }
        else {
            const char *w = words[(s >> 40) & 15];
            while (*w && pos < size)
                b.data[pos++] = (unsigned char)*w++;
        }
    }
    return b;
}

/* ---------- decoding ---------- */

static size_t decodeOneShot(buffer c, unsigned char *out, size_t cap, unsigned threads)
{
    return threads > 1 ? UF2_decompressMt(out, cap, c.data, c.size, threads)
        : UF2_decompress(out, cap, c.data, c.size);
}

/* Stream c through ds in chunks. Returns the last result: 0 finished, 1 not
 * finished when the input ran out, or an error code. *outSize gets the output. */
static size_t decodeStream(UF2_DStream *ds, buffer c, unsigned char *out, size_t cap,
    size_t inChunk, size_t outChunk, size_t *outSize)
{
    size_t ip = 0, op = 0, r = 1;
    int idle = 0;
    UF2_initDStream(ds);
    for (;;) {
        size_t const n = MIN_LEN(c.size - ip, inChunk);
        size_t const o = MIN_LEN(cap - op, outChunk);
        UF2_inBuffer in = { c.data + ip, n, 0 };
        UF2_outBuffer ob = { out + op, o, 0 };
        r = UF2_decompressStream(ds, &ob, &in);
        while (UF2_isTimedOut(r))
            r = UF2_waitDStream(ds);
        ip += in.pos;
        op += ob.pos;
        if (UF2_isError(r))
            break;
        if (in.pos == 0 && ob.pos == 0) {
            if (++idle > 3)
                break;
        }
        else {
            idle = 0;
        }
        if (ip == c.size && (r == 0 || ob.pos < o))
            break;
    }
    *outSize = op;
    return r;
}

typedef enum { EXPECT_OK, EXPECT_UNSUPPORTED, EXPECT_CORRUPT } expectation;

static int errorMatches(size_t r, expectation e)
{
    if (!UF2_isError(r))
        return 0;
    if (e == EXPECT_UNSUPPORTED)
        return UF2_getErrorCode(r) == UF2_error_parameter_unsupported;
    return UF2_getErrorCode(r) == UF2_error_corruption_detected || UF2_getErrorCode(r) == UF2_error_checksum_wrong;
}

/* Decode c every way the library can and compare with orig. */
static void checkDecode(const char *name, buffer c, buffer orig, expectation e, int streamIncomplete)
{
    unsigned char *const out = malloc(orig.size + 64);
    size_t const cap = orig.size + 64;
    unsigned const threads[] = { 1, 4 };

    for (int t = 0; t < 2; ++t) {
        ++cases;
        size_t const r = decodeOneShot(c, out, e == EXPECT_OK ? orig.size : cap, threads[t]);
        if (e == EXPECT_OK) {
            if (UF2_isError(r) || r != orig.size || memcmp(out, orig.data, orig.size))
                FAIL("%s: one-shot, %u thread(s): %s", name, threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "wrong output");
        }
        else if (!errorMatches(r, e)) {
            FAIL("%s: one-shot, %u thread(s): expected an error, got %s", name, threads[t],
                UF2_isError(r) ? UF2_getErrorName(r) : "success");
        }
    }
    if (e == EXPECT_OK) {
        ++cases;
        unsigned long long const size = UF2_findDecompressedSize(c.data, c.size);
        if (size != orig.size)
            FAIL("%s: UF2_findDecompressedSize() gave %llu, expected %zu", name, size, orig.size);
    }

    static const size_t chunks[][2] = { { 1, 1 }, { 7, 13 }, { 65536, 65536 } };
    for (int k = 0; k < 3; ++k) {
        /* t = 3: one thread with a timeout, so that each call runs on the
         * decompression thread and is waited for with UF2_waitDStream() */
        for (unsigned t = 1; t <= 3; ++t) {
            if (t > 1 && k != 2)
                continue;
            UF2_DStream *const ds = UF2_createDStreamMt(t == 2 ? 2 : 1);
            if (t == 3)
                UF2_setDStreamTimeout(ds, 1);
            size_t outSize = 0;
            ++cases;
            size_t const r = decodeStream(ds, c, out, cap, chunks[k][0], chunks[k][1], &outSize);
            if (e == EXPECT_OK) {
                if (r != 0 || outSize != orig.size || memcmp(out, orig.data, orig.size))
                    FAIL("%s: streamed %zu/%zu, %u thread(s): %s", name, chunks[k][0], chunks[k][1], t,
                        UF2_isError(r) ? UF2_getErrorName(r) : (r ? "unfinished" : "wrong output"));
            }
            else if (streamIncomplete) {
                /* A streaming decoder cannot tell that the input has ended; bad Stream
                 * Padding at the very end leaves it unfinished, which is how a caller
                 * sees a truncated file. */
                if (r != 1)
                    FAIL("%s: streamed %zu/%zu: expected unfinished, got %s", name, chunks[k][0], chunks[k][1],
                        UF2_isError(r) ? UF2_getErrorName(r) : "finished");
            }
            else if (!errorMatches(r, e)) {
                FAIL("%s: streamed %zu/%zu: expected an error, got %s", name, chunks[k][0], chunks[k][1],
                    UF2_isError(r) ? UF2_getErrorName(r) : (r ? "unfinished" : "finished"));
            }
            UF2_freeDStream(ds);
        }
    }
    free(out);
}

/* ---------- encoding ---------- */

static buffer compressXz(buffer src, int level, unsigned check, size_t blockSize, unsigned threads, size_t cap)
{
    buffer c;
    if (cap == 0)
        cap = UF2_compressBound(src.size);
    c.data = malloc(cap);
    UF2_CCtx *const cctx = UF2_createCCtxMt(threads);
    UF2_CCtx_setParameter(cctx, UF2_p_format, UF2_format_xz);
    UF2_CCtx_setParameter(cctx, UF2_p_xzCheck, check);
    UF2_CCtx_setParameter(cctx, UF2_p_xzBlockSize, blockSize);
    c.size = UF2_compressCCtx(cctx, c.data, cap, src.data, src.size, level);
    UF2_freeCCtx(cctx);
    return c;
}

static void append(buffer *b, size_t *cap, const void *p, size_t n)
{
    if (b->size + n > *cap) {
        *cap = (b->size + n) * 2;
        b->data = realloc(b->data, *cap);
    }
    memcpy(b->data + b->size, p, n);
    b->size += n;
}

/* Streamed compression. mode: 's' UF2_compressStream, 'f' the same with a flush
 * every third input, 'z' the zero-copy dictionary functions, 'a' with a timeout. */
static buffer compressStreamXzEx(buffer src, char mode, int level, unsigned threads, unsigned check,
    size_t inChunk, size_t outChunk, int sized, unsigned resetInterval)
{
    buffer c = { NULL, 0 };
    size_t cap = 0;
    UF2_CStream *const cs = UF2_createCStreamMt(threads, mode == 'a');
    unsigned char *const tmp = malloc(outChunk);
    size_t r;

    UF2_CStream_setParameter(cs, UF2_p_format, UF2_format_xz);
    UF2_CStream_setParameter(cs, UF2_p_xzCheck, check);
    UF2_CStream_setParameter(cs, UF2_p_xzSizedHeaders, (size_t)sized);
    if (mode == 'a')
        UF2_setCStreamTimeout(cs, 1);
    if (resetInterval) {
        /* the level sets the reset interval too, so it goes first, and init takes 0 */
        UF2_CStream_setParameter(cs, UF2_p_compressionLevel, (size_t)level);
        UF2_CStream_setParameter(cs, UF2_p_resetInterval, resetInterval);
        level = 0;
    }
    r = UF2_initCStream(cs, level);
    if (UF2_isError(r))
        goto error;
    if (mode == 'z') {
        size_t pos = 0;
        UF2_cBuffer cb;
        while (pos < src.size) {
            UF2_dictBuffer db;
            r = UF2_getDictionaryBuffer(cs, &db);
            if (UF2_isError(r))
                goto error;
            size_t const n = MIN_LEN(MIN_LEN((size_t)db.size, src.size - pos), inChunk);
            memcpy(db.dst, src.data + pos, n);
            pos += n;
            r = UF2_updateDictionary(cs, n);
            if (UF2_isError(r))
                goto error;
            while (r) {
                size_t const k = UF2_getNextCompressedBuffer(cs, &cb);
                if (UF2_isError(k)) {
                    r = k;
                    goto error;
                }
                if (k == 0)
                    break;
                append(&c, &cap, cb.src, cb.size);
            }
        }
        do {
            r = UF2_endStream(cs, NULL);
            if (UF2_isError(r))
                goto error;
            for (;;) {
                size_t const k = UF2_getNextCompressedBuffer(cs, &cb);
                if (UF2_isError(k)) {
                    r = k;
                    goto error;
                }
                if (k == 0)
                    break;
                append(&c, &cap, cb.src, cb.size);
            }
        } while (r);
    }
    else {
        size_t pos = 0;
        int calls = 0;
        while (pos < src.size) {
            size_t const n = MIN_LEN(src.size - pos, inChunk);
            UF2_inBuffer in = { src.data + pos, n, 0 };
            while (in.pos < in.size) {
                UF2_outBuffer out = { tmp, outChunk, 0 };
                do {
                    r = UF2_compressStream(cs, &out, &in);
                } while (UF2_isTimedOut(r));
                if (UF2_isError(r))
                    goto error;
                append(&c, &cap, tmp, out.pos);
            }
            pos += n;
            if (mode == 'f' && ++calls % 3 == 0) {
                do {
                    UF2_outBuffer out = { tmp, outChunk, 0 };
                    do {
                        r = UF2_flushStream(cs, &out);
                    } while (UF2_isTimedOut(r));
                    if (UF2_isError(r))
                        goto error;
                    append(&c, &cap, tmp, out.pos);
                } while (r);
            }
        }
        do {
            UF2_outBuffer out = { tmp, outChunk, 0 };
            do {
                r = UF2_endStream(cs, &out);
            } while (UF2_isTimedOut(r));
            if (UF2_isError(r))
                goto error;
            append(&c, &cap, tmp, out.pos);
        } while (r);
    }
    /* an empty result still needs a buffer, so that NULL means failure */
    if (c.data == NULL)
        c.data = malloc(1);
    goto done;
error:
    FAIL("streamed .xz compression, mode %c level %d: %s", mode, level, UF2_getErrorName(r));
    free(c.data);
    c.data = NULL;
    c.size = 0;
done:
    UF2_freeCStream(cs);
    free(tmp);
    return c;
}

static buffer compressStreamXz(buffer src, char mode, int level, unsigned threads, unsigned check,
    size_t inChunk, size_t outChunk)
{
    return compressStreamXzEx(src, mode, level, threads, check, inChunk, outChunk, 0, 0);
}

/* Walk the Block Headers of a single-Stream .xz file. Returns the number of
 * blocks if every header states both sizes, else -1. */
static int countSizedBlocks(buffer c)
{
    static const size_t checkSizes[16] = { 0, 4, 4, 4, 8, 8, 8, 16, 16, 16, 32, 32, 32, 64, 64, 64 };
    if (c.size < 12)
        return -1;
    size_t const checkSize = checkSizes[c.data[7] & 15];
    size_t p = 12;
    int blocks = 0;
    while (p < c.size && c.data[p] != 0) {
        size_t const headerSize = ((size_t)c.data[p] + 1) * 4;
        if ((c.data[p + 1] & 0xC0) != 0xC0)
            return -1;
        unsigned long long cSize = 0;
        unsigned shift = 0;
        size_t q = p + 2;
        do {
            cSize |= (unsigned long long)(c.data[q] & 0x7F) << shift;
            shift += 7;
        } while (c.data[q++] & 0x80);
        p += headerSize + (size_t)cSize;
        p += (4 - (cSize & 3)) & 3;
        p += checkSize;
        ++blocks;
    }
    return blocks;
}

/* ---------- mutation ---------- */

/* Flip every bit of the chosen bytes of c, and truncate it at many lengths.
 * Nothing may decode to completion with output other than orig. */
static void mutate(const char *name, buffer c, buffer orig, size_t stride)
{
    unsigned char *const out = malloc(orig.size + 64);
    size_t const cap = orig.size + 64;
    UF2_DStream *const ds = UF2_createDStream();
    int bad = 0, n = 0;

    for (size_t i = 0; i < c.size; ++i) {
        /* every byte of the first 64 and last 64, which hold the Stream Header, the
         * first Block Header, the Index and the Footer; a sample of the rest */
        if (i >= 64 && i + 64 < c.size && i % stride)
            continue;
        for (int bit = 0; bit < 8; ++bit) {
            c.data[i] ^= (unsigned char)(1 << bit);
            size_t r = decodeOneShot(c, out, orig.size, (i & 1) ? 4 : 1);
            ++n;
            if (!UF2_isError(r) && (r != orig.size || memcmp(out, orig.data, orig.size))) {
                if (bad++ < 3)
                    FAIL("%s: byte %zu bit %d flipped: one-shot success with wrong output", name, i, bit);
            }
            size_t outSize = 0;
            r = decodeStream(ds, c, out, cap, 4096, 4096, &outSize);
            ++n;
            if (r == 0 && (outSize != orig.size || memcmp(out, orig.data, orig.size))) {
                if (bad++ < 3)
                    FAIL("%s: byte %zu bit %d flipped: streamed success with wrong output", name, i, bit);
            }
            c.data[i] ^= (unsigned char)(1 << bit);
        }
    }
    for (size_t t = 0; t < c.size; t += 1 + c.size / 500) {
        buffer const part = { c.data, t };
        size_t outSize = 0;
        ++n;
        if (!UF2_isError(decodeOneShot(part, out, orig.size, 1))) {
            if (bad++ < 3)
                FAIL("%s: truncated to %zu bytes: one-shot success", name, t);
        }
        ++n;
        if (decodeStream(ds, part, out, cap, 4096, 4096, &outSize) == 0) {
            if (bad++ < 3)
                FAIL("%s: truncated to %zu bytes: streamed success", name, t);
        }
    }
    if (bad > 3)
        FAIL("%s: %d more mutation failures", name, bad - 3);
    cases += n;
    UF2_freeDStream(ds);
    free(out);
}

#ifndef UF2_SINGLETHREAD
/* ---------- UF2_cancelDStream() from another thread ---------- */

static UF2_DStream *cancelTarget;

static void delayMs(unsigned ms)
{
#if defined(_WIN32)
    Sleep(ms);
#else
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
#endif
}

/* Cancels the stream that the main thread is decoding. The delay lets the main
 * thread queue the job first, so that the canceler finds the pool busy. */
static void *cancelFromOtherThread(void *arg)
{
    (void)arg;
    delayMs(1);
    UF2_cancelDStream(cancelTarget);
    return NULL;
}
#endif

/* ---------- memory ---------- */

/* Large allocations (dictionaries) go through these, so that a test can see whether a stream
 * made the decoder reserve anything. UF2_setLargeAllocator() only takes effect before the first
 * allocation, so they are installed at the start of main() and stay for the whole run. */
static size_t largeAllocs = 0;
static size_t largeBytes = 0;

static void *countingAlloc(size_t size)
{
    ++largeAllocs;
    largeBytes += size;
    return malloc(size);
}

static void countingFree(void *address)
{
    free(address);
}

/* The dictionary size that a property byte states. */
static size_t dictSizeFromProp(unsigned char prop)
{
    prop &= 0x3F;
    if (prop > 40)
        return 0;
    return prop == 40 ? (size_t)-1 : (((size_t)2 | (prop & 1)) << (prop / 2 + 11));
}

/* The dictionary size byte of the first block of an .xz stream, 0xFF if its filter is not a lone LZMA2. */
static unsigned xzDictProp(buffer c)
{
    size_t q = 14;   /* after the header size byte and the block flags */
    unsigned const flags = c.data[13];
    if (c.size < 20 || (flags & 0x3C) || (flags & 0x03))
        return 0xFF;
    if (flags & 0x40)
        while (c.data[q++] & 0x80)
            ;
    if (flags & 0x80)
        while (c.data[q++] & 0x80)
            ;
    if (c.data[q] != 0x21 || c.data[q + 1] != 1)
        return 0xFF;
    return c.data[q + 2];
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <fixture dir> [output dir]\n", argv[0]);
        return 2;
    }
    /* unbuffered, so that a crash still shows how far the run got */
    setvbuf(stdout, NULL, _IONBF, 0);
    /* before the first allocation: the dictionaries are counted from here on */
    if (UF2_isError(UF2_setLargeAllocator(countingAlloc, countingFree)))
        FAIL("UF2_setLargeAllocator() failed");
    const char *const dir = argv[1];
    const char *const outDir = argc > 2 ? argv[2] : NULL;

    /* ---- files written by xz and 7-Zip ---- */
    buffer const data = readFile(dir, "data.txt");
    buffer const empty = readFile(dir, "empty.orig");
    buffer const one = readFile(dir, "one.orig");
    buffer const data2 = concat(data, data);
    static const struct {
        const char *file;
        int orig;           /* 0 data.txt, 1 empty, 2 one byte, 3 data.txt twice */
        expectation e;
        int streamIncomplete;
    } fixtures[] = {
        { "crc32.xz", 0, EXPECT_OK, 0 },
        { "crc64.xz", 0, EXPECT_OK, 0 },
        { "none.xz", 0, EXPECT_OK, 0 },
        { "preset0.xz", 0, EXPECT_OK, 0 },
        { "preset9e.xz", 0, EXPECT_OK, 0 },
        { "blocks_sizes.xz", 0, EXPECT_OK, 0 },     /* 5 blocks, sizes in the headers: decoded in parallel */
        { "blocks_nosizes.xz", 0, EXPECT_OK, 0 },   /* 5 blocks, no sizes: decoded in order */
        { "7z.xz", 0, EXPECT_OK, 0 },
        { "empty.xz", 1, EXPECT_OK, 0 },
        { "one.xz", 2, EXPECT_OK, 0 },
        { "concat.xz", 3, EXPECT_OK, 0 },           /* two Streams and Stream Padding */
        { "sha256.xz", 0, EXPECT_UNSUPPORTED, 0 },
        { "bcj.xz", 0, EXPECT_UNSUPPORTED, 0 },
        { "delta.xz", 0, EXPECT_UNSUPPORTED, 0 },
        { "pad3.xz", 0, EXPECT_CORRUPT, 1 },        /* Stream Padding not a multiple of four */
        { "junk.xz", 0, EXPECT_CORRUPT, 0 },        /* bytes after the Stream */
    };
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); ++i) {
        buffer const origs[] = { data, empty, one, data2 };
        buffer c = readFile(dir, fixtures[i].file);
        checkDecode(fixtures[i].file, c, origs[fixtures[i].orig], fixtures[i].e, fixtures[i].streamIncomplete);
        free(c.data);
    }
    printf("fixtures: %d cases, %d failures\n", cases, failures);

    /* ---- the library's own .xz, one-shot ---- */
    buffer const input = makeInput(3 * 1024 * 1024 + 12345);
    static const int levels[] = { 1, 6 };
    static const unsigned checks[] = { 0, 1, 4 };
    for (int l = 0; l < 2; ++l) {
        for (int k = 0; k < 3; ++k) {
            for (size_t bs = 0; bs <= 1; ++bs) {
                char name[64];
                snprintf(name, sizeof(name), "one-shot level %d check %u block %s", levels[l], checks[k], bs ? "1 MiB" : "default");
                buffer c = compressXz(input, levels[l], checks[k], bs << 20, 2, 0);
                ++cases;
                if (UF2_isError(c.size)) {
                    FAIL("%s: %s", name, UF2_getErrorName(c.size));
                    free(c.data);
                    continue;
                }
                checkDecode(name, c, input, EXPECT_OK, 0);
                if (l == 1 && k == 2)
                    writeFile(outDir, bs ? "oneshot_blocks.xz" : "oneshot.xz", c);
                free(c.data);
            }
        }
    }
    /* one block with dictionary resets inside it (level 1 has a 1 MiB dictionary;
     * a reset after every dictionary, and an 8 MiB block): the multi-threaded
     * decoder splits it at the resets and runs the check over each part */
    for (int k = 0; k < 3; ++k) {
        char name[80];
        snprintf(name, sizeof(name), "one-shot one block with resets inside, check %u", checks[k]);
        buffer c;
        size_t const cap = UF2_compressBound(input.size);
        c.data = malloc(cap);
        UF2_CCtx *const cctx = UF2_createCCtxMt(2);
        UF2_CCtx_setParameter(cctx, UF2_p_compressionLevel, 1);
        UF2_CCtx_setParameter(cctx, UF2_p_resetInterval, 1);
        UF2_CCtx_setParameter(cctx, UF2_p_format, UF2_format_xz);
        UF2_CCtx_setParameter(cctx, UF2_p_xzCheck, checks[k]);
        UF2_CCtx_setParameter(cctx, UF2_p_xzBlockSize, (size_t)8 << 20);
        c.size = UF2_compressCCtx(cctx, c.data, cap, input.data, input.size, 0);
        UF2_freeCCtx(cctx);
        ++cases;
        if (UF2_isError(c.size))
            FAIL("%s: %s", name, UF2_getErrorName(c.size));
        else
            checkDecode(name, c, input, EXPECT_OK, 0);
        free(c.data);
    }
    {
        buffer c = compressXz(empty, 6, 4, 0, 1, 0);
        ++cases;
        if (UF2_isError(c.size)) {
            FAIL("one-shot empty input: %s", UF2_getErrorName(c.size));
        }
        else {
            checkDecode("one-shot empty input", c, empty, EXPECT_OK, 0);
            writeFile(outDir, "oneshot_empty.xz", c);
        }
        free(c.data);
    }
    /* UF2_compressBound() must hold for incompressible input in the smallest blocks */
    {
        buffer noise;
        noise.size = 2 * 1024 * 1024 + 777;
        noise.data = malloc(noise.size);
        unsigned long long s = 1;
        for (size_t i = 0; i < noise.size; ++i) {
            s = s * 6364136223846793005ULL + 1442695040888963407ULL;
            noise.data[i] = (unsigned char)(s >> 56);
        }
        buffer c = compressXz(noise, 6, 4, 1 << 20, 2, UF2_compressBound(noise.size));
        ++cases;
        if (UF2_isError(c.size))
            FAIL("incompressible input in 1 MiB blocks into UF2_compressBound() bytes: %s", UF2_getErrorName(c.size));
        else
            checkDecode("incompressible input", c, noise, EXPECT_OK, 0);
        free(c.data);
        free(noise.data);
    }
    {
        UF2_CCtx *const cctx = UF2_createCCtx();
        ++cases;
        if (!UF2_isError(UF2_CCtx_setParameter(cctx, UF2_p_xzBlockSize, UF2_XZ_BLOCKSIZE_MIN - 1)))
            FAIL("UF2_p_xzBlockSize accepted a size below UF2_XZ_BLOCKSIZE_MIN");
        ++cases;
        if (!UF2_isError(UF2_CCtx_setParameter(cctx, UF2_p_xzCheck, 10)))
            FAIL("UF2_p_xzCheck accepted SHA-256");
        UF2_freeCCtx(cctx);
    }
    printf("one-shot .xz: %d cases, %d failures\n", cases, failures);

    /* ---- the library's own .xz, streamed ---- */
    static const char modes[] = { 's', 'f', 'z', 'a' };
    static const char *const modeFiles[] = { "stream.xz", "stream_flush.xz", "stream_zerocopy.xz", "stream_async.xz" };
    for (int m = 0; m < 4; ++m) {
        for (int l = 0; l < 2; ++l) {
            char name[64];
            snprintf(name, sizeof(name), "streamed mode %c level %d", modes[m], levels[l]);
            buffer c = compressStreamXz(input, modes[m], levels[l], 1 + (unsigned)l, 4, 100000, 7777);
            ++cases;
            if (c.data == NULL)
                continue;
            checkDecode(name, c, input, EXPECT_OK, 0);
            if (l == 0)
                writeFile(outDir, modeFiles[m], c);
            free(c.data);
        }
    }
    /* UF2_p_xzSizedHeaders: blocks held until they end, so that every header states
     * both sizes; a reset after every 1 MiB dictionary makes several blocks */
    for (int m = 0; m < 4; ++m) {
        for (int k = 0; k < 3; ++k) {
            char name[80];
            snprintf(name, sizeof(name), "streamed with sizes, mode %c check %u", modes[m], checks[k]);
            buffer c = compressStreamXzEx(input, modes[m], 1, 2, checks[k], 100000, 7777, 1, 1);
            ++cases;
            if (c.data == NULL)
                continue;
            int const blocks = countSizedBlocks(c);
            ++cases;
            if (blocks < 3)
                FAIL("%s: %d blocks with both sizes stated, expected at least 3", name, blocks);
            checkDecode(name, c, input, EXPECT_OK, 0);
            if (k == 2)
                writeFile(outDir, m == 0 ? "stream_sized.xz" : m == 1 ? "stream_sized_flush.xz" : m == 2 ? "stream_sized_zerocopy.xz" : "stream_sized_async.xz", c);
            free(c.data);
        }
    }
    {
        /* one byte at a time in and out */
        buffer c = compressStreamXzEx(data, 's', 6, 1, 4, 1, 1, 1, 0);
        ++cases;
        if (c.data != NULL) {
            if (countSizedBlocks(c) != 1)
                FAIL("streamed with sizes, 1-byte buffers: block header without sizes");
            checkDecode("streamed with sizes, 1-byte buffers", c, data, EXPECT_OK, 0);
            free(c.data);
        }
    }
    {
        buffer c = compressStreamXz(one, 's', 6, 1, 1, 1, 1);
        ++cases;
        if (c.data != NULL) {
            checkDecode("streamed one byte, 1-byte buffers", c, one, EXPECT_OK, 0);
            free(c.data);
        }
        c = compressStreamXz(empty, 's', 6, 1, 0, 1, 1);
        ++cases;
        if (c.data != NULL) {
            checkDecode("streamed empty input", c, empty, EXPECT_OK, 0);
            writeFile(outDir, "stream_empty.xz", c);
            free(c.data);
        }
    }
    printf("streamed .xz: %d cases, %d failures\n", cases, failures);

    /* ---- regressions ---- */
    {
        /* A native stream whose property byte has the hash flag and an invalid
         * dictionary size crashed the streaming decoder (fixed in 1.4.0). */
        static unsigned char bad[] = { 0xFF, 0x00 };
        buffer const c = { bad, sizeof(bad) };
        unsigned char out[16];
        size_t outSize;
        UF2_DStream *const ds = UF2_createDStream();
        ++cases;
        size_t const r = decodeStream(ds, c, out, sizeof(out), 64, 16, &outSize);
        if (!UF2_isError(r))
            FAIL("native stream FF 00: expected an error, got %s", r ? "unfinished" : "finished");
        UF2_freeDStream(ds);
    }
    {
        /* A native stream of two LZMA chunks where the first declares a larger
         * packed size than its LZMA data uses: the chunk reaches a clean end
         * early, leaving packed bytes unconsumed. The one-shot and single-
         * threaded stream decoders stopped at a stray byte inside the chunk,
         * while the multi-threaded stream decoder, which locates chunks by their
         * packed size, read on into the second chunk, so the decoders disagreed
         * on the same corrupt input. A completed LZMA chunk must now consume its
         * whole packed size (fixed in 1.6.2; found by the differential fuzzer). */
        static unsigned char bad[] = {
            0x00, 0xE0, 0x02, 0x00, 0x01, 0x00, 0x2F, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x47, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF5, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0xE1, 0x8B, 0x4E, 0x24, 0x57, 0xEB, 0x00, 0x00, 0x00,
            0x08, 0x00, 0x01, 0x00, 0x52, 0xB0, 0x00, 0x10, 0x32, 0x00, 0x03, 0x00,
            0x00, 0x00, 0x20, 0x80, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xD9, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xF5, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        };
        buffer const c = { bad, sizeof(bad) };
        /* Capacity beyond the (over-)declared size so no path stops short on
         * space before reaching the chunk's completion check. */
        buffer const orig = { NULL, (size_t)1 << 21 };
        checkDecode("native chunk short packed size", c, orig, EXPECT_CORRUPT, 0);
    }
    {
        /* An .xz Stream Footer whose Backward Size is 0x3FFFFFFF. The Index size
         * is (size + 1) * 4 = 0x100000000, which is 0 in a 32-bit size_t: the
         * Index was taken as empty and its CRC was computed over the whole
         * address space, crashing 32-bit builds. The size must be checked in
         * 64 bits. The footer CRC is chosen so that its first byte is 0. */
        static unsigned char bad[] = {
            0xFD, 0x37, 0x7A, 0x58, 0x5A, 0x00, 0x79, 0x00, 0xFA, 0xC2, 0x1F, 0x94,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0xAB, 0xAD, 0x90, 0xFF, 0xFF, 0xFF, 0x3F,
            0x79, 0x00, 0x59, 0x5A,
        };
        ++cases;
        unsigned long long const size = UF2_findDecompressedSize(bad, sizeof(bad));
        if (size != UF2_CONTENTSIZE_ERROR)
            FAIL("xz Backward Size 0x3FFFFFFF: UF2_findDecompressedSize() gave %llu, expected an error", size);
    }
    {
        /* A multi-threaded DStream with a timeout decodes in decompressThread.
         * Three calls that make no progress made that worker call
         * UF2_cancelDStream(), which waits for decompressThread to fall idle
         * from inside its own worker: the call never returned, and freeing the
         * stream hung. The fourth call must fail with the buffer error. */
        UF2_DStream *const ds = UF2_createDStreamMt(4);
        static unsigned char const prop = 0x00;    /* a native property byte, no chunk yet */
        unsigned char out[16];
        UF2_inBuffer input = { &prop, 1, 0 };
        UF2_outBuffer output = { out, sizeof(out), 0 };
        size_t r = 0;
        ++cases;
        if (ds == NULL || UF2_isError(UF2_setDStreamTimeout(ds, 5000))) {
            FAIL("MT DStream with timeout: setup failed");
        }
        else {
            for (int i = 0; i < 4; ++i) {
                r = UF2_decompressStream(ds, &output, &input);
                if (UF2_isTimedOut(r)) {
                    /* the worker is stuck: freeing the stream would hang here */
                    FAIL("MT DStream with timeout: call %d timed out", i + 1);
                    exit(1);
                }
            }
            if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_buffer)
                FAIL("MT DStream with timeout: fourth call gave %s, expected the buffer error", UF2_getErrorName(r));
            UF2_freeDStream(ds);
        }
    }
    {
        /* An .xz file that lost its first four bytes starts with 5A 00, the tail
         * of the .xz magic. Read as a native stream that is a property byte and
         * an end marker: an empty stream, so the truncated file decoded to
         * success with no data. Bit 6 of a property byte is never valid, and a
         * property byte with it set is rejected. */
        buffer const full = readFile(dir, "crc64.xz");
        buffer const c = { full.data + 4, full.size - 4 };
        buffer const orig = { NULL, 1 };
        unsigned long long const size = UF2_findDecompressedSize(c.data, c.size);
        checkDecode("truncated .xz without its magic", c, orig, EXPECT_CORRUPT, 0);
        ++cases;
        if (size != UF2_CONTENTSIZE_ERROR)
            FAIL("truncated .xz: UF2_findDecompressedSize() gave %llu, expected an error", size);
        free(full.data);
    }
#ifndef UF2_SINGLETHREAD
    {
        /* UF2_cancelDStream() from another thread, while the caller waits in
         * UF2_decompressStream() for the decompression thread. Both wait for
         * that pool to fall idle, and when the job finished the pool woke only
         * one of them: the caller's timeout wait took the wakeup, and the
         * canceler stayed blocked for a pool that was already idle, so the
         * join below never returned. The pool now wakes every waiter. */
        buffer const orig = makeInput(16 << 20);
        buffer const c = compressXz(orig, 1, 0, 0, 4, 0);
        unsigned char *const out = (unsigned char *)malloc(orig.size);
        ++cases;
        if (out == NULL || c.data == NULL) {
            FAIL("cancel from another thread: setup failed");
        }
        else {
            for (int i = 0; i < 4; ++i) {
                UF2_DStream *const ds = UF2_createDStreamMt(4);
                UF2_pthread_t th;
                UF2_inBuffer input = { c.data, c.size, 0 };
                UF2_outBuffer output = { out, orig.size, 0 };
                size_t r;
                if (ds == NULL) {
                    FAIL("cancel from another thread: setup failed");
                    break;
                }
                cancelTarget = ds;
                if (UF2_isError(UF2_setDStreamTimeout(ds, 30000))
                    || UF2_pthread_create(&th, NULL, cancelFromOtherThread, NULL) != 0) {
                    FAIL("cancel from another thread: setup failed");
                    UF2_freeDStream(ds);
                    break;
                }
                r = UF2_decompressStream(ds, &output, &input);
                if (UF2_isTimedOut(r)) {
                    /* the worker is stuck: joining or freeing would hang here */
                    FAIL("cancel from another thread: timed out");
                    exit(1);
                }
                UF2_pthread_join(th, NULL);
                if (UF2_isError(r) && UF2_getErrorCode(r) != UF2_error_canceled)
                    FAIL("cancel from another thread: %s", UF2_getErrorName(r));
                else if (r == 0 && (output.pos != orig.size || memcmp(out, orig.data, orig.size) != 0))
                    FAIL("cancel from another thread: finished with wrong output");
                UF2_freeDStream(ds);
            }
        }
        free(out);
        free(c.data);
        free(orig.data);
    }
#endif
    {
        /* A NULL buffer with a non-zero size is a caller error, and every entry
         * point used to dereference the pointer. Each must return an error
         * instead; a NULL buffer with a zero size is still valid. */
        static unsigned char const src[] = "0123456789";
        unsigned char good[64];
        unsigned char out[64];
        size_t const goodSize = UF2_compress(good, sizeof(good), src, sizeof(src) - 1, 1);
        UF2_inBuffer in10 = { src, sizeof(src) - 1, 0 };
        UF2_inBuffer inGood = { good, goodSize, 0 };
        UF2_inBuffer nullIn = { NULL, 1, 0 };
        UF2_outBuffer nullOut = { NULL, 8, 0 };
        UF2_outBuffer ob = { out, sizeof(out), 0 };
        UF2_CCtx *cctx;
        UF2_DCtx *dctx;
        UF2_CStream *fcs;
        UF2_DStream *fds;
        ++cases;
        if (UF2_isError(goodSize))
            FAIL("NULL buffers: setup failed");
        else {
            /* a NULL source */
            if (UF2_findDecompressedSize(NULL, 1) != UF2_CONTENTSIZE_ERROR)
                FAIL("UF2_findDecompressedSize(NULL, 1): expected an error");
            EXPECT_ERR("UF2_decompress(dst, cap, NULL, 1)", UF2_decompress(out, sizeof(out), NULL, 1), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_decompressMt(dst, cap, NULL, 1, 2)", UF2_decompressMt(out, sizeof(out), NULL, 1, 2), UF2_error_srcSize_wrong);
            dctx = UF2_createDCtx();
            EXPECT_ERR("UF2_decompressDCtx(dctx, dst, cap, NULL, 1)", UF2_decompressDCtx(dctx, out, sizeof(out), NULL, 1), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_decompressDCtx(dctx, NULL, cap, valid)", UF2_decompressDCtx(dctx, NULL, sizeof(out), good, goodSize), UF2_error_dstSize_tooSmall);
            UF2_freeDCtx(dctx);
            EXPECT_ERR("UF2_compress(dst, cap, NULL, 1, 1)", UF2_compress(out, sizeof(out), NULL, 1, 1), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_compressMt(dst, cap, NULL, 1, 1, 2)", UF2_compressMt(out, sizeof(out), NULL, 1, 1, 2), UF2_error_srcSize_wrong);
            cctx = UF2_createCCtx();
            EXPECT_ERR("UF2_compressCCtx(cctx, dst, cap, NULL, 1, 1)", UF2_compressCCtx(cctx, out, sizeof(out), NULL, 1, 1), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_compressCCtx(cctx, NULL, cap, src, 10, 1)", UF2_compressCCtx(cctx, NULL, sizeof(out), src, sizeof(src) - 1, 1), UF2_error_dstSize_tooSmall);
            UF2_freeCCtx(cctx);
            /* a NULL destination */
            EXPECT_ERR("UF2_decompress(NULL, cap, valid)", UF2_decompress(NULL, sizeof(out), good, goodSize), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_decompressMt(NULL, cap, valid, 2)", UF2_decompressMt(NULL, sizeof(out), good, goodSize, 2), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_compress(NULL, cap, src, 10, 1)", UF2_compress(NULL, sizeof(out), src, sizeof(src) - 1, 1), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_compressMt(NULL, cap, src, 10, 1, 2)", UF2_compressMt(NULL, sizeof(out), src, sizeof(src) - 1, 1, 2), UF2_error_dstSize_tooSmall);
            /* the streaming functions */
            fcs = UF2_createCStream();
            UF2_initCStream(fcs, 1);
            EXPECT_ERR("UF2_compressStream(in = {NULL, 1})", UF2_compressStream(fcs, &ob, &nullIn), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_compressStream(out = {NULL, 8})", UF2_compressStream(fcs, &nullOut, &in10), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_flushStream(out = {NULL, 8})", UF2_flushStream(fcs, &nullOut), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_endStream(out = {NULL, 8})", UF2_endStream(fcs, &nullOut), UF2_error_dstSize_tooSmall);
            EXPECT_ERR("UF2_copyCStreamOutput(out = {NULL, 8})", UF2_copyCStreamOutput(fcs, &nullOut), UF2_error_dstSize_tooSmall);
            UF2_freeCStream(fcs);
            fds = UF2_createDStream();
            UF2_initDStream(fds);
            EXPECT_ERR("UF2_decompressStream(in = {NULL, 1})", UF2_decompressStream(fds, &ob, &nullIn), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_decompressStream(out = {NULL, 8})", UF2_decompressStream(fds, &nullOut, &inGood), UF2_error_dstSize_tooSmall);
            UF2_freeDStream(fds);
            /* with a timeout the job would run in decompressThread */
            fds = UF2_createDStreamMt(4);
            UF2_initDStream(fds);
            UF2_setDStreamTimeout(fds, 5000);
            EXPECT_ERR("UF2_decompressStream with timeout (in = {NULL, 1})", UF2_decompressStream(fds, &ob, &nullIn), UF2_error_srcSize_wrong);
            EXPECT_ERR("UF2_decompressStream with timeout (out = {NULL, 8})", UF2_decompressStream(fds, &nullOut, &inGood), UF2_error_dstSize_tooSmall);
            UF2_freeDStream(fds);
        }
    }
    {
        /* A failed UF2_compressCCtx() left the context with its parameters
         * locked: later UF2_CCtx_setParameter() calls failed with stage_wrong,
         * and the next UF2_compressCCtx() ignored the level asked for. */
        buffer const orig = makeInput(8192);
        size_t const bound = UF2_compressBound(orig.size);
        unsigned char *const out = (unsigned char *)malloc(bound);
        unsigned char *const ref = (unsigned char *)malloc(bound);
        UF2_CCtx *const cctx = UF2_createCCtx();
        size_t const refSize = (ref != NULL) ? UF2_compress(ref, bound, orig.data, orig.size, 6) : 0;
        ++cases;
        if (cctx == NULL || out == NULL || ref == NULL || UF2_isError(refSize)) {
            FAIL("failed compression: setup failed");
        }
        else {
            size_t const bad = UF2_compressCCtx(cctx, out, 8, orig.data, orig.size, 1);
            size_t r;
            if (!UF2_isError(bad) || UF2_getErrorCode(bad) != UF2_error_dstSize_tooSmall)
                FAIL("failed compression: a capacity of 8 bytes gave %s, expected dstSize_tooSmall",
                    UF2_isError(bad) ? UF2_getErrorName(bad) : "no error");
            if (UF2_isError(UF2_CCtx_setParameter(cctx, UF2_p_compressionLevel, 6)))
                FAIL("failed compression: the parameters are still locked");
            r = UF2_compressCCtx(cctx, out, bound, orig.data, orig.size, 6);
            if (r != refSize || memcmp(out, ref, refSize) != 0)
                FAIL("failed compression: level 6 after the failure gave %zu bytes, expected %zu", r, refSize);
        }
        UF2_freeCCtx(cctx);
        free(ref);
        free(out);
        free(orig.data);
    }
    {
        /* The streaming decoder reserves the dictionary stated in the stream header before it
         * decodes any data, so a few bytes of untrusted input can make it reserve gigabytes.
         * UF2_setDStreamMemoryLimit() bounds it: a stream that declares a larger dictionary
         * fails with UF2_error_memLimit before anything is allocated, and the limit stays in
         * effect for the next streams of the same object. Without a limit nothing changes. */
        static unsigned char empty2M[] = { 0x12, 0x00 };    /* a 2 MiB dictionary, then the end marker */
        static unsigned char empty4G[] = { 0x28, 0x00 };    /* 4 GiB - 1, the largest there is */
        buffer const small = makeInput(20000);
        size_t const cap = small.size + 64;
        size_t const bound = UF2_compressBound(small.size);
        unsigned char *const out = malloc(cap);
        unsigned char *const native = malloc(bound);
        size_t const nativeSize = native ? UF2_compress(native, bound, small.data, small.size, 1) : 0;
        buffer const xz = compressXz(small, 6, 4, 0, 1, 0);
        unsigned const threads[] = { 1, 2 };
        ++cases;
        if (out == NULL || native == NULL || UF2_isError(nativeSize) || xz.data == NULL) {
            FAIL("decoder memory limit: setup failed");
        }
        else {
            buffer const c2M = { empty2M, sizeof(empty2M) };
            buffer const c4G = { empty4G, sizeof(empty4G) };
            buffer const cNative = { native, nativeSize };
            size_t const nativeDict = dictSizeFromProp(native[0]);
            size_t const xzDict = dictSizeFromProp((unsigned char)xzDictProp(xz));
            if (nativeDict < 2 || xzDict < 2)
                FAIL("decoder memory limit: unexpected dictionary size byte");
            for (int t = 0; t < 2; ++t) {
                UF2_DStream *const ds = UF2_createDStreamMt(threads[t]);
                size_t const allocsBefore = largeAllocs;
                size_t const bytesBefore = largeBytes;
                size_t outSize = 0, r;

                /* over the limit: refused, and nothing is reserved */
                UF2_setDStreamMemoryLimit(ds, nativeDict - 1);
                r = decodeStream(ds, cNative, out, cap, 4096, 4096, &outSize);
                if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_memLimit)
                    FAIL("decoder memory limit, %u thread(s): native stream gave %s, expected memLimit",
                        threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "no error");
                UF2_setDStreamMemoryLimit(ds, xzDict - 1);
                r = decodeStream(ds, xz, out, cap, 4096, 4096, &outSize);
                if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_memLimit)
                    FAIL("decoder memory limit, %u thread(s): .xz stream gave %s, expected memLimit",
                        threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "no error");
                UF2_setDStreamMemoryLimit(ds, (size_t)64 << 10);
                r = decodeStream(ds, c4G, out, cap, 64, 64, &outSize);
                if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_memLimit)
                    FAIL("decoder memory limit, %u thread(s): 4 GiB - 1 gave %s, expected memLimit",
                        threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "no error");
                EXPECT_ERR("UF2_initDStream_withProp() with a 2 MiB dictionary and a 64 KiB limit",
                    UF2_initDStream_withProp(ds, 0x12), UF2_error_memLimit);
                if (largeAllocs != allocsBefore)
                    FAIL("decoder memory limit, %u thread(s): %zu allocation(s) for streams over the limit",
                        threads[t], largeAllocs - allocsBefore);

                /* exactly the limit: decoded, and on one thread the reservation is that dictionary */
                UF2_setDStreamMemoryLimit(ds, nativeDict);
                r = decodeStream(ds, cNative, out, cap, 4096, 4096, &outSize);
                if (r != 0 || outSize != small.size || memcmp(out, small.data, small.size))
                    FAIL("decoder memory limit, %u thread(s): native stream at the limit: %s", threads[t],
                        UF2_isError(r) ? UF2_getErrorName(r) : (r ? "unfinished" : "wrong output"));
                if (threads[t] == 1 && (largeAllocs != allocsBefore + 1 || largeBytes - bytesBefore != nativeDict))
                    FAIL("decoder memory limit: the native stream reserved %zu bytes in %zu allocation(s), expected one dictionary of %zu",
                        largeBytes - bytesBefore, largeAllocs - allocsBefore, nativeDict);

                /* the limit is still in effect for the next stream of the same object */
                r = decodeStream(ds, c4G, out, cap, 64, 64, &outSize);
                if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_memLimit)
                    FAIL("decoder memory limit, %u thread(s): 4 GiB - 1 after the native stream gave %s, expected memLimit",
                        threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "no error");

                /* the .xz path has its own check */
                UF2_setDStreamMemoryLimit(ds, xzDict - 1);
                r = decodeStream(ds, xz, out, cap, 4096, 4096, &outSize);
                if (!UF2_isError(r) || UF2_getErrorCode(r) != UF2_error_memLimit)
                    FAIL("decoder memory limit, %u thread(s): .xz stream gave %s, expected memLimit",
                        threads[t], UF2_isError(r) ? UF2_getErrorName(r) : "no error");
                UF2_setDStreamMemoryLimit(ds, xzDict);
                r = decodeStream(ds, xz, out, cap, 4096, 4096, &outSize);
                if (r != 0 || outSize != small.size || memcmp(out, small.data, small.size))
                    FAIL("decoder memory limit, %u thread(s): .xz stream at the limit: %s", threads[t],
                        UF2_isError(r) ? UF2_getErrorName(r) : (r ? "unfinished" : "wrong output"));

                /* 0 removes it */
                UF2_setDStreamMemoryLimit(ds, 0);
                r = decodeStream(ds, c2M, out, cap, 64, 64, &outSize);
                if (r != 0)
                    FAIL("decoder memory limit, %u thread(s): 2 MiB stream without a limit: %s", threads[t],
                        UF2_isError(r) ? UF2_getErrorName(r) : "unfinished");
                UF2_freeDStream(ds);
            }
            /* a new stream object has no limit until one is set */
            {
                UF2_DStream *const ds = UF2_createDStream();
                size_t outSize = 0;
                size_t const r = decodeStream(ds, c2M, out, cap, 64, 64, &outSize);
                if (r != 0)
                    FAIL("decoder memory limit: 2 MiB stream on a new object: %s", UF2_isError(r) ? UF2_getErrorName(r) : "unfinished");
                UF2_freeDStream(ds);
            }
        }
        free(xz.data);
        free(native);
        free(out);
        free(small.data);
    }
    /* A two byte repeat that begins at the end of the first block and runs into the
     * next one: the match finder left those positions with a length of 0, and
     * compression never returned. Every start position around the boundary is
     * tried, since the phase of the repeat decides which one is affected. */
    {
        size_t const M = (size_t)1 << 20;
        size_t const size = 2 * M;
        size_t const cap = UF2_compressBound(size) + 1024;
        unsigned char *const in = malloc(size);
        unsigned char *const comp = malloc(cap);
        unsigned char *const back = malloc(size);
        unsigned long long s = 0x9E3779B97F4A7C15ULL;
        for (size_t i = 0; i < size; ++i) {
            s = s * 6364136223846793005ULL + 1442695040888963407ULL;
            in[i] = (unsigned char)(s >> 56);
        }
        unsigned char *const saved = malloc(1024);
        for (int offset = -4; offset <= 1; ++offset) {
            unsigned char *const at = in + M + offset;
            memcpy(saved, at, 602);
            for (size_t i = 0; i < 601; ++i)
                at[i] = (i & 1) ? '1' : ' ';
            for (unsigned threads = 1; threads <= 4; threads += 3) {
                ++cases;
#if !defined(_WIN32)
                alarm(300); /* a hang is the failure being tested for */
#endif
                size_t const c = UF2_compressMt(comp, cap, in, size, 1, threads);
#if !defined(_WIN32)
                alarm(0);
#endif
                size_t const d = UF2_isError(c) ? c : UF2_decompress(back, size, comp, c);
                if (UF2_isError(d) || d != size || memcmp(back, in, size))
                    FAIL("2 byte repeat across a block, offset %d, %u thread(s): %s", offset,
                        threads, UF2_isError(d) ? UF2_getErrorName(d) : "wrong output");
            }
            memcpy(at, saved, 602);
        }
        free(saved);
        free(in);
        free(comp);
        free(back);
    }
    printf("regressions: %d cases, %d failures\n", cases, failures);

    /* ---- mutation ---- */
    {
        buffer c = readFile(dir, "blocks_sizes.xz");
        mutate("blocks_sizes.xz", c, data, 3);
        free(c.data);
        c = compressXz(data, 6, 4, 0, 1, 0);
        mutate("own .xz", c, data, 3);
        free(c.data);
    }
    printf("mutation: %d cases, %d failures\n", cases, failures);

    free(input.data);
    free(data2.data);
    free(data.data);
    free(empty.data);
    free(one.data);
    printf("%s: %d cases, %d failures\n", failures ? "FAILED" : "passed", cases, failures);
    return failures != 0;
}
