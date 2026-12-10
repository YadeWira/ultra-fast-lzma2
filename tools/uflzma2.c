/*
 * uflzma2: the test and bug-report command line for libuf-lzma2.
 *
 * The library is the product; this tool exists to exercise it end to end and
 * to describe a file when something goes wrong. It follows the c-ex CLI
 * contract (a, x, t, list, info, bench, selftest, --version, --help), writes
 * atomically, refuses output = input and verifies every compressed output
 * before it gives it a name.
 *
 * POSIX only for now; the Windows build of the CLI is a later step.
 */

#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64

#include "uf-lzma2.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#ifdef _WIN32
#  include <windows.h>
#  include <io.h>
#  include <fcntl.h>
#  define access _access
#  define unlink _unlink
#  define isatty _isatty
#  define fileno _fileno
#else
#  include <unistd.h>
#  include <pthread.h>
#endif

#define SUFFIX_NATIVE ".uf2"
#define SUFFIX_XZ     ".xz"
#define DEFAULT_MAX_OUTPUT (256u * 1024u * 1024u)

static const char *g_prog = "uflzma2";
static int g_quiet = 0;          /* 1: hide info and warnings, 2: hide errors too */
static int g_force = 0;
static int g_stdout = 0;
static int g_xz = 0;
static int g_verify = 1;
static unsigned g_threads = 1;
static unsigned long long g_max_output = DEFAULT_MAX_OUTPUT;
static const char *g_output = NULL;
static const char *g_output_dir = NULL;
static int g_color = 1;          /* auto */
static int g_level = 6;
static int g_dry_run = 0;
static int g_json = 0;
static int g_progress = 0;       /* 0 auto, 1 always, 2 never */



static int color_enabled(void)
{
#ifdef _WIN32
    static int warned;
    if (g_color == 0) return 0;
    if (getenv("NO_COLOR") != NULL) return 0;
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode;
    if (!GetConsoleMode(h, &mode)) return 0;
#  ifdef ENABLE_VIRTUAL_TERMINAL_PROCESSING
    if (!SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
        if (g_color == 2 && !warned) {
            warned = 1;
            fprintf(stderr, "%s: this console cannot show color; writing plain text\n", g_prog);
        }
        return 0;
    }
    return 1;
#  else
    (void)mode;
    return 0;
#  endif
#else
    if (g_color == 2) return 1;
    if (g_color == 0) return 0;
    if (getenv("NO_COLOR") != NULL) return 0;
    const char *term = getenv("TERM");
    if (term != NULL && strcmp(term, "dumb") == 0) return 0;
    return isatty(fileno(stderr));
#endif
}

static int progress_enabled(void)
{
    if (g_quiet || g_json) return 0;
    if (g_progress == 1) return 1;
    if (g_progress == 2) return 0;
    return isatty(fileno(stderr));
}

static void msg(int level, const char *fmt, ...)
{
    va_list ap;
    FILE *f = level >= 2 ? stderr : stdout;
    if (level == 0 && g_quiet >= 1) return;
    if (level == 1 && g_quiet >= 1) return;
    if (level >= 2 && g_quiet >= 2) return;
    if (level >= 2 && color_enabled())
        fputs("\033[31m", stderr);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    if (level >= 2 && color_enabled())
        fputs("\033[0m", stderr);
    fflush(f);
}

#define info(...)  msg(0, __VA_ARGS__)
#define warn(...)  msg(1, __VA_ARGS__)
#define error(...) msg(2, __VA_ARGS__)

#ifndef _WIN32
typedef struct {
    volatile int stop;
    pthread_t tid;
    char label[256];
} Spinner;

static void *spinner_thread(void *arg)
{
    Spinner *s = arg;
    static const char frames[] = "-\\|/";
    unsigned i = 0;
    while (!s->stop) {
        fprintf(stderr, "\r%s [%c]", s->label, frames[i++ & 3]);
        fflush(stderr);
        struct timespec ts = { 0, 100000000L };
        nanosleep(&ts, NULL);
    }
    return NULL;
}

static int spinner_start(Spinner *s, const char *verb, const char *path)
{
    if (!progress_enabled()) return 0;
    snprintf(s->label, sizeof(s->label), "%s: %s: %s", g_prog, path, verb);
    s->stop = 0;
    if (pthread_create(&s->tid, NULL, spinner_thread, s) != 0) return 0;
    return 1;
}

static void spinner_stop(Spinner *s, int started)
{
    if (!started) return;
    s->stop = 1;
    pthread_join(s->tid, NULL);
    fprintf(stderr, "\r%*s\r", (int)strlen(s->label) + 8, "");
    fflush(stderr);
}
#else
typedef struct {
    volatile LONG stop;
    HANDLE tid;
    char label[256];
} Spinner;

static DWORD WINAPI spinner_thread(LPVOID arg)
{
    Spinner *s = arg;
    static const char frames[] = "-\\|/";
    unsigned i = 0;
    while (InterlockedCompareExchange(&s->stop, 0, 0) == 0) {
        fprintf(stderr, "\r%s [%c]", s->label, frames[i++ & 3]);
        fflush(stderr);
        Sleep(100);
    }
    return 0;
}

static int spinner_start(Spinner *s, const char *verb, const char *path)
{
    if (!progress_enabled()) return 0;
    snprintf(s->label, sizeof(s->label), "%s: %s: %s", g_prog, path, verb);
    s->stop = 0;
    s->tid = CreateThread(NULL, 0, spinner_thread, s, 0, NULL);
    return s->tid != NULL;
}

