// The run-time side of nxshader (nxs_rt.h).
#include "nxs_rt.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#include "dm.h"
#include <stdatomic.h>
#include <wchar.h>

static swr_once g_once = SWR_ONCE_INIT;
static int g_on;
static char g_cache[1024], g_dump[1024], g_tool[2048], g_build[1024];
static nxs_counts g_n;
static swr_lock g_lk = SWR_LOCK_INIT;

#define ufopen(p, m) swr_fopen((p), (m))   // paths and folders: host/swr_fs.h (c3 slice 3a)
#define isdir swr_is_dir
#define isfile swr_is_file
#define mkdirs swr_mkdirs
static char *slurp(const char *path, size_t *n, int nul) {
    FILE *f = ufopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = len >= 0 ? malloc((size_t)len + 1) : NULL;
    if (b && fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); b = NULL; }
    fclose(f);
    if (b) { if (nul) b[len] = 0; *n = (size_t)len; }
    return b;
}

static void init_once(void) {
    const char *e = getenv("NXRT_SHADER_CACHE");
    char repo[1024] = "";
    {   // the executable lives in <repo>/build/<tree>/bin
        if (swr_exe_path(repo, sizeof repo)) for (int up = 0; up < 4; up++) swr_dirname(repo);
    }
    if (e && *e) snprintf(g_cache, sizeof g_cache, "%s", e);
    else if (*repo) snprintf(g_cache, sizeof g_cache, "%s" SWR_SEP "_local" SWR_SEP "nxshader" SWR_SEP "cache", repo);
    const char *d = getenv("NXRT_SHADER_DUMP"); snprintf(g_dump, sizeof g_dump, "%s", d && *d ? d : "");
    if (!*g_dump) snprintf(g_dump, sizeof g_dump, "%s" SWR_SEP "dumps", g_cache);
    const char *b = getenv("NXRT_SHADER_BUILD"); snprintf(g_build, sizeof g_build, "%s", b ? b : "");
    const char *t = getenv("NXRT_SHADER_TOOL");
    char tool_py[1100]; snprintf(tool_py, sizeof tool_py, "%s" SWR_SEP "src" SWR_SEP "nxshader" SWR_SEP "nxshader.py", repo);
    if (t && *t) snprintf(g_tool, sizeof g_tool, "%s", strcmp(t, "off") ? t : "");
    else if (*repo && isfile(tool_py)) snprintf(g_tool, sizeof g_tool, "py -3 -I \"%s\" --cache \"%s\"", tool_py, g_cache);
    if (*g_cache && getenv("SWR_NXS_LIVE")) mkdirs(g_cache);   // SWR: the live translator (nvn_hook.c) fills it while the game runs
    g_on = *g_cache && isdir(g_cache);
    if (g_on) LOG("[nxs] shader cache %s; dumps to %s; on-demand translation %s", g_cache, g_dump, *g_tool ? g_tool : "off (NXRT_SHADER_TOOL)");
    return;
}
static void init(void) { swr_once_run(&g_once, init_once); }
int nxs_rt_enabled(void) { init(); return g_on; }
const char *nxs_rt_cache_dir(void) { init(); return g_cache; }

