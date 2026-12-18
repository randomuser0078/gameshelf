/* texprep: fills the runtime's ASTC pack (vk_astc.cpp: astc_cache/pack2.bin + index2.bin) ahead of play from a game's BNTX textures,
   so a first visit to a course or area no longer waits for the CPU to transcode its ASTC textures (Mario Kart World: frames of up to
   7 s while loading, and its race dropping to 30 fps while ~430 new textures were transcoded in 5 s).

   It does what the runtime's texture workers do (vk_sparse.inc sp_tex_job_run, via vk_tex.c's upload) with the runtime's own code:
   each mip level of each layer is deswizzled from the BNTX's block-linear data with s2tex (Switch 2 GOB order, the BRTI's block
   height), keyed by vka_key_of and, unless the pack has it, transcoded by the same fast BC7 encode and stored (vka_prefetch). So the
   keys are the ones the game's uploads look up. Levels under min_edge x min_edge texels are left out: the runtime transcodes those
   inline and never asks the pack (NXRT_VK_ASYNC_MIN, 128). Keep min_edge equal to the game's NXRT_VK_ASYNC_MIN: a game profile that
   lowers it (MKW: 16) sends the smaller levels to the workers, which do ask the pack, so run texprep with that min_edge too. Pass the
   profile's NXRT_VK_ASTC_PACK_MB as well (MKW 60000): past the cap (default 32000) the pack keeps nothing.

   texprep <dir> <pack dir> [threads 2] [min_edge 128]: every *.bntx.zs / *.bntx under <dir>. The game must not run meanwhile (the
   pack is opened exclusively). Threads run at the lowest priority; 2 by default (this laptop had a thermal reset under long all-core
   loads). Reports how many levels were in the pack already (a high share on textures the game has used proves the keys match). */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zstd.h>
#include "../../runtime/nvn/s2tex/s2tex.h"
#include "../../runtime/nvn/vk/vk_astc.h"

void vka_key_of(const uint8_t *astc, size_t n, uint32_t w, uint32_t h, uint32_t s, int bw, int bh, int srgb, vka_key *out);
int vka_pack_has(const vka_key *key, size_t size);
int vka_pack_ready(void);
uint64_t vka_pack_bytes(void);

/* what vk_astc.cpp needs from the rest of the runtime */
void nxrt_logf(const char *fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); fputc('\n', stderr); }
int vkt_bc3_opaque(const uint8_t *src, size_t size) { (void)src; (void)size; return 0; }
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

static char **g_files; static int g_nfiles, g_cap; static atomic_int g_next;
static atomic_ullong s_tex, s_lv, s_have, s_done, s_small, s_bad, s_mipdiff, s_files, s_in_bytes;
static int g_min_edge = 128;
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void add_file(const char *p) { if (g_nfiles == g_cap) { g_cap = g_cap ? g_cap * 2 : 4096; g_files = realloc(g_files, sizeof *g_files * g_cap); } g_files[g_nfiles++] = strdup(p); }
static int ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcmp(s + a - b, e); }
static void walk(const char *dir) {
    DIR *d = opendir(dir); if (!d) return; struct dirent *e; char p[4096];
    while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st; if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) walk(p); else if (ends(p, ".bntx.zs") || ends(p, ".bntx")) add_file(p); }
    closedir(d);
}
static uint8_t *read_all(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL; fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(sz > 0 ? sz : 1); if (b && fread(b, 1, sz, f) != (size_t)sz) { free(b); b = NULL; } fclose(f); *n = (size_t)sz; return b;
}
static uint8_t *unzstd(const uint8_t *in, size_t n, size_t *out_n) {
    unsigned long long sz = ZSTD_getFrameContentSize(in, n);
    if (sz == ZSTD_CONTENTSIZE_ERROR || sz == ZSTD_CONTENTSIZE_UNKNOWN || sz > (1ull << 32)) return NULL;
    uint8_t *o = malloc(sz ? sz : 1); size_t r = ZSTD_decompress(o, sz, in, n);
    if (ZSTD_isError(r)) { free(o); return NULL; } *out_n = r; return o;
}
static const uint8_t ASTC_B[14][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};

