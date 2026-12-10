/* Regression test for the property byte of the streaming decoder.
 *
 * FL2_decompressStream() used to ignore the result of FL2_initDStream_prop():
 * after a rejected property byte or a failed dictionary allocation it went on
 * with an uninitialized decoder. A two byte stream with the hash flag and an
 * invalid dictionary size then dereferenced a NULL hash state (SIGSEGV), and a
 * stream whose dictionary could not be allocated was reported as a success
 * with no output.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fast-lzma2.h>

#define SRC_SIZE 100000
#define CMP_SIZE (SRC_SIZE + 4096)

static unsigned char src[SRC_SIZE];
static unsigned char cmp[CMP_SIZE];
static unsigned char nohash[CMP_SIZE];
static unsigned char out[SRC_SIZE + 64];
static size_t nohashSize;

static int checks = 0;
static int failures = 0;

static void fail(const char* what, unsigned prop)
{
    printf("FAIL: %s (property byte 0x%02X)\n", what, prop);
    ++failures;
}

static FL2_DStream* new_stream(unsigned nbThreads)
{
    FL2_DStream* const fds = FL2_createDStreamMt(nbThreads);
    if (fds == NULL) {
        printf("FAIL: could not create a DStream\n");
        exit(2);
    }
    FL2_initDStream(fds);
    return fds;
}

/* The reserved bit must be clear and the dictionary size must be 40 or less. */
static int is_invalid(unsigned prop)
{
    return (prop & 0x40) != 0 || (prop & 0x3F) > 40;
}

static void test_invalid_props(unsigned nbThreads)
{
    /* An end marker, then a chunk of data after it. */
    static const unsigned char tail[] = { 0x00, 0xE1, 0x00, 0x03, 0x00, 0x02, 0x5D, 0x00, 0x00, 0x00, 0x00 };
    unsigned prop;
    for (prop = 0; prop < 256; ++prop) {
        unsigned char in[1 + sizeof(tail)];
        FL2_inBuffer input;
        FL2_outBuffer output;
        FL2_DStream* fds;
        size_t r;
        if (!is_invalid(prop))
            continue;
        in[0] = (unsigned char)prop;
        memcpy(in + 1, tail, sizeof(tail));

        input.src = in; input.size = 2; input.pos = 0;
        output.dst = out; output.size = sizeof(out); output.pos = 0;
        fds = new_stream(nbThreads);
        r = FL2_decompressStream(fds, &output, &input);
        ++checks;
        if (!FL2_isError(r))
            fail("a stream with an invalid property byte was not rejected", prop);
        FL2_freeDStream(fds);

        input.src = in; input.size = sizeof(in); input.pos = 0;
        output.dst = out; output.size = sizeof(out); output.pos = 0;
        fds = new_stream(nbThreads);
        r = FL2_decompressStream(fds, &output, &input);
        ++checks;
        if (!FL2_isError(r))
            fail("a stream with data after an invalid property byte was not rejected", prop);
        FL2_freeDStream(fds);

        /* The public entry point that takes the property byte separately. */
        fds = FL2_createDStreamMt(nbThreads);
        r = FL2_initDStream_withProp(fds, (unsigned char)prop);
        ++checks;
        if (!FL2_isError(r))
            fail("FL2_initDStream_withProp() accepted an invalid property byte", prop);
        FL2_freeDStream(fds);
    }
}

/* Small dictionaries only: the decoder allocates them up front. */
static void test_valid_props(unsigned nbThreads)
{
    unsigned prop;
    for (prop = 0; prop <= 8; ++prop) {
        unsigned const variants[2] = { prop, prop | 0x80 };
        int v;
        for (v = 0; v < 2; ++v) {
            unsigned char in[2];
            FL2_inBuffer input;
            FL2_outBuffer output;
            FL2_DStream* fds;
            size_t r;
            in[0] = (unsigned char)variants[v];
            in[1] = 0x00;
            input.src = in; input.size = 2; input.pos = 0;
            output.dst = out; output.size = sizeof(out); output.pos = 0;
            fds = new_stream(nbThreads);
            r = FL2_decompressStream(fds, &output, &input);
            ++checks;
            if (FL2_isError(r))
                fail("an empty stream with a valid property byte was rejected", variants[v]);
            else if (v == 0 && r != 0)
                fail("an empty stream without a hash did not finish", variants[v]);
            FL2_freeDStream(fds);
        }
    }
}