static void spinner_stop(Spinner *s, int started)
{
    if (!started) return;
    InterlockedExchange(&s->stop, 1);
    WaitForSingleObject(s->tid, INFINITE);
    CloseHandle(s->tid);
    fprintf(stderr, "\r%*s\r", (int)strlen(s->label) + 8, "");
    fflush(stderr);
}
#endif

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        error("%s: out of memory\n", g_prog);
        exit(3);
    }
    return p;
}

static char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = xmalloc(n);
    memcpy(p, s, n);
    return p;
}

static int parse_size(const char *s, unsigned long long *out)
{
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s) return -1;
    if (*end == 'k' || *end == 'K') { v <<= 10; end++; }
    else if (*end == 'm' || *end == 'M') { v <<= 20; end++; }
    else if (*end == 'g' || *end == 'G') { v <<= 30; end++; }
    if (*end != '\0') return -1;
    *out = v;
    return 0;
}

static int set_threads(const char *s)
{
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0' || v < 1 || v > UF2_MAXTHREADS) {
        error("%s: threads must be 1..%u\n", g_prog, (unsigned)UF2_MAXTHREADS);
        return -1;
    }
    g_threads = (unsigned)v;
    return 0;
}

static int set_level(const char *s)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 1 || v > UF2_maxCLevel()) {
        error("%s: level must be 1..%d\n", g_prog, UF2_maxCLevel());
        return -1;
    }
    g_level = (int)v;
    return 0;
}

/* ---- files ---------------------------------------------------------- */

static int file_size_info(const char *path, unsigned long long *size, int *isdir);

static int read_file(const char *path, unsigned char **data, size_t *size)
{
    FILE *f;
    int use_stdin = (strcmp(path, "-") == 0);

    if (use_stdin) {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        f = stdin;
    } else {
        unsigned long long sz;
        int isdir;
        if (file_size_info(path, &sz, &isdir) != 0) {
            error("%s: %s: %s\n", g_prog, path, strerror(errno));
            return -1;
        }
        if (isdir) { error("%s: %s: is a directory\n", g_prog, path); return -1; }
        f = fopen(path, "rb");
        if (!f) { error("%s: %s: %s\n", g_prog, path, strerror(errno)); return -1; }
    }

    size_t cap = 1 << 20, len = 0;
    unsigned char *buf = xmalloc(cap);
    for (;;) {
        if (len == cap) {
            cap *= 2;
            unsigned char *nb = realloc(buf, cap);
            if (!nb) { free(buf); error("%s: out of memory\n", g_prog); return -1; }
            buf = nb;
        }
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0) {
            if (ferror(f)) {
                error("%s: %s: read error\n", g_prog, path);
                if (!use_stdin) fclose(f);
                free(buf);
                return -1;
            }
            break;
        }
    }
    if (!use_stdin) fclose(f);
    *data = buf;
    *size = len;
    return 0;
}

#ifdef _WIN32
static int file_identity(const char *path, DWORD *volume, DWORD *high, DWORD *low)
{
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE h = CreateFileA(path, 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileInformationByHandle(h, &info)) { CloseHandle(h); return -1; }
    CloseHandle(h);
    *volume = info.dwVolumeSerialNumber;
    *high = info.nFileIndexHigh;
    *low = info.nFileIndexLow;
    return 0;
}
#endif

static int same_file(const char *a, const char *b)
{
    if (strcmp(a, "-") == 0 || strcmp(b, "-") == 0) return 0;
#ifdef _WIN32
    DWORD va, ha, la, vb, hb, lb;
    if (file_identity(a, &va, &ha, &la) != 0) return 0;
    if (file_identity(b, &vb, &hb, &lb) != 0) return 0;
    return va == vb && ha == hb && la == lb;
#else
    struct stat sa, sb;
    if (stat(a, &sa) != 0 || stat(b, &sb) != 0) return 0;
    return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
#endif
}

static char *dir_name(const char *path)
{
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *bs = strrchr(path, '\\');
    if (bs != NULL && (slash == NULL || bs > slash)) slash = bs;
#endif
    if (!slash) return xstrdup(".");
    if (slash == path) return xstrdup("/");
#ifdef _WIN32
    if (slash == path + 2 && path[1] == ':') {
        char *d = xmalloc(4);
        memcpy(d, path, 3);
        d[3] = '\0';
        return d;
    }
#endif
    size_t n = (size_t)(slash - path);
    char *d = xmalloc(n + 1);
    memcpy(d, path, n);
    d[n] = '\0';
    return d;
}

#ifndef _WIN32
static int fsync_dir(const char *path)
{
    char *dir = dir_name(path);
    int fd = open(dir, O_RDONLY);
    int rc = 0;
    free(dir);
    if (fd < 0) return -1;
    if (fsync(fd) != 0) rc = -1;
    close(fd);
    return rc;
}
#endif

/* Write atomically: a temporary beside the destination, flush, then a name
 * that is only taken if it is free (unless -f). */