// ---------- the key table ----------
enum { E_UNKNOWN, E_FOUND, E_MISSING };
typedef struct ent { char key[17]; int state, requested, dumped, failed; uint64_t next_look, miss_t0; nxs_shader sh; struct ent *next; } ent;
enum { NB = 4096 };
static ent *g_tab[NB];
static ent *find(const char *key, int make) {   // g_lk held exclusively when make
    uint64_t h = 1469598103934665603ull; for (const char *k = key; *k; k++) h = (h ^ (uint8_t)*k) * 1099511628211ull;
    ent **e = &g_tab[h % NB];
    while (*e && strcmp((*e)->key, key)) e = &(*e)->next;
    if (!*e && make) { ent *n = calloc(1, sizeof *n); if (!n) die("shader table allocation failed"); snprintf(n->key, sizeof n->key, "%s", key); *e = n; }
    return *e;
}
static int chain_of(char *out, size_t n) {
    char p[1100]; snprintf(p, sizeof p, "%s" SWR_SEP "vk" SWR_SEP "CHAIN", g_cache);
    size_t len; char *c = slurp(p, &len, 1); if (!c) return 0;
    size_t k = 0; while (k + 1 < n && c[k] && c[k] != '\n' && c[k] != '\r') { out[k] = c[k]; k++; } out[k] = 0;
    free(c); return k > 0;
}
static int load(ent *e) {   // g_lk held: the cache's entry, when it exists and its chain is the cache's
    char base[1100], p[1200], chain[64]; snprintf(base, sizeof base, "%s" SWR_SEP "vk" SWR_SEP "%s", g_cache, e->key);
    snprintf(p, sizeof p, "%s.json", base); size_t jn, sn; char *j = slurp(p, &jn, 1);
    if (!j) return 0;
    snprintf(p, sizeof p, "%s.spv", base); char *s = slurp(p, &sn, 0);
    const char *c = strstr(j, "\"chain\": \"");
    int ok = s && sn >= 20 && !(sn & 3) && chain_of(chain, sizeof chain) && c && !strncmp(c + 10, chain, strlen(chain)) && c[10 + strlen(chain)] == '"';
    // a task payload past Vulkan's 16384 bytes, translated before such payloads went through a buffer (nxs_cache.py big_payload_unfixed): it stops the GPU (b64), so it is made again
    if (ok) { const char *pl = strstr(j, "\"payload\": "); if (pl && atoi(pl + 11) > 16384 && !strstr(j, "\"task\": false") && !strstr(j, "\"payload_buf\"")) ok = 0; }
    if (!ok) { if (s && j && c) g_n.stale++; free(j); free(s); return 0; }
    e->sh = (nxs_shader){{0}, (const uint8_t *)s, sn, j, jn}; snprintf(e->sh.key, sizeof e->sh.key, "%s", e->key);
    e->state = E_FOUND; g_n.keys++;
    return 1;
}

// ---------- on-demand translation: NXRT_SHADER_JOBS at a time (default 2, at most 4), at below-normal priority ----------
// M7: two at once halve a fresh build's first start, when the title screen and the first area ask for about a hundred run-time shaders at about 0.7 s each
typedef struct req { char key[17]; struct req *next; } req;
static req *g_q, **g_qt = &g_q; static swr_lock g_qlk = SWR_LOCK_INIT; static swr_cond g_qcv = SWR_COND_INIT;
static int g_qbusy, g_qthread;   // translations running, worker threads started
static unsigned __stdcall qthread(void *a) {
    (void)a; swr_thread_name("nxs translate"); swr_thread_priority(SWR_PRIO_BELOW);   // was set by the starter on its handle
    for (;;) {
        swr_lock_take(&g_qlk);
        while (!g_q) { swr_cond_wake_all(&g_qcv); swr_cond_wait(&g_qcv, &g_qlk, SWR_FOREVER); }
        req *r = g_q; g_q = r->next; if (!g_q) g_qt = &g_q; g_qbusy++;
        swr_lock_drop(&g_qlk);
        char cmd[4096], logp[1200]; uint64_t t0 = now_ns();
        snprintf(cmd, sizeof cmd, "%s ondemand --dump \"%s\" --key %s%s%s%s", g_tool, g_dump, r->key, *g_build ? " --build \"" : "", g_build, *g_build ? "\"" : "");
        snprintf(logp, sizeof logp, "%s" SWR_SEP "%s.log", g_dump, r->key);
        DWORD code = (DWORD)swr_proc_run(cmd, logp, 1);   /* host/swr_sys.h: Windows as before; Linux too since c3 slice 4 (was always 999) */
        swr_lock_take(&g_lk);
        ent *e = find(r->key, 1);
        int got = code == 0 && load(e);
        if (got) { g_n.arrived++; LOG("[nxs] shader %s translated on demand in %.1f s", r->key, (now_ns() - t0) / 1e9); }
        else { e->failed = 1; g_n.failed++; LOG("[RED] shader %s: on-demand translation failed (exit %lu; %s)", r->key, (unsigned long)code, logp); }
        swr_lock_drop(&g_lk);
        free(r);
        swr_lock_take(&g_qlk); g_qbusy--; swr_cond_wake_all(&g_qcv); swr_lock_drop(&g_qlk);
    }
    return 0;
}
static void request(const char *key) {
    req *r = calloc(1, sizeof *r); if (!r) return;
    snprintf(r->key, sizeof r->key, "%s", key);
    swr_lock_take(&g_qlk);
    *g_qt = r; g_qt = &r->next;
    const char *j = getenv("NXRT_SHADER_JOBS"); int jobs = j && *j ? atoi(j) : 2; jobs = jobs < 1 ? 1 : jobs > 4 ? 4 : jobs;
    while (g_qthread < jobs) {
        g_qthread++; swr_thread_close(swr_thread_start(qthread, NULL, 0));
    }
    swr_cond_wake_all(&g_qcv);
    swr_lock_drop(&g_qlk);
}
void nxs_rt_wait_idle(uint64_t timeout_ns) {
    uint64_t t0 = now_ns();
    swr_lock_take(&g_qlk);
    while ((g_q || g_qbusy) && now_ns() - t0 < timeout_ns) swr_cond_wait(&g_qcv, &g_qlk, 100);
    swr_lock_drop(&g_qlk);
}

