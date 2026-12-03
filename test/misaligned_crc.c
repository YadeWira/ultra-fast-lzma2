/*
 * On 32-bit x86, Windows starts a thread with a 4-byte aligned stack, while a
 * GCC that spills SSE registers assumes 16. The .xz hardware CRC realigns on
 * entry (force_align_arg_pointer); this test calls the .xz path from a
 * deliberately misaligned stack, on the same thread, with the ordinary build
 * flags, so a regression shows without lying to the compiler about alignment.
 *
 * On every other architecture it prints "not applicable" and exits 0.
 */

#include "uf-lzma2.h"

#include <stdio.h>
#include <string.h>

#if defined(__i386__) && !defined(__x86_64__)
#pragma GCC optimize("no-tree-vectorize")
#endif

static int g_failed;

/* Runs a .xz round trip with a CRC64 check. Kept out of line and referenced
 * from the trampoline below. */
#if defined(__i386__) && !defined(__x86_64__)
__attribute__((used, noinline))
#endif
void misaligned_xz_roundtrip(void)
{
    unsigned char src[1024], packed[4096], out[1024];
    UF2_CCtx *cctx;
    size_t csize, dsize;

    for (size_t i = 0; i < sizeof(src); i++)
        src[i] = (unsigned char)(i * 31u + (i >> 3));

    cctx = UF2_createCCtx();
    if (!cctx) { g_failed = 1; return; }
    UF2_CCtx_setParameter(cctx, UF2_p_format, UF2_format_xz);
    UF2_CCtx_setParameter(cctx, UF2_p_xzCheck, 4);   /* CRC64 */
    csize = UF2_compressCCtx(cctx, packed, sizeof(packed), src, sizeof(src), 6);
    UF2_freeCCtx(cctx);
    if (UF2_isError(csize)) { g_failed = 1; return; }

    dsize = UF2_decompress(out, sizeof(out), packed, csize);
    if (UF2_isError(dsize) || dsize != sizeof(src) || memcmp(out, src, sizeof(src)) != 0)
        g_failed = 1;
}

#if defined(__i386__) && !defined(__x86_64__)

/* MinGW's PE symbols carry a leading underscore; ELF's do not. */
#  if defined(_WIN32)
#    define MISALIGNED_SYMBOL "_misaligned_xz_roundtrip"
#  else
#    define MISALIGNED_SYMBOL "misaligned_xz_roundtrip"
#  endif

/* Align to 16, then leave esp at 12 mod 16, so the callee sees 8 mod 16 after
 * its return address is pushed: the alignment a Windows thread may give. */
__attribute__((naked)) static void run_on_misaligned_stack(void)
{
    __asm__ __volatile__(
        "pushl %ebp\n\t"
        "movl %esp, %ebp\n\t"
        "andl $-16, %esp\n\t"
        "subl $4, %esp\n\t"
        "call " MISALIGNED_SYMBOL "\n\t"
        "movl %ebp, %esp\n\t"
        "popl %ebp\n\t"
        "ret\n\t"
    );
}

#endif

int main(void)
{
#if defined(__i386__) && !defined(__x86_64__)
    run_on_misaligned_stack();
    if (g_failed) {
        fprintf(stderr, "misaligned stack: .xz round trip FAILED\n");
        return 1;
    }
    printf("misaligned stack: .xz CRC round trip OK\n");
    return 0;
#else
    printf("misaligned stack: not applicable on this architecture\n");
    return 0;
#endif
}
