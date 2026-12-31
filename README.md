# Ultra Fast LZMA2

| Component | Status |
| --- | --- |
| CI | [![CI](https://github.com/YadeWira/ultra-fast-lzma2/actions/workflows/check.yml/badge.svg "Continuous Integration")](https://github.com/YadeWira/ultra-fast-lzma2/actions/workflows/check.yml) |
| Latest release | [![Latest release](https://img.shields.io/github/v/release/YadeWira/ultra-fast-lzma2 "Latest release")](https://github.com/YadeWira/ultra-fast-lzma2/releases/latest) |
| fast-lzma2 | [![fast-lzma2](https://img.shields.io/github/v/tag/YadeWira/ultra-fast-lzma2?filter=fast-lzma2-*&label=latest%20tag "Latest fast-lzma2 tag")](https://github.com/YadeWira/ultra-fast-lzma2/tags) |

This is a fork of [fast-lzma2] by Conor McCarthy, taken from release v1.0.1 plus the commits on its
master branch up to 2026-04-03. The original project's git history is not carried over here: the great
majority of this code is Conor McCarthy's work, dual-licensed under [BSD](LICENSE) and
[GPLv2](COPYING), and the LZMA2 codec it builds on is Igor Pavlov's, taken from the LZMA SDK.

Ultra Fast LZMA2 is a lossless high-ratio compression library based on the LZMA2 codec from 7-Zip. A
parallel buffered radix match finder makes it 20% to 100% faster than 7-Zip's LZMA2 at the higher
levels, for a small loss in ratio, and lets it compress on many threads with a few megabytes of extra
memory each.

    libuf-lzma2.so.1, libuf-lzma2.a
    UF2_compress(), UF2_decompress(), UF2_createCCtx()/UF2_createDCtx()

The `fast-lzma2/` directory holds upstream's library kept current: this fork's correctness and
robustness fixes, and its compatible build features (the ARM64 assembler decoder and a macOS build),
are backported there and released as fast-lzma2, while it keeps the plain `FL2_` identity without the
additions below. See its [changelog](fast-lzma2/README.md).

The rule this fork keeps is that output stays standard LZMA2: everything it adds is on the encoder
side, in the framing, or in how the library is built.

## What this line adds

- **Standard .xz**, one-shot and streaming, readable by xz, 7-Zip and any other .xz decoder.
  Multi-block files decompress on several threads: Silesia at level 10 with 16 MiB blocks,
  859 MB/s on 16 threads. The CRC check uses PCLMULQDQ or PMULL where there is one, and costs
  under 1% of decompression. See [Output formats](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Output-formats).
- **Level 11**: level 10 plus a per-input search over lc/lp/pb that keeps the smallest output.
  Silesia 22.97% → 22.88%, AIT 53.80% → 52.64%. See
  [Findings](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Findings#ratio).
- **An ARM64 assembler LZMA decoder**, ported from LZMA SDK 26.03; before, only x86_64 had one.
- **v1.1.0**: fast-lzma2's dev branch, unreleased since 2019, with byte-identical output.
- **`make check`**, the .xz and streaming tests, run by CI on every push for every supported
  system, under ASan+UBSan and in a single-threaded build as well.
- **Measurement tools**: `bench/curve` for the speed/ratio curve, and
  `bench/lzbench/add_uflzma2.py`, which adds the library to lzbench with its assembler decoder.
  See [Building](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Building).
- **Fixes**, among them a crash in streaming decompression inherited from fast-lzma2. See the
  [releases](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Changelog).

## Compatibility

- Output is **standard LZMA2** (native streams and .xz). Every .xz decoder reads it: xz, 7-Zip,
  and anything built on liblzma.
- The compressed bytes do not change at levels 1 to 11. fast-lzma2 writes the same bytes at levels
  1 to 10; this fork's gains are in decompression, level 11, the framing and the build.
- **Every stream any version wrote still decodes.** Corrupt or truncated input is rejected with an
  error, never guessed or silently accepted.
- The `fast-lzma2/` tree keeps the `FL2_*` API and identity; the `UF2_*` API adds .xz and level 11.

## Install

Five targets, each built and tested by CI on every push:

| System | Decoder | Build |
| --- | --- | --- |
| Linux x86_64 | assembler | `make check` |
| Linux x86 (32-bit) | C | `make check` |
| Linux ARM64 | assembler | `make check` under qemu |
| Windows x64 | assembler | `make check` with mingw-w64 · Visual Studio solution |
| Windows x86 (32-bit) | C | `make check` with mingw-w64 · Visual Studio solution |

macOS on Apple Silicon (ARM64) is supported in theory only: the build is kept (`make` links a `.dylib`),
but releases are not tested on it.

From source:

    make            # libuf-lzma2.so.1.0 and libuf-lzma2.a
    make test       # builds the file compression tester and runs it on a test file
    make check      # make test, plus the .xz and streaming tests (about 30 s)
    make install    # PREFIX=/usr/local by default; DESTDIR is supported

On Windows, `build/VS` holds a Visual Studio solution. Details, and how to measure, in
[Building](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Building).

## Using the library

One-shot compression and decompression:

```c
#include "uf-lzma2.h"

size_t bound = UF2_compressBound(srcSize);
void  *dst   = malloc(bound);
size_t cSize = UF2_compress(dst, bound, src, srcSize, 10);   /* level 1-11 */
if (UF2_isError(cSize)) { /* UF2_getErrorName(cSize) */ }

unsigned long long outLen = UF2_findDecompressedSize(dst, cSize);
void  *out   = malloc((size_t)outLen);
size_t dSize = UF2_decompress(out, (size_t)outLen, dst, cSize);
if (UF2_isError(dSize)) { /* UF2_getErrorName(dSize) */ }
```

The example above writes the native LZMA2 framing. For **standard .xz**, create a context, set
`UF2_p_format` to `UF2_format_xz` and compress with `UF2_compressCCtx()`; decompression detects
.xz by itself. For multiple threads call `UF2_compressMt()`/`UF2_decompressMt()` (0 means one per
core); for streams use `UF2_createCStream()`/`UF2_createDStream()` with `UF2_compressStream()` /
`UF2_decompressStream()`. The header documents every entry point, and the
[Building](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Building) page covers the build
options.

A small test and bug-report command line, `uflzma2`, builds with `make cli` on Linux and Windows
(`a`, `x`, `t`, `list`, `info`, `bench`, `selftest`). It does not replace the API; its commands and
exit status are in [doc/CLI.md](doc/CLI.md).

## Benchmarks

In the lz6 bakeoff (lzbench, one thread, Silesia per file, 2x Xeon E5-2697A v4), level 10 gives the
smallest output of the table at the decode speed of xz:

| codec | ratio | compress | decompress |
|---|---:|---:|---:|
| **uf-lzma2 L10** | **22.97%** | 3.3 MB/s | 110.5 MB/s |
| xz L9 | 23.02% | 2.5 MB/s | 110.3 MB/s |
| brotli L11 | 23.75% | 0.5 MB/s | 358.6 MB/s |
| zstd L19 | 24.96% | 2.7 MB/s | 789.5 MB/s |

Silesia as one solid stream, two compression threads, best of three, gives more ratio at every speed
than the LZMA SDK's encoder past its fastest levels: SDK level 5 (23.39%) runs at 4.6 MB/s and
uf-lzma2 level 7 (23.35%) at 8.2 MB/s; SDK level 7 (22.98%) at 3.8 MB/s and uf-lzma2 level 10
(22.96%) at 5.7 MB/s. The full curve, the data in `bench/data` and `bench/plot_curve.py` are in
[Benchmarks](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Benchmarks).

## Library

`uf-lzma2.h` is the only public header, and the shared library exports only the `UF2_*` symbols
(`-fvisibility=hidden`). It has a one-shot API, contexts with settable parameters, and a streaming
API; `UF2_setAllocator()` routes every allocation through the caller's functions. Every `size_t`
result can be an error code: test it with `UF2_isError()` and print it with `UF2_getErrorName()`.
The full list, with the parameter names and the thread rules, is in
[Library API](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Library-API).

## Safety and robustness

The library has passed long periods of fuzz testing and testing on file sets selected at random in
the Radyx file archiver. Current releases are built and tested under AddressSanitizer and
UndefinedBehaviorSanitizer, with ThreadSanitizer campaigns and injected allocation failures; the
streaming decoder's crash fixed in v1.6.5 came out of that work.

What it does by design:

- Corrupt input the decoder can detect is rejected with an error code instead of being reported as
  success with partial data; the four LZMA2 decode paths are checked against each other by a
  differential fuzzer.
- The .xz CRC is verified while decoding, on one thread or many.
- No output is ever written past the buffer the caller declares.

What it does not do: it is not a repair tool and does not authenticate data. A stream with no
integrity check (native LZMA2) can be damaged undetected; use the .xz container when that matters.

Bugs: open an issue at <https://github.com/YadeWira/ultra-fast-lzma2/issues> with the version, the
system, the level and, if possible, the smallest input that reproduces it.

## Building

    make                              # native build
    make check                        # tests
    make cli                          # ./uflzma2, the test and report tool
    make CC=aarch64-linux-gnu-gcc arm64=1   # cross-compile for ARM64
    make x86_64=0 arm64=0             # force the C decoder

On macOS (Apple Silicon, untested) `make` links a `.dylib` and uses the ARM64 assembler decoder. macOS Intel (x86_64)
is not supported: `make` stops with an error. The
`fast-lzma2/` subdirectory has its own build and tests. Details in
[Building](https://github.com/YadeWira/ultra-fast-lzma2/wiki/Building).

## License

BSD 3-clause (see [LICENSE](LICENSE)) and GPLv2 (see [COPYING](COPYING)), as upstream. The LZMA SDK
code is public domain.

[fast-lzma2]: https://github.com/conor42/fast-lzma2
[7-Zip-FL2 project]: https://github.com/conor42/7-Zip-FL2/releases/
[7-Zip-zstd project]: https://github.com/mcmilk/7-Zip-zstd/releases/
[p7zip]: https://github.com/szcnick/p7zip/releases/
[FXZ Utils]: https://github.com/conor42/fxz
