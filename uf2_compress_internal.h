/*
 * Copyright (c) 2018, Conor McCarthy
 * All rights reserved.
 * Parts based on zstd_compress_internal.h copyright Yann Collet
 *
 * This source code is licensed under both the BSD-style license (found in the
 * LICENSE file in the root directory of this source tree) and the GPLv2 (found
 * in the COPYING file in the root directory of this source tree).
 * You may select, at your option, one of the above-listed licenses.
 */

#ifndef UF2_COMPRESS_H
#define UF2_COMPRESS_H

/*-*************************************
*  Dependencies
***************************************/
#include "mem.h"
#include "data_block.h"
#include "radix_internal.h"
#include "lzma2_enc.h"
#include "uf-lzma2.h"
#include "uf2_threading.h"
#include "uf2_pool.h"
#include "dict_buffer.h"
#ifndef NO_XXHASH
#  include "xxhash.h"
#endif

#if defined (__cplusplus)
extern "C" {
#endif

/*-*************************************
*  Context memory management
***************************************/

typedef struct {
    UF2_lzma2Parameters cParams;
    RMF_parameters rParams;
    unsigned compressionLevel;
    BYTE highCompression;
#ifndef NO_XXHASH
    BYTE doXXH;
#endif
    BYTE omitProp;
    BYTE format;    /* UF2_format */
    BYTE xzCheck;   /* .xz check type */
    BYTE propSearch;    /* UF2_p_propertySearch, as set by the caller */
    BYTE levelSearch;   /* set by selecting the top level of a table */
    size_t xzBlockSize; /* UF2_p_xzBlockSize; 0 = one block per dictionary reset */
    BYTE xzSizedHeaders;    /* UF2_p_xzSizedHeaders */
} UF2_CCtx_params;

typedef struct {
    UF2_CCtx *cctx;
    LZMA2_ECtx *enc;
    UF2_dataBlock block;
    size_t cSize;
} UF2_job;

/* Framing bytes of a streamed .xz file, waiting to be written */
typedef struct {
    BYTE *data;
    size_t cap;
    size_t len;
    size_t pos;
} UF2_xzOut;

/* State of a streamed .xz file */
typedef struct {
    UF2_xzOut head;     /* written before the pending compressed slices */
    UF2_xzOut tail;     /* written after them: the end of the file */
    UF2_xzOut block;    /* with UF2_p_xzSizedHeaders, the open block's data, after
                         * XZ_BLOCK_HEADER_MAX bytes kept free for its header */
    U64 *unpadded;      /* index records */
    U64 *uncompressed;
    size_t records;
    size_t recordCap;
    U64 check;          /* running CRC of the open block's input */
    U64 uSize;          /* input of the open block */
    U64 cSize;          /* LZMA2 data of the open block, as far as accounted */
    size_t headerSize;  /* Block Header of the open block */
    BYTE open;          /* a block is open */
    BYTE hold;          /* blocks are held until they end (UF2_p_xzSizedHeaders) */
    BYTE unaccounted;   /* the last compression's slices are not in cSize yet */
} UF2_xzStream;

struct UF2_CCtx_s {
    DICT_buffer buf;
    UF2_CCtx_params params;
    UF2_dataBlock curBlock;
    size_t asyncRes;
    size_t threadCount;
    size_t outThread;
    size_t outPos;
    size_t dictMax;
    U64 streamTotal;
    U64 streamCsize;
    UF2_matchTable *matchTable;
#ifndef UF2_SINGLETHREAD
    UF2POOL_ctx *pool;
    UF2POOL_ctx *compressThread;
    U32 timeout;
#endif
    U32 rmfWeight;
    U32 encWeight;
    UF2_atomic progressIn;
    UF2_atomic progressOut;
    UF2_atomic canceled;
    BYTE wroteProp;
    BYTE endMarked;
    BYTE loopCount;
    BYTE lockParams;
    BYTE asyncPending;  /* a compression was handed to compressThread and not yet seen done */
    UF2_xzStream xz;
    unsigned jobCount;
    UF2_job jobs[1];
};

#if defined (__cplusplus)
}
#endif


#endif /* UF2_COMPRESS_H */