static void one_texture(const uint8_t *d, size_t n, uint64_t info) {
    if (info + 0x78 > n || memcmp(d + info, "BRTI", 4)) return;
    uint32_t fmt; memcpy(&fmt, d + info + 0x1c, 4);
    uint32_t type = fmt >> 8, var = fmt & 0xff; if (type < 0x2d || type > 0x3a || (var != 1 && var != 6)) return;   /* ASTC, UNORM or sRGB */
    int bw = ASTC_B[type - 0x2d][0], bh = ASTC_B[type - 0x2d][1], srgb = var == 6;
    uint8_t dim = d[info + 0x11]; uint16_t tile, mips; memcpy(&tile, d + info + 0x12, 2); memcpy(&mips, d + info + 0x16, 2);
    uint32_t g[5]; memcpy(g, d + info + 0x24, 20); uint32_t w = g[0], h = g[1], depth = g[2], layers = g[3], bhl = g[4];
    uint32_t image_size; memcpy(&image_size, d + info + 0x50, 4);
    uint64_t mip_ptr; memcpy(&mip_ptr, d + info + 0x70, 8);
    if (dim != 2 || depth > 1 || tile != 0 || !mips || mips > 16 || bhl > 5 || !layers || layers > 4096 || mip_ptr + 8ull * mips > n) return;
    uint64_t off0; memcpy(&off0, d + mip_ptr, 8); if (off0 >= n || off0 + image_size > n) { s_bad++; return; }
    s2tex_texture t = {w, h, 1, (uint32_t)bw, (uint32_t)bh, 16, bhl, 0, mips, S2TEX_SWITCH2};
    uint64_t stride = layers > 1 ? s2tex_layer_stride(&t) : s2tex_layer_size(&t);
    s_tex++;
    for (uint32_t level = 0; level < mips; level++) {   /* the BRTI's own mip offsets against s2tex's (layer 0): a mismatch means the layout is read wrong */
        s2tex_surface s; uint64_t lo = s2tex_level(&t, level, &s); uint64_t bo; memcpy(&bo, d + mip_ptr + 8 * level, 8);
        if (lo == UINT64_MAX || bo - off0 != lo) { s_mipdiff++; return; }
    }
    for (uint32_t layer = 0; layer < layers; layer++)
        for (uint32_t level = 0; level < mips; level++) {
            uint32_t lw = w >> level ? w >> level : 1, lh = h >> level ? h >> level : 1;
            if ((uint64_t)lw * lh < (uint64_t)g_min_edge * g_min_edge) { s_small++; continue; }
            s2tex_surface s; uint64_t lo = s2tex_level(&t, level, &s), base = off0 + layer * stride + lo;
            uint64_t need = s2tex_size(&s); if (base + need > off0 + image_size || base + need > n) { s_bad++; continue; }
            size_t row = (size_t)s.width * 16, lsz = row * s.height; uint8_t *lin = malloc(lsz ? lsz : 1);
            if (!lin || s2tex_deswizzle(&s, d + base, need, lin, row, 0)) { free(lin); s_bad++; continue; }
            vka_key k; vka_key_of(lin, lsz, lw, lh, 1, bw, bh, srgb, &k); s_lv++;
            if (vka_pack_has(&k, vka_bc7_size(lw, lh, 1))) s_have++;
            else if (vka_prefetch(lin, lw, lh, bw, bh, srgb, NULL) != -2) s_done++; else s_bad++;
            free(lin);
        }
}
static void one_blob(uint8_t *raw, size_t n) {   /* one_file's body for a file already in memory (takes raw) */
    size_t m = 0; s_in_bytes += n;
    uint8_t *d = raw; if (n >= 4 && !memcmp(raw, "\x28\xb5\x2f\xfd", 4)) { d = unzstd(raw, n, &m); free(raw); raw = NULL; n = m; if (!d) { s_bad++; s_files++; return; } }
    if (n >= 0x38 && !memcmp(d, "BNTX", 4)) {
        uint32_t fsz; memcpy(&fsz, d + 0x1c, 4); if (fsz >= 0x38 && fsz <= n) n = fsz;
        uint32_t count; uint64_t table; memcpy(&count, d + 0x24, 4); memcpy(&table, d + 0x28, 8);
        if (count < 100000 && table + 8ull * count <= n)
            for (uint32_t i = 0; i < count; i++) { uint64_t info; memcpy(&info, d + table + 8ull * i, 8); one_texture(d, n, info); }
    }
    free(raw ? raw : d); s_files++;
}
static void one_file(const char *p) { size_t n = 0; uint8_t *raw = read_all(p, &n); if (!raw) return; one_blob(raw, n); }
static void *worker(void *a) {
    (void)a; setpriority(PRIO_PROCESS, 0, 19);
    for (;;) { int i = atomic_fetch_add(&g_next, 1); if (i >= g_nfiles) break; one_file(g_files[i]); }
    return NULL;
}