static void stream_decode(FL2_DStream* fds, const char* what, const unsigned char* in, size_t inSize, size_t chunk)
{
    size_t inPos = 0, outPos = 0;
    int finished = 0, stalled = 0;
    while (!finished) {
        FL2_inBuffer input;
        FL2_outBuffer output;
        size_t n = inSize - inPos;
        size_t r;
        if (n > chunk)
            n = chunk;
        input.src = in + inPos; input.size = n; input.pos = 0;
        output.dst = out + outPos; output.size = sizeof(out) - outPos; output.pos = 0;
        r = FL2_decompressStream(fds, &output, &input);
        if (FL2_isError(r)) {
            printf("FAIL: %s: %s\n", what, FL2_getErrorName(r));
            ++failures;
            break;
        }
        inPos += input.pos;
        outPos += output.pos;
        if (r == 0)
            finished = 1;
        else if (input.pos == 0 && output.pos == 0) {
            if (++stalled > 3) {
                printf("FAIL: %s: no progress\n", what);
                ++failures;
                break;
            }
        }
        else {
            stalled = 0;
        }
    }
    ++checks;
    if (finished && (outPos != SRC_SIZE || memcmp(out, src, SRC_SIZE) != 0)) {
        printf("FAIL: %s: output differs (%zu bytes)\n", what, outPos);
        ++failures;
    }
}

static void stream_roundtrip(const char* what, const unsigned char* in, size_t inSize, unsigned nbThreads, size_t chunk)
{
    FL2_DStream* const fds = new_stream(nbThreads);
    stream_decode(fds, what, in, inSize, chunk);
    FL2_freeDStream(fds);
}

/* The same stream without its property byte, which the caller passes to
 * FL2_initDStream_withProp(). */
static void withprop_roundtrip(unsigned nbThreads)
{
    FL2_DStream* const fds = FL2_createDStreamMt(nbThreads);
    size_t const r = FL2_initDStream_withProp(fds, nohash[0]);
    ++checks;
    if (FL2_isError(r)) {
        printf("FAIL: FL2_initDStream_withProp(): %s\n", FL2_getErrorName(r));
        ++failures;
    }
    else {
        stream_decode(fds, "stream with the property byte passed separately", nohash + 1, nohashSize - 1, 7);
    }
    FL2_freeDStream(fds);
}

static void oneshot_roundtrip(const char* what, const unsigned char* in, size_t inSize)
{
    size_t const r = FL2_decompress(out, sizeof(out), in, inSize);
    ++checks;
    if (FL2_isError(r)) {
        printf("FAIL: %s: %s\n", what, FL2_getErrorName(r));
        ++failures;
    }
    else if (r != SRC_SIZE || memcmp(out, src, SRC_SIZE) != 0) {
        printf("FAIL: %s: output differs (%zu bytes)\n", what, r);
        ++failures;
    }
}

int main(void)
{
    static const unsigned threads[] = { 1, 2, 4 };
    static const size_t chunks[] = { CMP_SIZE, 7, 1 };
    size_t i, cmpSize;
    int t, c;

    for (i = 0; i < SRC_SIZE; ++i)
        src[i] = (unsigned char)("The quick brown fox jumps over the lazy dog. "[i % 45] + (i / 9000));

    cmpSize = FL2_compress(cmp, sizeof(cmp), src, SRC_SIZE, 6);
    if (FL2_isError(cmpSize)) {
        printf("FAIL: compression: %s\n", FL2_getErrorName(cmpSize));
        return 1;
    }
    if (cmp[0] & 0x80) {
        if (cmpSize < 5) {
            printf("FAIL: the compressed stream is too short\n");
            return 1;
        }
        memcpy(nohash, cmp, cmpSize - 4);
        nohash[0] &= 0x7F;
        nohashSize = cmpSize - 4;
    }
    else {
        /* NO_XXHASH build: there is no hash to strip. */
        memcpy(nohash, cmp, cmpSize);
        nohashSize = cmpSize;
    }

    for (t = 0; t < 3; ++t) {
        test_invalid_props(threads[t]);
        test_valid_props(threads[t]);
        for (c = 0; c < 3; ++c) {
            stream_roundtrip("stream with hash", cmp, cmpSize, threads[t], chunks[c]);
            stream_roundtrip("stream without hash", nohash, nohashSize, threads[t], chunks[c]);
        }
        withprop_roundtrip(threads[t]);
    }
    oneshot_roundtrip("one-shot with hash", cmp, cmpSize);
    oneshot_roundtrip("one-shot without hash", nohash, nohashSize);

    printf("stream_init_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