#ifdef _WIN32
static int write_atomic(const char *path, const unsigned char *data, size_t size)
{
    char *dir;
    char tmpl[MAX_PATH];
    FILE *f;
    size_t written;

    if (!g_force && access(path, 0) == 0) {
        error("%s: %s: already exists (use -f)\n", g_prog, path);
        return -1;
    }
    dir = dir_name(path);
    if (GetTempFileNameA(dir, "uf2", 0, tmpl) == 0) {
        error("%s: %s: cannot create a temporary (error %lu)\n", g_prog, path,
              (unsigned long)GetLastError());
        free(dir);
        return -1;
    }
    free(dir);
    f = fopen(tmpl, "wb");
    if (!f) {
        error("%s: %s: cannot open the temporary: %s\n", g_prog, path, strerror(errno));
        DeleteFileA(tmpl);
        return -1;
    }
    written = fwrite(data, 1, size, f);
    fflush(f);
    (void)_commit(_fileno(f));
    fclose(f);
    if (written != size) {
        error("%s: %s: write error: %s\n", g_prog, path, strerror(errno));
        DeleteFileA(tmpl);
        return -1;
    }
    if (!g_force) {
        if (!MoveFileExA(tmpl, path, MOVEFILE_WRITE_THROUGH)) {
            DWORD e = GetLastError();
            if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS)
                error("%s: %s: already exists (use -f)\n", g_prog, path);
            else
                error("%s: %s: cannot take the name (error %lu)\n", g_prog, path, (unsigned long)e);
            DeleteFileA(tmpl);
            return -1;
        }
    } else if (!MoveFileExA(tmpl, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error("%s: %s: cannot take the name (error %lu)\n", g_prog, path,
              (unsigned long)GetLastError());
        DeleteFileA(tmpl);
        return -1;
    }
    return 0;
}
#else
static int write_atomic(const char *path, const unsigned char *data, size_t size)
{
    char *dir;
    char *tmpl;
    int fd;
    size_t off = 0;

    if (!g_force && access(path, F_OK) == 0) {
        error("%s: %s: already exists (use -f)\n", g_prog, path);
        return -1;
    }
    dir = dir_name(path);
    tmpl = xmalloc(strlen(dir) + 32);
    sprintf(tmpl, "%s/.uflzma2-tmp-XXXXXX", dir);
    fd = mkstemp(tmpl);
    if (fd < 0) {
        error("%s: %s: cannot create a temporary: %s\n", g_prog, path, strerror(errno));
        free(dir); free(tmpl);
        return -1;
    }
    {
        mode_t mask = umask(0);
        umask(mask);
        (void)fchmod(fd, 0666 & ~mask);
    }
    while (off < size) {
        ssize_t n = write(fd, data + off, size - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            error("%s: %s: write error: %s\n", g_prog, path, strerror(errno));
            close(fd); unlink(tmpl); free(dir); free(tmpl);
            return -1;
        }
        off += (size_t)n;
    }
    (void)fsync(fd);
    close(fd);
    if (!g_force) {
        if (link(tmpl, path) != 0) {
            if (errno != EEXIST)
                error("%s: %s: cannot take the name: %s\n", g_prog, path, strerror(errno));
            else
                error("%s: %s: already exists (use -f)\n", g_prog, path);
            unlink(tmpl); free(dir); free(tmpl);
            return -1;
        }
        unlink(tmpl);
    } else if (rename(tmpl, path) != 0) {
        error("%s: %s: rename failed: %s\n", g_prog, path, strerror(errno));
        unlink(tmpl); free(dir); free(tmpl);
        return -1;
    }
    if (fsync_dir(path) != 0) warn("%s: %s: the directory could not be flushed\n", g_prog, path);
    free(dir); free(tmpl);
    return 0;
}
#endif

static char *output_name(const char *input, const char *suffix)
{
    if (g_output) {
        if (g_output_dir) { error("%s: -o and --output-dir are exclusive\n", g_prog); return NULL; }
        return xstrdup(g_output);
    }
    if (g_output_dir)
        return NULL; /* handled by the caller, which needs the basename */
    size_t n = strlen(input);
    size_t s = strlen(suffix);
    if (n > s && strcmp(input + n - s, suffix) == 0) {
        char *out = xmalloc(n - s + 1);
        memcpy(out, input, n - s);
        out[n - s] = '\0';
        return out;
    }
    char *out = xmalloc(n + s + 1);
    memcpy(out, input, n);
    memcpy(out + n, suffix, s + 1);
    return out;
}

static char *join_output_dir(const char *input, const char *suffix)
{
    const char *slash = strrchr(input, '/');
#ifdef _WIN32
    const char *bs = strrchr(input, '\\');
    if (bs != NULL && (slash == NULL || bs > slash)) slash = bs;
#endif
    const char *base = slash ? slash + 1 : input;
    size_t bl = strlen(base), sl = strlen(g_output_dir), xl = strlen(suffix);
    char *out = xmalloc(sl + 1 + bl + xl + 1);
    memcpy(out, g_output_dir, sl);
    out[sl] = '/';
    memcpy(out + sl + 1, base, bl);
    memcpy(out + sl + 1 + bl, suffix, xl + 1);
    return out;
}

/* For x: the derived name drops the .uf2/.xz suffix. */
static char *join_output_dir_decompressed(const char *input)
{
    const char *slash = strrchr(input, '/');
#ifdef _WIN32
    const char *bs = strrchr(input, '\\');
    if (bs != NULL && (slash == NULL || bs > slash)) slash = bs;
#endif
    const char *base = slash ? slash + 1 : input;
    size_t bl = strlen(base), sl = strlen(g_output_dir), cut = 0;
    if (bl > 4 && strcmp(base + bl - 4, ".uf2") == 0) cut = 4;
    else if (bl > 3 && strcmp(base + bl - 3, ".xz") == 0) cut = 3;
    char *out = xmalloc(sl + 1 + bl - cut + 1);
    memcpy(out, g_output_dir, sl);
    out[sl] = '/';
    memcpy(out + sl + 1, base, bl - cut);
    out[sl + 1 + bl - cut] = '\0';
    return out;
}

/* ---- compression ---------------------------------------------------- */