// The dump in DM_NVN_SHDUMP's format (nvn_mtl.m): <key>.ctl, the 0x880-byte control section (a Switch 2 block is its 0xe0 bytes, the rest zeros), <key>.code, the code area
static char g_dump_why[160];   // why the last dump failed (g_lk held), for the miss's log line
static int dump(const char *key, const NVNshaderData *sd) {
    if (!sd->control) { snprintf(g_dump_why, sizeof g_dump_why, "no control section"); return 0; }
    const uint8_t *c = sd->control; uint32_t m, a, b, v, ncode; memcpy(&m, c, 4); memcpy(&a, c + 4, 4); memcpy(&b, c + 8, 4); memcpy(&v, c + 0x18, 4); memcpy(&ncode, c + 0x704, 4);
    // SWR: some games (Mario Kart World) leave +0x18 at 0, so the version word alone decides. The magic with version 0xc9 is what
    // prog_key (hle_nvn.c nvn2_ctl) keys as Switch 2: a +8 other than 0x11 / 0xb read +0x704, past the 0xe0-byte block, and was never dumped
    int s2 = a == 0xc9 && (b == 0x11 || b == 0xb || m == 0x98761234u);
    if (s2) memcpy(&ncode, c + 0x44, 4);
    if (!sd->data || !ncode || ncode >= (1u << 24)) {
        snprintf(g_dump_why, sizeof g_dump_why, "control %08x %08x %08x version %08x, %s code area %#llx, %u bytes", m, a, b, v, s2 ? "Switch 2" : "Switch 1",
                 (unsigned long long)sd->data, ncode);
        return 0;
    }
    uint8_t ctl[0x880] = {0}; memcpy(ctl, c, s2 ? 0xe0 : 0x880);
    mkdirs(g_dump);
    char p[1200]; FILE *f;
    snprintf(p, sizeof p, "%s" SWR_SEP "%s.ctl", g_dump, key); if (!(f = ufopen(p, "wb"))) return 0; fwrite(ctl, 1, sizeof ctl, f); fclose(f);
    snprintf(p, sizeof p, "%s" SWR_SEP "%s.code", g_dump, key); if (!(f = ufopen(p, "wb"))) return 0; fwrite(nxrt_g2h(sd->data), 1, ncode, f); fclose(f);
    return 1;
}
int nxs_rt_force_look;   // a caller waiting for the live translator: missing entries are looked for at every call, not twice a second
static const nxs_shader *get(const char *key, const NVNshaderData *sd) {
    init();
    if (!g_on) return NULL;
    swr_lock_take(&g_lk);
    g_n.lookups++;
    ent *e = find(key, 1);
    if (e->state == E_FOUND) { g_n.found++; swr_lock_drop(&g_lk); return &e->sh; }
    uint64_t now = now_ns();
    if (e->state == E_UNKNOWN || now >= e->next_look || nxs_rt_force_look) {   // a missing entry is looked for again twice a second (on-demand results, a build run meanwhile)
        if (load(e)) { if (e->state == E_FOUND && e->miss_t0) g_n.arrived++, LOG("[nxs] shader %s is in the cache now (%.1f s after it was missed)", key, (now - e->miss_t0) / 1e9); g_n.found++; swr_lock_drop(&g_lk); return &e->sh; }
        e->next_look = now + 500000000ull;
    }
    int first = e->state == E_UNKNOWN;
    if (first) { e->state = E_MISSING; e->miss_t0 = now; g_n.missing_keys++; }
    int dumped = 0;
    char why[160] = "";
    if (!e->dumped && sd && dump(key, sd)) { dumped = e->dumped = 1; g_n.dumped++; if (*g_tool) { e->requested = 1; g_n.requested++; } }
    else if (sd) memcpy(why, g_dump_why, sizeof why);
    swr_lock_drop(&g_lk);
    if (first || dumped) LOG("[RED] shader %s is not in the shader cache (%s)%s%s", key, g_cache,
                             dumped ? (*g_tool ? ": dumped, on-demand translation requested" : ": dumped (no on-demand translation: NXRT_SHADER_TOOL)") : sd ? ": could not be dumped: " : "",
                             why);
    if (dumped && *g_tool) request(key);
    return NULL;
}
const nxs_shader *nxs_get(const char *key) { return get(key, NULL); }
// M6 phase B: a quiet lookup for the pipeline prewarm (vk_pipe.c), whose lists may name another game version's shaders: the entry when the cache has it, else NULL, nothing
// logged and nothing marked missing (a real miss later is still logged, dumped and requested)
const nxs_shader *nxs_peek(const char *key) {
    init();
    if (!g_on || !key || strlen(key) != 16) return NULL;
    swr_lock_take(&g_lk);
    ent *e = find(key, 1); const nxs_shader *r = NULL;
    if (e->state == E_FOUND || (e->state == E_UNKNOWN && load(e))) r = &e->sh;
    swr_lock_drop(&g_lk);
    return r;
}
int nxs_resolve(const prog_t *p, unsigned i, const nxs_shader **out) {
    uint8_t k[8]; char key[17];
    if (!prog_key(p, i, k)) return -1;
    for (int j = 0; j < 8; j++) snprintf(key + 2 * j, 3, "%02x", k[j]);
    *out = get(key, &p->sd[i]);
    return *out != NULL;
}
// The keys of every shader of one stage in the cache ("cs", "vs", ...: the reflection's "stage"), for the compute pipeline prewarm (vk_pipe.c).
// A scan of the cache folder: each reflection's first bytes are read. Returns the count; *out is malloc'd 17-byte keys
typedef struct { const char *dir, *want; char (**out)[17]; int n, cap; } nxs_list_st;
static void nxs_list_one(const char *name, void *arg) {
    nxs_list_st *L = arg; size_t l = strlen(name); if (l != 21 || strcmp(name + 16, ".json")) return;
    char p[1200], head[400] = {0}; snprintf(p, sizeof p, "%s" SWR_SEP "%s", L->dir, name);
    FILE *f = swr_fopen(p, "rb"); if (!f) return; size_t r = fread(head, 1, sizeof head - 1, f); fclose(f); head[r] = 0;
    if (!strstr(head, L->want)) return;
    if (L->n == L->cap) { L->cap = L->cap ? 2 * L->cap : 1024; *L->out = realloc(*L->out, (size_t)L->cap * 17); }
    memcpy((*L->out)[L->n], name, 16); (*L->out)[L->n][16] = 0; L->n++;
}
int nxs_list(const char *stage, char (**out)[17]) {
    init(); *out = NULL; if (!g_on) return 0;
    char dir[1100], want[32]; snprintf(dir, sizeof dir, "%s" SWR_SEP "vk", g_cache); snprintf(want, sizeof want, "\"stage\": \"%s\"", stage);
    nxs_list_st L = { dir, want, out, 0, 0 }; swr_dir_each(dir, nxs_list_one, &L); return L.n;
}
// Gives back a loaded shader's module and reflection (the prewarm, once the backend made its own objects from them). The entry is read again from
// the cache if it is asked for later; its key, which callers holding the entry read, stays
void nxs_release(const char *key) {
    if (!g_on || !key) return;
    swr_lock_take(&g_lk);
    ent *e = find(key, 0);
    if (e && e->state == E_FOUND) { free((void *)e->sh.spv); free((void *)e->sh.json); e->sh.spv = NULL; e->sh.json = NULL; e->sh.spv_size = e->sh.json_size = 0; e->state = E_UNKNOWN; g_n.keys--; }
    swr_lock_drop(&g_lk);
}
void nxs_counts_get(nxs_counts *c) { swr_lock_take_shared(&g_lk); *c = g_n; swr_lock_drop_shared(&g_lk); }