/* "texprep - <pack dir> ...": the files come on stdin instead of from a folder, so a game read in place from its package (.nup, .nsp, archives:
   tools/prepare_game.py reads them with nxs_prebuild's readers) needs no unpacking. Stream: "TXP1", then per file u32 name length, the name,
   u64 size, the bytes (little-endian); it ends at end of input. A queue of QMAX files at most sits between the reader and the workers. 2026-12-03 */
#define QMAX 8
static struct { uint8_t *d; size_t n; } g_q[QMAX]; static int g_qh, g_qn, g_qeof;
static pthread_mutex_t g_qm = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_qc = PTHREAD_COND_INITIALIZER;
static atomic_ullong s_queued;
static int read_n(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }
static void *stream_worker(void *a) {
    (void)a; setpriority(PRIO_PROCESS, 0, 19);
    for (;;) {
        pthread_mutex_lock(&g_qm);
        while (!g_qn && !g_qeof) pthread_cond_wait(&g_qc, &g_qm);
        if (!g_qn) { pthread_mutex_unlock(&g_qm); break; }
        uint8_t *d = g_q[g_qh].d; size_t n = g_q[g_qh].n; g_qh = (g_qh + 1) % QMAX; g_qn--;
        pthread_cond_broadcast(&g_qc); pthread_mutex_unlock(&g_qm);
        one_blob(d, n);
    }
    return NULL;
}
static int stream_read(void) {   /* the reader (main thread): 0 at a clean end, 1 when the stream is cut short or malformed */
    char magic[4]; if (!read_n(magic, 4)) return 0; if (memcmp(magic, "TXP1", 4)) { fprintf(stderr, "texprep: stdin is not a TXP1 stream\n"); return 1; }
    for (;;) {
        uint32_t nl; if (!read_n(&nl, 4)) return 0;
        char name[4096]; uint64_t sz;
        if (nl >= sizeof name || !read_n(name, nl) || !read_n(&sz, 8) || sz > (1ull << 33)) { fprintf(stderr, "texprep: stream cut short\n"); return 1; }
        uint8_t *d = malloc(sz ? sz : 1); if (!d || (sz && !read_n(d, sz))) { free(d); fprintf(stderr, "texprep: stream cut short\n"); return 1; }
        pthread_mutex_lock(&g_qm);
        while (g_qn == QMAX) pthread_cond_wait(&g_qc, &g_qm);
        g_q[(g_qh + g_qn) % QMAX].d = d; g_q[(g_qh + g_qn) % QMAX].n = sz; g_qn++; s_queued++;
        pthread_cond_broadcast(&g_qc); pthread_mutex_unlock(&g_qm);
    }
}
/* the converter (astcenc, bc7enc) is built for x86-64-v3 like the runtime: say so on an older processor instead of an
   "illegal instruction" (runtime/entry.c's check; the release audit looks for its words). SWR_CPU_PRETEND_MISSING=avx2 tests it */