static int compress_buf(const unsigned char *src, size_t src_size,
                        unsigned char **dst, size_t *dst_size, int level)
{
    size_t bound = UF2_compressBound(src_size);
    unsigned char *out = xmalloc(bound);
    size_t n;

    if (g_xz) {
        UF2_CCtx *cctx = UF2_createCCtx();
        if (!cctx) { free(out); error("%s: cannot create a context\n", g_prog); return -1; }
        if (g_threads > 1) {
            UF2_freeCCtx(cctx);
            cctx = UF2_createCCtxMt(g_threads);
            if (!cctx) { free(out); error("%s: cannot create a multi-threaded context\n", g_prog); return -1; }
        }
        UF2_CCtx_setParameter(cctx, UF2_p_format, UF2_format_xz);
        UF2_CCtx_setParameter(cctx, UF2_p_xzCheck, 4); /* CRC64 */
        n = UF2_compressCCtx(cctx, out, bound, src, src_size, level);
        UF2_freeCCtx(cctx);
    } else {
        n = g_threads > 1 ? UF2_compressMt(out, bound, src, src_size, level, g_threads)
                          : UF2_compress(out, bound, src, src_size, level);
    }
    if (UF2_isError(n)) {
        error("%s: compression failed: %s\n", g_prog, UF2_getErrorName(n));
        free(out);
        return -1;
    }
    *dst = out;
    *dst_size = n;
    return 0;
}

static int decompress_buf(const unsigned char *src, size_t src_size,
                          unsigned char **dst, size_t *dst_size)
{
    unsigned long long declared = UF2_findDecompressedSize(src, src_size);
    size_t cap;

    if (declared == UF2_CONTENTSIZE_ERROR) {
        error("%s: cannot read the declared size (corrupt or not a recognized stream)\n", g_prog);
        return -1;
    }
    if (declared > g_max_output) {
        error("%s: the stream declares %llu bytes, above --max-output\n", g_prog, declared);
        return -1;
    }
    cap = (size_t)declared;
    unsigned char *out = xmalloc(cap ? cap : 1);
    size_t n = g_threads > 1 ? UF2_decompressMt(out, cap, src, src_size, g_threads)
                             : UF2_decompress(out, cap, src, src_size);
    if (UF2_isError(n)) {
        error("%s: decompression failed: %s\n", g_prog, UF2_getErrorName(n));
        free(out);
        return -1;
    }
    if (n != cap) {
        error("%s: decompressed %zu bytes, the stream declared %llu\n", g_prog, n, declared);
        free(out);
        return -1;
    }
    *dst = out;
    *dst_size = n;
    return 0;
}

static int verify_roundtrip(const unsigned char *src, size_t src_size,
                            const unsigned char *cmp, size_t cmp_size)
{
    unsigned char *check = NULL;
    size_t check_size = 0;
    int ok;

    if (decompress_buf(cmp, cmp_size, &check, &check_size) != 0) return -1;
    ok = check_size == src_size && memcmp(check, src, src_size) == 0;
    free(check);
    if (!ok) {
        error("%s: the output does not round-trip; this is a bug in uflzma2\n", g_prog);
        return 3;      /* exit status 3: a bug in the tool */
    }
    return 0;
}

/* ---- commands ------------------------------------------------------- */

static void usage(FILE *f)
{
    fprintf(f,
        "Usage: %s COMMAND [options] FILE...\n"
        "\n"
        "Commands:\n"
        "  a      compress (file -> file.uf2, or .xz with --xz)\n"
        "  x      decompress (file.uf2/.xz -> file)\n"
        "  t      decode and verify in memory, write nothing\n"
        "  list   one line per file: sizes and format\n"
        "  info   describe a file's container header\n"
        "  bench  measure compression and decompression on this machine\n"
        "  selftest  round trips and .xz checks on buffers inside the binary\n"
        "  --version, -V   the build and the library version\n"
        "  --help, -h      this text; COMMAND --help for one command\n"
        "\n"
        "Options:\n"
        "  -o FILE            exact output path\n"
        "  --output-dir=DIR   directory for the derived output names\n"
        "  -f, --force        replace an existing output (never the input)\n"
        "  -th N, --threads=N threads (default 1)\n"
        "  -q, --quiet        hide warnings; -qq also hides errors\n"
        "  -n, --dry-run      do everything but write\n"
        "  --max-output=SIZE  refuse a declared output above SIZE (K/M/G, 0 = no limit); also --max-memory\n"
        "  --stdout           write the output to stdout\n"
        "  -                  read from stdin\n"
        "  --xz               write .xz (default: the native LZMA2 framing)\n"
        "  --no-verify        do not decode the output before writing it\n"
        "  --level=N          compression level 1-11 (default 6)\n"
        "  --json             one JSON object per file (list, info)\n"
        "  --color=WHEN       auto, always or never\n"
        "  --progress=WHEN    auto, always or never; --no-progress is --progress=never\n",
        g_prog);
}

static void usage_command(const char *cmd)
{
    if (strcmp(cmd, "a") == 0)
        fprintf(stdout, "Usage: %s a [options] FILE...   compress; the output is FILE.uf2, or FILE.xz with --xz\n", g_prog);
    else if (strcmp(cmd, "x") == 0)
        fprintf(stdout, "Usage: %s x [options] FILE...   decompress; FILE.uf2/FILE.xz -> FILE\n", g_prog);
    else if (strcmp(cmd, "t") == 0)
        fprintf(stdout, "Usage: %s t [options] FILE...   decode and verify, write nothing\n", g_prog);
    else if (strcmp(cmd, "list") == 0)
        fprintf(stdout, "Usage: %s list FILE...   one line per file\n", g_prog);
    else if (strcmp(cmd, "info") == 0)
        fprintf(stdout, "Usage: %s info FILE...   describe the container header\n", g_prog);
    else if (strcmp(cmd, "bench") == 0)
        fprintf(stdout, "Usage: %s bench [options] FILE...   measure a and x\n", g_prog);
    else if (strcmp(cmd, "selftest") == 0)
        fprintf(stdout, "Usage: %s selftest\n", g_prog);
    else
        usage(stdout);
}

