# The `uflzma2` command

`uflzma2` is the **test and bug-report** front end for the library. The API is the product; this
tool exists to exercise it end to end and to describe a file when something goes wrong. It is not a
production archiver.

    make cli          # builds ./uflzma2 next to the library

Builds on Linux and Windows (MinGW; the MSVC build is not tested yet). On Windows the output is
written through a temporary and `MoveFileEx`, `same file` uses `GetFileInformationByHandle`, and
stdin/stdout are switched to binary mode, so a pipe does not turn `\n` into `\r\n`. Color uses the
console's VT mode when it has one, and the progress spinner has its own thread.

## Commands

| command | what it does |
|---|---|
| `uflzma2 a FILE...` | compress; `FILE` becomes `FILE.uf2`, or `FILE.xz` with `--xz` |
| `uflzma2 x FILE...` | decompress; `FILE.uf2`/`FILE.xz` becomes `FILE` |
| `uflzma2 t FILE...` | decode and verify in memory; write nothing |
| `uflzma2 list FILE...` | one line per file: format, check, size; a file that is not ours exits 1 |
| `uflzma2 info FILE...` | describe the container header; a foreign file says "not ours" and exits 0 |
| `uflzma2 bench FILE...` | three runs each way, best time, MB/s |
| `uflzma2 selftest` | round trips at levels 1, 6, 10 and 11, native and .xz |
| `uflzma2 --version`, `-V` | the tool and the library version |
| `uflzma2 --help`, `-h`; `uflzma2 a --help` | usage |

## Options

| switch | what it does |
|---|---|
| `-o FILE` | exact output path (one input only) |
| `--output-dir=DIR` | derived output names inside DIR |
| `-f`, `--force` | replace an existing output (never the input) |
| `-th N`, `--threads=N` | threads (default 1); `-th4` is refused |
| `-q`, `--quiet` | hide warnings; `-qq` also errors |
| `-n`, `--dry-run` | do everything but write |
| `--max-output=SIZE`, `--max-memory=SIZE` | refuse a declared output above SIZE (`K`/`M`/`G`, `0` = no limit) |
| `--stdout` | write to stdout; `-` reads stdin |
| `--xz` | write .xz (default: the native LZMA2 framing) |
| `--no-verify` | do not decode the output before writing it |
| `--json` | `list` and `info`: one JSON object per line on stdout |
| `--level=N` | compression level 1-11 (default 6) |
| `--color=auto|always|never` | ANSI color on stderr; `NO_COLOR` and `TERM=dumb` turn it off unless `--color=always` |
| `--progress=auto|always|never`, `--no-progress` | spinner on stderr while a file is compressed or decompressed; auto = only on a TTY, never with `-q` or `--json` |

Values take `=` or a space. Options may appear before or after the command and the files; `--`
ends option parsing.

## Guarantees

- **`a` verifies before writing**: it decodes its own output and compares it with the input. A
  mismatch exits 3 with "this is a bug in uflzma2". `--no-verify` turns it off. The output is
  buffered, so `--stdout` is verified too before a byte is written.
- **`x` and `t`** read the declared size (native stream or .xz Index) and refuse it above
  `--max-output` before allocating, decode, and check the size. A corrupt stream exits 1.
- **Output = input is refused**, also through a symlink or a hard link (same `st_dev`/`st_ino`),
  with or without `-f`.
- **Atomic writes**: a temporary in the same directory, `fsync`, then `link()` for a name that is
  free (or `rename()` with `-f`), and `fsync` of the directory. A cut run leaves at most a
  `.uflzma2-tmp-*`.
- **Several files**: one failure does not stop the run; it exits 1 at the end. `-o` with more than
  one input is a usage error (2).
- **Pipes**: `--stdout` and `-` work; SIGPIPE ends the process with 141.

## Exit status

| code | when |
|---|---|
| 0 | everything went through; `info` on a foreign file is also 0 |
| 1 | a file failed (unreadable, corrupt, not our container in `list`, existing output, output = input) |
| 2 | usage error (unknown command or option, missing input, `-o` with several inputs) |
| 3 | a bug in the tool (the verification does not round-trip, allocation failure) |
| 130, 143, 129, 141 | SIGINT, SIGTERM, SIGHUP, SIGPIPE |

## Determinism

The output depends only on the input, the level, the .xz choice and the thread count. The tool
does not change any of them between runs.

## What it is not

The progress is an indeterminate spinner, not a percentage bar: the tool compresses a whole file in
one call. No `report`, no MSVC build yet, and no streaming of files larger than memory; the API
already covers those.