__attribute__((constructor(101))) static void cpu_check_(void) {
    static const char *const need[] = {"avx2", "fma", "f16c", "popcnt"}, *const shown[] = {"AVX2", "FMA", "F16C", "POPCNT"};
    const char *pretend = getenv("SWR_CPU_PRETEND_MISSING");
    __builtin_cpu_init();
    char missing[64] = "";
    for (int i = 0; i < 4; i++) {
        int have = i == 0 ? __builtin_cpu_supports("avx2") : i == 1 ? __builtin_cpu_supports("fma")
                 : i == 2 ? __builtin_cpu_supports("f16c") : __builtin_cpu_supports("popcnt");
        if (pretend && strstr(pretend, need[i])) have = 0;
        if (!have) { if (missing[0]) strcat(missing, ", "); strcat(missing, shown[i]); }
    }
    if (missing[0]) {
        fprintf(stderr, "texprep: FATAL: This processor is too old for the game runtime's texture converter. It needs AVX2, FMA, F16C "
                        "and POPCNT. Missing here: %s.\n", missing);
        _exit(3);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "texprep <romfs dir | - (TXP1 stream on stdin)> <pack dir> [threads 2] [min_edge 128]\n"); return 2; }
    int threads = argc > 3 ? atoi(argv[3]) : 2; if (threads < 1) threads = 1; if (threads > 16) threads = 16;
    if (argc > 4) g_min_edge = atoi(argv[4]);
    mkdir(argv[2], 0755); setenv("NXRT_VK_ASTC_PACK_DIR", argv[2], 1); setenv("NXRT_VK_PREFETCH_MB", "1", 1);
    if (!vka_pack_ready()) { fprintf(stderr, "texprep: the pack in %s could not be opened (is the game running?)\n", argv[2]); return 1; }
    uint64_t start_bytes = vka_pack_bytes();
    fprintf(stderr, "texprep: pack %s holds %llu MB\n", argv[2], (unsigned long long)(start_bytes >> 20));
    pthread_t th[16]; double t0 = now_s(), last = t0;
    if (!strcmp(argv[1], "-")) {
        fprintf(stderr, "texprep: files from stdin, %d threads at the lowest priority\n", threads);
        for (int i = 0; i < threads; i++) pthread_create(&th[i], NULL, stream_worker, NULL);
        int cut = stream_read();
        pthread_mutex_lock(&g_qm); g_qeof = 1; pthread_cond_broadcast(&g_qc); pthread_mutex_unlock(&g_qm);
        for (int i = 0; i < threads; i++) pthread_join(th[i], NULL);
        fprintf(stderr, "texprep: done: %llu files, %llu ASTC textures, %llu levels, %llu were in the pack, %llu transcoded, %llu small left out, %llu unreadable, %llu layout mismatches, pack %llu MB, %.0f s\n",
                (unsigned long long)s_files, (unsigned long long)s_tex, (unsigned long long)s_lv, (unsigned long long)s_have, (unsigned long long)s_done, (unsigned long long)s_small,
                (unsigned long long)s_bad, (unsigned long long)s_mipdiff, (unsigned long long)(vka_pack_bytes() >> 20), now_s() - t0);
        if (s_done && vka_pack_bytes() == start_bytes) {
            const char *cap = getenv("NXRT_VK_ASTC_PACK_MB");
            fprintf(stderr, "texprep: NOTHING WAS STORED: the pack is at its cap (NXRT_VK_ASTC_PACK_MB=%s)\n", cap && *cap ? cap : "unset, 32000");
            return 1;
        }
        return cut ? 3 : 0;
    }
    walk(argv[1]); fprintf(stderr, "texprep: %d BNTX files under %s, %d threads at the lowest priority\n", g_nfiles, argv[1], threads);
    for (int i = 0; i < threads; i++) pthread_create(&th[i], NULL, worker, NULL);
    for (;;) { sleep(1); int i = atomic_load(&g_next); double t = now_s();
        if (t - last >= 30 || i >= g_nfiles) { last = t;
            fprintf(stderr, "texprep: %llu/%d files, %llu ASTC textures, %llu levels: %llu in the pack already, %llu transcoded, %llu small left out, %llu unreadable, %llu layout mismatches; pack %llu MB, %.0f s\n",
                    (unsigned long long)s_files, g_nfiles, (unsigned long long)s_tex, (unsigned long long)s_lv, (unsigned long long)s_have, (unsigned long long)s_done,
                    (unsigned long long)s_small, (unsigned long long)s_bad, (unsigned long long)s_mipdiff, (unsigned long long)(vka_pack_bytes() >> 20), t - t0); }
        if (i >= g_nfiles) break; }
    for (int i = 0; i < threads; i++) pthread_join(th[i], NULL);
    fprintf(stderr, "texprep: done: %llu levels, %llu were in the pack, %llu transcoded, %llu layout mismatches, pack %llu MB, %.0f s\n", (unsigned long long)s_lv,
            (unsigned long long)s_have, (unsigned long long)s_done, (unsigned long long)s_mipdiff, (unsigned long long)(vka_pack_bytes() >> 20), now_s() - t0);
    // vka_pack_put drops a level without a word once the pack would pass NXRT_VK_ASTC_PACK_MB (default 32000): texprep runs outside the game, so
    // the game profile's cap (MKW 60000) does not apply here. 2026-11-28: 57,047 levels "transcoded" into a 38 GB pack, none of them kept
    if (s_done && vka_pack_bytes() == start_bytes) {
        const char *cap = getenv("NXRT_VK_ASTC_PACK_MB");
        fprintf(stderr, "texprep: NOTHING WAS STORED: %llu levels transcoded but the pack did not grow - it is at its cap (NXRT_VK_ASTC_PACK_MB=%s); run again with the game profile's value\n",
                (unsigned long long)s_done, cap && *cap ? cap : "unset, 32000");
        return 1;
    }
    return 0;
}