static int cmd_compress(const char *path)
{
    unsigned char *src = NULL, *cmp = NULL;
    size_t src_size = 0, cmp_size = 0;
    char *out = NULL;
    int level = g_level;
    int rc = -1;
    Spinner sp;
    int sp_on = 0;

    if (read_file(path, &src, &src_size) != 0) return -1;

    if (!g_stdout && !g_output && !g_output_dir && strcmp(path, "-") == 0) {
        error("%s: stdin needs -o, --output-dir or --stdout\n", g_prog);
        goto done;
    }
    if (g_stdout) {
        sp_on = spinner_start(&sp, "compressing", path);
        if (compress_buf(src, src_size, &cmp, &cmp_size, level) != 0) {
            spinner_stop(&sp, sp_on);
            goto done;
        }
        if (g_verify) {
            int const v = verify_roundtrip(src, src_size, cmp, cmp_size);
            if (v != 0) {
                spinner_stop(&sp, sp_on);
                rc = v;      /* 3: the output does not round-trip */
                goto done;
            }
        }
        spinner_stop(&sp, sp_on);
        if (fwrite(cmp, 1, cmp_size, stdout) != cmp_size) {
            error("%s: stdout: write error\n", g_prog);
            goto done;
        }
        fflush(stdout);
        rc = 0;
        goto done;
    }

    out = g_output_dir ? join_output_dir(path, g_xz ? SUFFIX_XZ : SUFFIX_NATIVE)
                       : output_name(path, g_xz ? SUFFIX_XZ : SUFFIX_NATIVE);
    if (!out) goto done;
    if (same_file(path, out)) {
        error("%s: %s: output is the input\n", g_prog, out);
        goto done;
    }
    sp_on = spinner_start(&sp, "compressing", path);
    if (compress_buf(src, src_size, &cmp, &cmp_size, level) != 0) {
        spinner_stop(&sp, sp_on);
        goto done;
    }
    if (g_verify) {
        int const v = verify_roundtrip(src, src_size, cmp, cmp_size);
        if (v != 0) {
            spinner_stop(&sp, sp_on);
            rc = v;      /* 3: the output does not round-trip */
            goto done;
        }
    }
    spinner_stop(&sp, sp_on);
    if (g_dry_run) {
        info("%s: %s: would write %zu bytes\n", g_prog, out, cmp_size);
        rc = 0;
        goto done;
    }
    if (write_atomic(out, cmp, cmp_size) != 0) goto done;
    info("%s: %s (%zu -> %zu bytes)\n", g_prog, out, src_size, cmp_size);
    rc = 0;
done:
    free(src); free(cmp); free(out);
    return rc;
}

static int cmd_decompress(const char *path)
{
    unsigned char *src = NULL, *out = NULL;
    size_t src_size = 0, out_size = 0;
    char *name = NULL;
    int rc = -1;
    Spinner sp;
    int sp_on = 0;

    if (read_file(path, &src, &src_size) != 0) return -1;
    sp_on = spinner_start(&sp, "decompressing", path);
    if (decompress_buf(src, src_size, &out, &out_size) != 0) {
        spinner_stop(&sp, sp_on);
        goto done;
    }
    spinner_stop(&sp, sp_on);

    if (g_stdout) {
        if (fwrite(out, 1, out_size, stdout) != out_size) {
            error("%s: stdout: write error\n", g_prog);
            goto done;
        }
        fflush(stdout);
        rc = 0;
        goto done;
    }
    if (strcmp(path, "-") == 0 && !g_output && !g_output_dir) {
        error("%s: stdin needs -o or --output-dir\n", g_prog);
        goto done;
    }
    const char *suf = (strlen(path) > 3 && strcmp(path + strlen(path) - 3, ".xz") == 0)
                      ? SUFFIX_XZ : SUFFIX_NATIVE;
    name = g_output_dir ? join_output_dir_decompressed(path) : output_name(path, suf);
    if (!name) {
        error("%s: %s: unknown suffix; use -o or --stdout\n", g_prog, path);
        goto done;
    }
    if (same_file(path, name)) {
        error("%s: %s: output is the input\n", g_prog, name);
        goto done;
    }
    if (g_dry_run) {
        info("%s: %s: would write %zu bytes\n", g_prog, name, out_size);
        rc = 0;
        goto done;
    }
    if (write_atomic(name, out, out_size) != 0) goto done;
    info("%s: %s (%zu bytes)\n", g_prog, name, out_size);
    rc = 0;
done:
    free(src); free(out); free(name);
    return rc;
}

static int cmd_test(const char *path)
{
    unsigned char *src = NULL, *out = NULL;
    size_t src_size = 0, out_size = 0;
    int rc = -1;

    if (read_file(path, &src, &src_size) != 0) return -1;
    if (decompress_buf(src, src_size, &out, &out_size) != 0) goto done;
    info("%s: OK (%zu -> %zu bytes)\n", path, src_size, out_size);
    rc = 0;
done:
    free(src); free(out);
    return rc;
}

static const char *format_of(const unsigned char *d, size_t n)
{
    static const unsigned char xz_magic[6] = {0xFD, '7', 'z', 'X', 'Z', 0x00};
    if (n >= 6 && memcmp(d, xz_magic, 6) == 0) return "xz";
    if (n >= 1 && (d[0] & 0x7F) <= 40) return "native";
    return "unknown";
}

static const char *xz_check_name(unsigned check)
{
    return check == 0 ? "none" : check == 1 ? "CRC32" : check == 4 ? "CRC64" : "other";
}

static void json_quote(const char *s)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  fputs("\\\"", stdout); break;
        case '\\': fputs("\\\\", stdout); break;
        case '\b': fputs("\\b", stdout); break;
        case '\f': fputs("\\f", stdout); break;
        case '\n': fputs("\\n", stdout); break;
        case '\r': fputs("\\r", stdout); break;
        case '\t': fputs("\\t", stdout); break;
        default:
            if (*p < 0x20) printf("\\u%04x", *p);
            else putchar(*p);
        }
    }
    putchar('"');
}

static void describe_text(const char *path, const unsigned char *d, size_t n, size_t file_size,
                          int detailed)
{
    const char *fmt = format_of(d, n);
    if (strcmp(fmt, "xz") == 0) {
        info("%s: xz, check %s, %zu bytes\n", path, xz_check_name(n > 7 ? (d[7] & 0x0F) : 0), file_size);
    } else if (strcmp(fmt, "native") == 0) {
        unsigned hash = (d[0] & 0x80) != 0;
        info("%s: native LZMA2, property 0x%02X, xxhash %s, %zu bytes\n",
             path, d[0] & 0x7F, hash ? "yes" : "no", file_size);
    } else {
        info("%s: not ours (%zu bytes)\n", path, file_size);
    }
    if (detailed && strcmp(fmt, "unknown") != 0) {
        unsigned long long declared = UF2_findDecompressedSize(d, n);
        if (declared != UF2_CONTENTSIZE_ERROR)
            info("%s: declares %llu decompressed bytes\n", path, declared);
    }
}

static void describe_json(const char *path, const unsigned char *d, size_t n, size_t file_size,
                          int detailed)
{
    const char *fmt = format_of(d, n);
    printf("{\"file\":");
    json_quote(path);
    printf(",\"format\":\"%s\",\"size\":%zu", fmt, file_size);
    if (strcmp(fmt, "xz") == 0) {
        printf(",\"check\":\"%s\"", xz_check_name(n > 7 ? (d[7] & 0x0F) : 0));
    } else if (strcmp(fmt, "native") == 0) {
        printf(",\"property\":%u,\"xxhash\":%s", d[0] & 0x7F,
               (d[0] & 0x80) ? "true" : "false");
    }
    if (detailed && strcmp(fmt, "unknown") != 0) {
        unsigned long long declared = UF2_findDecompressedSize(d, n);
        if (declared != UF2_CONTENTSIZE_ERROR)
            printf(",\"declared_size\":%llu", declared);
    }
    printf("}\n");
}

static int file_size_info(const char *path, unsigned long long *size, int *isdir)
{
#ifdef _WIN32
    DWORD attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        DWORD e = GetLastError();
        errno = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? ENOENT : EACCES;
        return -1;
    }
    *isdir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (*isdir) { *size = 0; return 0; }
    HANDLE h = CreateFileA(path, 0,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER sz;
    if (h == INVALID_HANDLE_VALUE) {
        errno = EACCES;
        return -1;
    }
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); return -1; }
    CloseHandle(h);
    *size = (unsigned long long)sz.QuadPart;
    return 0;
#else
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    *isdir = S_ISDIR(st.st_mode);
    *size = (unsigned long long)st.st_size;
    return 0;
#endif
}

static int cmd_list(const char *path)
{
    unsigned char *d = NULL;
    size_t n = 0;
    unsigned long long file_size;
    int isdir;
    if (file_size_info(path, &file_size, &isdir) != 0) {
        error("%s: %s: %s\n", g_prog, path, strerror(errno));
        return -1;
    }
    if (isdir) { error("%s: %s: is a directory\n", g_prog, path); return -1; }
    if (read_file(path, &d, &n) != 0) return -1;
    int ours = strcmp(format_of(d, n), "unknown") != 0;
    if (g_json) describe_json(path, d, n, (size_t)file_size, 0);
    else        describe_text(path, d, n, (size_t)file_size, 0);
    free(d);
    return ours ? 0 : -1;
}

static int cmd_info(const char *path)
{
    unsigned char *d = NULL;
    size_t n = 0;
    unsigned long long file_size;
    int isdir = 0;     /* file_size_info() leaves it unset when it fails */
    if (file_size_info(path, &file_size, &isdir) != 0 || isdir) {
        error("%s: %s: %s\n", g_prog, path, isdir ? "is a directory" : strerror(errno));
        return -1;
    }
    if (read_file(path, &d, &n) != 0) return -1;
    if (g_json) describe_json(path, d, n, (size_t)file_size, 1);
    else        describe_text(path, d, n, (size_t)file_size, 1);
    free(d);
    return 0;
}

static double now_seconds(void)
{
#ifdef _WIN32
    LARGE_INTEGER freq, count;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);
    return (double)count.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

static int cmd_bench(const char *path)
{
    unsigned char *src = NULL, *cmp = NULL, *out = NULL;
    size_t src_size = 0, cmp_size = 0, out_size = 0;
    double tc = 1e9, td = 1e9;
    int level = g_level;

    if (read_file(path, &src, &src_size) != 0) return -1;
    for (int i = 0; i < 3; i++) {
        double s = now_seconds();
        free(cmp); cmp = NULL;
        if (compress_buf(src, src_size, &cmp, &cmp_size, level) != 0) { free(src); return -1; }
        double e = now_seconds();
        if (e - s < tc) tc = e - s;
    }
    for (int i = 0; i < 3; i++) {
        double s = now_seconds();
        free(out); out = NULL;
        if (decompress_buf(cmp, cmp_size, &out, &out_size) != 0) { free(src); free(cmp); return -1; }
        double e = now_seconds();
        if (e - s < td) td = e - s;
    }
    info("%s: %zu -> %zu bytes (%.2f%%), compress %.1f MB/s, decompress %.1f MB/s\n",
         path, src_size, cmp_size, 100.0 * (double)cmp_size / (double)(src_size ? src_size : 1),
         (double)src_size / 1e6 / (tc ? tc : 1e-9),
         (double)src_size / 1e6 / (td ? td : 1e-9));
    free(src); free(cmp); free(out);
    return 0;
}

static int cmd_selftest(void)
{
    unsigned char *src = xmalloc(1u << 20);
    unsigned char *cmp = NULL, *out = NULL;
    size_t cmp_size = 0, out_size = 0;
    int levels[] = {1, 6, 10, 11};
    int rc = 0;

    for (size_t i = 0; i < (1u << 20); i++)
        src[i] = (unsigned char)("the quick brown fox jumps over the lazy dog\n"[i % 44] ^ (i >> 7));

    for (size_t k = 0; k < sizeof(levels) / sizeof(levels[0]) && rc == 0; k++) {
        for (int xz = 0; xz <= 1 && rc == 0; xz++) {
            g_xz = xz;
            if (compress_buf(src, 1u << 20, &cmp, &cmp_size, levels[k]) != 0) { rc = -1; break; }
            if (decompress_buf(cmp, cmp_size, &out, &out_size) != 0) { rc = -1; break; }
            if (out_size != (1u << 20) || memcmp(out, src, out_size) != 0) {
                error("%s: selftest: level %d %s does not round-trip; this is a bug in uflzma2\n",
                      g_prog, levels[k], xz ? "xz" : "native");
                rc = -1;
            }
            free(cmp); cmp = NULL; free(out); out = NULL;
        }
    }
    if (rc == 0) info("%s: selftest OK (levels 1, 6, 10, 11; native and xz)\n", g_prog);
    free(src); free(cmp); free(out);
    return rc;
}

/* ---- argument parsing ----------------------------------------------- */

/* Options may appear anywhere; the first bare argument is the command, the
 * rest are inputs. A bare "-" is an input (stdin). */
static int parse_common(int argc, char **argv, const char **cmd,
                        const char ***inputs, int *n_inputs)
{
    int only_inputs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!only_inputs && strcmp(a, "--") == 0) { only_inputs = 1; continue; }
        if (!only_inputs && a[0] == '-' && strcmp(a, "-") != 0) {
            if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
                if (*cmd) usage_command(*cmd); else usage(stdout);
                exit(0);
            }
            if (strcmp(a, "-V") == 0 || strcmp(a, "--version") == 0) {
                printf("%s %s (libuf-lzma2 %s)\n", g_prog, UF2_versionString(), UF2_versionString());
                exit(0);
            }
            if (strcmp(a, "-f") == 0 || strcmp(a, "--force") == 0) { g_force = 1; continue; }
            if (strcmp(a, "--stdout") == 0) { g_stdout = 1; continue; }
            if (strcmp(a, "--xz") == 0) { g_xz = 1; continue; }
            if (strcmp(a, "--no-verify") == 0) { g_verify = 0; continue; }
            if (strcmp(a, "-q") == 0) { if (g_quiet < 1) g_quiet = 1; continue; }
            if (strcmp(a, "-qq") == 0) { g_quiet = 2; continue; }
            if (strcmp(a, "--quiet") == 0) { g_quiet = 1; continue; }
            if (strcmp(a, "--json") == 0) { g_json = 1; continue; }
            if (strcmp(a, "-n") == 0 || strcmp(a, "--dry-run") == 0) { g_dry_run = 1; continue; }
            if (strncmp(a, "-o", 2) == 0 && (a[2] == '\0' || a[2] == '=')) {
                if (a[2] == '=') g_output = a + 3;
                else if (i + 1 < argc) g_output = argv[++i];
                else { error("%s: -o needs a path\n", g_prog); return -1; }
                continue;
            }
            if (strncmp(a, "--output-dir=", 13) == 0) { g_output_dir = a + 13; continue; }
            if (strncmp(a, "--max-output=", 13) == 0) {
                if (parse_size(a + 13, &g_max_output) != 0) { error("%s: bad --max-output\n", g_prog); return -1; }
                if (g_max_output == 0) g_max_output = ULLONG_MAX;
                continue;
            }
            if (strncmp(a, "--max-memory=", 13) == 0) {
                if (parse_size(a + 13, &g_max_output) != 0) { error("%s: bad --max-memory\n", g_prog); return -1; }
                if (g_max_output == 0) g_max_output = ULLONG_MAX;
                continue;
            }
            if (strncmp(a, "-th", 3) == 0) {
                const char *v;
                if (a[3] == '=') v = a + 4;
                else if (a[3] != '\0') { error("%s: use '-th N' or '--threads=N'\n", g_prog); return -1; }
                else if (i + 1 < argc) v = argv[++i];
                else { error("%s: -th needs a number\n", g_prog); return -1; }
                if (set_threads(v) != 0) return -1;
                continue;
            }
            if (strncmp(a, "--threads=", 10) == 0) { if (set_threads(a + 10) != 0) return -1; continue; }
            if (strcmp(a, "--threads") == 0) {
                if (i + 1 >= argc) { error("%s: --threads needs a number\n", g_prog); return -1; }
                if (set_threads(argv[++i]) != 0) return -1;
                continue;
            }
            if (strncmp(a, "--level=", 8) == 0) { if (set_level(a + 8) != 0) return -1; continue; }
            if (strcmp(a, "--level") == 0) {
                if (i + 1 >= argc) { error("%s: --level needs a number\n", g_prog); return -1; }
                if (set_level(argv[++i]) != 0) return -1;
                continue;
            }
            if (strncmp(a, "--color=", 8) == 0) {
                const char *v = a + 8;
                g_color = strcmp(v, "always") == 0 ? 2 : strcmp(v, "never") == 0 ? 0 : 1;
                continue;
            }
            if (strcmp(a, "--color") == 0) {
                if (i + 1 >= argc) { error("%s: --color needs auto, always or never\n", g_prog); return -1; }
                const char *v = argv[++i];
                g_color = strcmp(v, "always") == 0 ? 2 : strcmp(v, "never") == 0 ? 0 : 1;
                continue;
            }
            if (strncmp(a, "--progress=", 11) == 0) {
                const char *v = a + 11;
                g_progress = strcmp(v, "always") == 0 ? 1 : strcmp(v, "never") == 0 ? 2 : 0;
                continue;
            }
            if (strcmp(a, "--progress") == 0) {
                if (i + 1 >= argc) { error("%s: --progress needs a value\n", g_prog); return -1; }
                const char *v = argv[++i];
                g_progress = strcmp(v, "always") == 0 ? 1 : strcmp(v, "never") == 0 ? 2 : 0;
                continue;
            }
            if (strcmp(a, "--no-progress") == 0) { g_progress = 2; continue; }
            if (strcmp(a, "--output-dir") == 0) {
                if (i + 1 >= argc) { error("%s: --output-dir needs a path\n", g_prog); return -1; }
                g_output_dir = argv[++i];
                continue;
            }
            if (strcmp(a, "--max-output") == 0 || strcmp(a, "--max-memory") == 0) {
                if (i + 1 >= argc) { error("%s: %s needs a size\n", g_prog, a); return -1; }
                if (parse_size(argv[++i], &g_max_output) != 0) { error("%s: bad %s\n", g_prog, a); return -1; }
                if (g_max_output == 0) g_max_output = ULLONG_MAX;
                continue;
            }
            error("%s: unknown option: %s\n", g_prog, a);
            return -1;
        }
        if (!*cmd) { *cmd = a; continue; }
        const char **nb = realloc((void *)*inputs, (size_t)(*n_inputs + 1) * sizeof(char *));
        if (!nb) { error("%s: out of memory\n", g_prog); return -1; }
        *inputs = nb;
        (*inputs)[(*n_inputs)++] = a;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *cmd = NULL;
    const char **inputs = NULL;
    int n_inputs = 0;
    int rc = 0;

    g_prog = argv[0] ? argv[0] : "uflzma2";
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc < 2) { usage(stderr); return 2; }
    if (parse_common(argc, argv, &cmd, &inputs, &n_inputs) != 0) return 2;
    if (!cmd) { usage(stderr); return 2; }

    if (g_output && g_output_dir) {
        error("%s: -o and --output-dir are exclusive\n", g_prog);
        free(inputs);
        return 2;
    }
    if (g_output && g_stdout) {
        error("%s: -o and --stdout are exclusive\n", g_prog);
        free(inputs);
        return 2;
    }
    if (g_output_dir) {
        int isdir = 0;
#ifdef _WIN32
        DWORD attr = GetFileAttributesA(g_output_dir);
        isdir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
        struct stat st;
        isdir = stat(g_output_dir, &st) == 0 && S_ISDIR(st.st_mode);
#endif
        if (!isdir) {
            error("%s: --output-dir: %s: not a directory\n", g_prog, g_output_dir);
            free(inputs);
            return 2;
        }
    }

    if (strcmp(cmd, "selftest") == 0) { free(inputs); return cmd_selftest() == 0 ? 0 : 3; }

    if (strcmp(cmd, "a") == 0 || strcmp(cmd, "x") == 0 || strcmp(cmd, "t") == 0 ||
        strcmp(cmd, "list") == 0 || strcmp(cmd, "info") == 0 || strcmp(cmd, "bench") == 0) {
        if (n_inputs == 0) { usage_command(cmd); free(inputs); return 2; }
    } else {
        error("%s: unknown command: %s\n", g_prog, cmd);
        free(inputs);
        return 2;
    }

    if (n_inputs > 1 && g_output && !g_output_dir) {
        error("%s: -o takes one output; use --output-dir for several inputs\n", g_prog);
        free(inputs);
        return 2;
    }

    for (int k = 0; k < n_inputs; k++) {
        const char *path = inputs[k];
        int r;
        if (strcmp(path, "-") == 0 && (cmd[0] == 'l' || cmd[0] == 'i')) {
            error("%s: %s: needs a file\n", g_prog, cmd);
            rc = 1;
            continue;
        }
        if (strcmp(cmd, "a") == 0) r = cmd_compress(path);
        else if (strcmp(cmd, "x") == 0) r = cmd_decompress(path);
        else if (strcmp(cmd, "t") == 0) r = cmd_test(path);
        else if (strcmp(cmd, "list") == 0) r = cmd_list(path);
        else if (strcmp(cmd, "info") == 0) r = cmd_info(path);
        else r = cmd_bench(path);
        if (r == 3) rc = 3;               /* a bug in the tool outranks a file that failed */
        else if (r != 0 && rc == 0) rc = 1;
    }
    free(inputs);
    return rc;
}
