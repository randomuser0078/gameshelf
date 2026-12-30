// The control channel and the RenderDoc link (vk_flight.h). One command per connection on \\.\pipe\swr_ctl_<process ID>; tools/plza_probe.py (action ctl) is the client.
#include "vk_flight.h"
#include "guest_addr.h"   // a1: nxrt_g2h / nxrt_h2g
#include "vk_mem.h"
#include "vk_replay.h"
#include "vk_shot.h"
#include "vk_submit.h"
#include <stdbool.h>
#include <stdatomic.h>
#include <stdarg.h>
#include "third_party/renderdoc/renderdoc_app.h"
#include <ctype.h>
#ifdef _WIN32
#include <process.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern volatile int g_quit;
extern volatile int g_flight_req;
void dm_guest_write_prepare(void *addr, size_t len);

// ---------- Switches ----------
typedef struct { char name[32]; int v; } sw_t;
// Up to SWT_MAX switches by name, plus a cache keyed by the caller's name pointer (callers pass string literals): vkc_int is asked tens of thousands of times a
// frame from the replay's hot paths, and the name search with strcmp over the table took ~15% of the replay thread in Hyrule Field (2026-11-24); with the
// table full (it held 64), every lookup of a name not in it also took the exclusive lock and a getenv
enum { SWT_MAX = 512, SWC_N = 1024 };   // SWT_MAX, not SW_MAX: that is a ShowWindow constant in the Windows headers (a24)
static sw_t g_sw[SWT_MAX]; static volatile LONG g_nsw; static swr_lock g_swl = SWR_LOCK_INIT;
static struct { const char *_Atomic key; sw_t *_Atomic s; } g_swc[SWC_N];
static sw_t *sw_find(const char *name) { for (LONG i = 0; i < g_nsw; i++) if (!strcmp(g_sw[i].name, name)) return &g_sw[i]; return NULL; }
static inline unsigned swc_slot(const char *name) { uintptr_t x = (uintptr_t)name; return (unsigned)((x >> 3) ^ (x >> 13)) & (SWC_N - 1); }
static sw_t *sw_get(const char *name, int def) {
    unsigned h = swc_slot(name);
    if (atomic_load_explicit(&g_swc[h].key, memory_order_acquire) == name) {   // key, pointer, key again: a slot being taken over by another name reads as a miss
        sw_t *c = atomic_load_explicit(&g_swc[h].s, memory_order_acquire);
        if (atomic_load_explicit(&g_swc[h].key, memory_order_acquire) == name) return c; }
    sw_t *s = sw_find(name);
    if (!s) {
        swr_lock_take(&g_swl);
        s = sw_find(name);
        if (!s && g_nsw < SWT_MAX) { char e[64] = "NXRT_VK_"; size_t n = strlen(e); for (const char *p = name; *p && n < 62; p++) e[n++] = (char)toupper((unsigned char)*p); e[n] = 0;
            const char *v = getenv(e); sw_t *x = &g_sw[g_nsw]; snprintf(x->name, sizeof x->name, "%s", name); x->v = v ? atoi(v) : def; s = x; swr_atomic_inc(&g_nsw); }
        swr_lock_drop(&g_swl);
        if (!s) { static int said; if (!said++) VKRED("switches: more than %d; '%s' keeps its default", SWT_MAX, name); return NULL; }
    }
    atomic_store_explicit(&g_swc[h].key, NULL, memory_order_release); atomic_store_explicit(&g_swc[h].s, s, memory_order_release); atomic_store_explicit(&g_swc[h].key, name, memory_order_release);
    return s;
}
int vkc_int(const char *name, int def) { sw_t *s = sw_get(name, def); return s ? s->v : def; }
const volatile int *vkc_ptr(const char *name, int def) { static int fallback[64]; static LONG nf;   // the table full: a fixed value
    sw_t *s = sw_get(name, def); if (s) return (const volatile int *)&s->v;
    LONG i = swr_atomic_inc(&nf) - 1; if (i >= 64) i = 63; fallback[i] = def; return &fallback[i]; }
static void sw_set(const char *name, int v) {   // name from a command buffer, not a literal: past the pointer cache (sw_get)
    sw_t *s = sw_find(name);
    if (!s) { swr_lock_take(&g_swl); s = sw_find(name);
        if (!s && g_nsw < SWT_MAX) { sw_t *x = &g_sw[g_nsw]; snprintf(x->name, sizeof x->name, "%s", name); x->v = v; s = x; swr_atomic_inc(&g_nsw); }
        swr_lock_drop(&g_swl); }
    if (s) s->v = v; }

// ---------- Hidden shaders ----------
static uint64_t g_hide[64]; static volatile LONG g_nhide;
int vkc_any_hidden(void) { return g_nhide != 0; }
static void hide_add(uint64_t k);
// NXRT_VK_HIDE=KEY,KEY: hidden from the first frame, for tests that need many runs (gamectl hide does the same in a running game)
static void hide_env(void) { static int done; if (done) return; done = 1; const char *e = getenv("NXRT_VK_HIDE"); if (!e) return; char b[1024]; snprintf(b, sizeof b, "%s", e); for (char *t = strtok(b, ","); t; t = strtok(NULL, ",")) hide_add(vkf_key(t)); }
int vkc_hidden(uint64_t key) { hide_env(); if (!g_nhide || !key) return 0; for (LONG i = 0; i < g_nhide; i++) if (g_hide[i] == key) return 1; return 0; }
static void hide_add(uint64_t k) { if (!vkc_hidden(k) && g_nhide < 64) { g_hide[g_nhide] = k; swr_atomic_inc(&g_nhide); } }
static void hide_del(uint64_t k) { for (LONG i = 0; i < g_nhide; i++) if (g_hide[i] == k) { g_hide[i] = g_hide[g_nhide - 1]; swr_atomic_dec(&g_nhide); return; } }

// ---------- Pause and step ----------
static volatile LONG g_paused, g_step; static volatile uint64_t g_frame_now, g_held_at;
void vkc_gate(uint64_t frame) {
    g_frame_now = frame;
    if (g_flight_req) { g_flight_req = 0; vkf_trigger(""); }
    if (!g_paused) return;
    if (g_step > 0) { swr_atomic_dec(&g_step); if (g_step > 0) return; }
    vks_flush(); g_held_at = frame;
    while (g_paused && !g_step && !g_quit) swr_sleep_ms(2);
    g_held_at = 0;
}

// ---------- RenderDoc ----------
static RENDERDOC_API_1_4_0 *g_rd;
// The in-application API, found in the loaded library. Linux: SWR_RDOC=1 sets ENABLE_VULKAN_RENDERDOC_CAPTURE=1, so RenderDoc's implicit Vulkan layer
// (/etc/vulkan/implicit_layer.d/renderdoc_capture.json) maps librenderdoc.so at vkCreateInstance; an LD_PRELOAD does not reach the game through
// run-game (systemd-run is preloaded first and RenderDoc clears LD_PRELOAD there), so the API is looked up again when a capture is asked for
static int rd_api(int loud) {
    if (g_rd) return 1;
#ifdef __linux__
    swr_lib m = swr_lib_loaded("librenderdoc.so");
    pRENDERDOC_GetAPI get = (pRENDERDOC_GetAPI)swr_lib_sym(m, "RENDERDOC_GetAPI");
    if (!get) get = (pRENDERDOC_GetAPI)swr_lib_sym(swr_lib_self(), "RENDERDOC_GetAPI");   // the global scope (RenderDoc hooks dlopen)
#else
    HMODULE m = GetModuleHandleA("renderdoc.dll");
    if (!m) m = LoadLibraryA("C:\\Program Files\\RenderDoc\\renderdoc.dll");
    pRENDERDOC_GetAPI get = m ? (pRENDERDOC_GetAPI)(void *)GetProcAddress(m, "RENDERDOC_GetAPI") : NULL;
#endif
    if (!get || !get(eRENDERDOC_API_Version_1_4_0, (void **)&g_rd)) { if (loud) VKRED("SWR_RDOC: RenderDoc's API was not found (is its Vulkan layer installed?)"); g_rd = NULL; return 0; }
    { const char *p = getenv("SWR_RDOC_PATH"); g_rd->SetCaptureFilePathTemplate(p && *p ? p : "rdoc/capture"); }   // was rdoc/mkw for every game
    g_rd->MaskOverlayBits(0, 0);
    VKLOG("RenderDoc in-application API on");
    return 1;
}
void vkc_rdoc_load(void) {
    if (!getenv("SWR_RDOC")) return;
    swr_setenv("ENABLE_VULKAN_RENDERDOC_CAPTURE", "1");
#ifdef __linux__
    rd_api(0);   // already there only when preloaded directly; else found at the first capture
#else
    rd_api(1);
#endif
}

// ---------- The pipe ----------
static int replyf(char *o, size_t cap, size_t *n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int k = vsnprintf(o + *n, cap - *n, fmt, ap); va_end(ap);
    if (k > 0) *n += (size_t)k < cap - *n ? (size_t)k : cap - *n - 1;
    return k;
}
#define R(...) replyf(o, cap, &n, __VA_ARGS__)
static void command(char *line, char *o, size_t cap) {
    size_t n = 0; o[0] = 0;
    char *av[8]; int ac = 0;
    for (char *t = strtok(line, " \t\r\n"); t && ac < 8; t = strtok(NULL, " \t\r\n")) av[ac++] = t;
    if (!ac) { R("no command\n"); return; }
    const char *c = av[0];
    if (!strcmp(c, "status")) {
        uint64_t ser; const char *last = vkf_last(&ser);
        R("frame %llu\npaused %ld\nheld_at %llu\nsteps_left %ld\ngpu_assigned %llu\ngpu_submitted %llu\nflights %llu\nlast_flight %s\nhidden %ld\nrenderdoc %d\n", (unsigned long long)g_frame_now, g_paused, (unsigned long long)g_held_at, g_step,
          (unsigned long long)atomic_load(&g_vk.tl_assigned), (unsigned long long)atomic_load(&g_vk.tl_submitted), (unsigned long long)ser, last, g_nhide, g_rd != NULL);
    }
    else if (!strcmp(c, "flight")) {
        uint64_t s0; vkf_last(&s0); vkf_trigger(ac > 1 ? av[1] : "");
        for (int i = 0; i < 6000; i++) { uint64_t s; const char *last = vkf_last(&s); if (s != s0) { R("%s\n", last); return; } swr_sleep_ms(10); }
        R("timed out\n");
    }
    else if (!strcmp(c, "flashes")) { static char list[8192]; long k = ac > 1 ? atol(av[1]) : 60; int mb = ac > 2 ? atoi(av[2]) : 60; int m = vkf_flashes(k, list, sizeof list, mb); R("%d in the last %ld frames: %s\n", m, k, list); }
    else if (!strcmp(c, "pause")) { g_paused = 1; g_step = 0; for (int i = 0; i < 1500 && !g_held_at; i++) swr_sleep_ms(10); R("paused at frame %llu\n", (unsigned long long)g_held_at); }
    else if (!strcmp(c, "resume")) { g_step = 0; g_paused = 0; R("running\n"); }
    else if (!strcmp(c, "step")) {
        long k = ac > 1 ? atol(av[1]) : 1; if (k < 1) k = 1;
        if (!g_paused) { g_paused = 1; for (int i = 0; i < 1500 && !g_held_at; i++) swr_sleep_ms(10); }
        uint64_t f0 = g_held_at; g_step = k;
        for (int i = 0; i < 3000 && (g_held_at == 0 || g_held_at == f0); i++) swr_sleep_ms(10);
        R("paused at frame %llu\n", (unsigned long long)g_held_at);
    }
    else if (!strcmp(c, "hide") && ac > 1) { for (int i = 1; i < ac; i++) hide_add(vkf_key(av[i])); R("%ld hidden\n", g_nhide); }
    else if (!strcmp(c, "show") && ac > 1) { for (int i = 1; i < ac; i++) hide_del(vkf_key(av[i])); R("%ld hidden\n", g_nhide); }
    else if (!strcmp(c, "showall")) { g_nhide = 0; R("0 hidden\n"); }
    else if (!strcmp(c, "hidden")) { for (LONG i = 0; i < g_nhide; i++) R("%016llx\n", (unsigned long long)g_hide[i]); }
    else if (!strcmp(c, "set") && ac > 2) { sw_set(av[1], atoi(av[2])); { sw_t *q = sw_find(av[1]); R("%s = %d\n", av[1], q ? q->v : 0); } }
    else if (!strcmp(c, "get") && ac > 1) { sw_t *s = sw_find(av[1]); if (s) R("%s = %d\n", s->name, s->v); else R("%s has not been used yet\n", av[1]); }
    else if (!strcmp(c, "patch")) {   /* game code patch sets (runtime/patches.c): patch [<set> 0|1] */
        extern int patch_set(const char *, int); extern int patch_list(char *, int); static char list[4096];
        if (ac > 2 && patch_set(av[1], atoi(av[2])) < 0) R("no patch set %s\n", av[1]);
        patch_list(list, sizeof list); R("%s", list);
    }
    else if (!strcmp(c, "cheat")) {   /* runtime/cheats.c: cheat [<id> <n>] */
        extern int cheats_ctl(int, char **, char *, int) __attribute__((weak)); static char list[8192];
        if (cheats_ctl) { cheats_ctl(ac, av, list, sizeof list); R("%s", list); } else R("no cheats in this build\n");
    }
    else if (!strcmp(c, "scale")) {   /* 3D render scale (runtime/patches.c hook render_scale): scale <0.25..1.0> */
        extern int patch_render_scale(double);
        if (ac > 1 && patch_render_scale(atof(av[1])) == 0) R("render scale %s\n", av[1]); else R("scale <0.25..1.0>\n");
    }
    else if (!strcmp(c, "switches")) { for (LONG i = 0; i < g_nsw; i++) R("%s = %d\n", g_sw[i].name, g_sw[i].v); }
    else if (!strcmp(c, "shot")) { vks_shot_request(ac > 1 ? av[1] : ""); R("the next present\n"); }
    else if (!strcmp(c, "gputime")) { vkr_gputime_next(); R("in the log\n"); }
    else if (!strcmp(c, "passdump")) { vkr_passdump_next(ac > 1 ? atol(av[1]) : 1); R("in the log\n"); }
    else if (!strcmp(c, "rawdump") && ac > 2) { uint64_t ser[6]; int k = 0; for (int i = 2; i < ac && k < 6; i++) ser[k++] = strtoull(av[i], NULL, 0); vkr_rawdump(ser, k, atol(av[1])); R("%d images for %s frames\n", k, av[1]); }
    else if (!strcmp(c, "passview")) {
        uint64_t s0; vkf_last(&s0); vkv_request(ac > 1 ? atol(av[1]) : 16);
        for (int i = 0; i < 12000; i++) { uint64_t s; const char *last = vkf_last(&s); if (s != s0) { R("%s\n", last); return; } swr_sleep_ms(10); }
        R("timed out\n");
    }
    else if (!strcmp(c, "watch") && ac > 2) {
        uint64_t k[6], s0; int m = 0; for (int i = 2; i < ac && m < 6; i++) k[m++] = vkf_key(av[i]); vkf_last(&s0); vkw_request(atol(av[1]), k, m);
        for (int i = 0; i < 12000; i++) { uint64_t s; const char *last = vkf_last(&s); if (s != s0) { R("%s\n", last); return; } swr_sleep_ms(10); }
        R("timed out\n");
    }
    else if (!strcmp(c, "drawstats")) {
        uint64_t s0; vkf_last(&s0); vkq_request(ac > 1 ? atol(av[1]) : 16);
        for (int i = 0; i < 12000; i++) { uint64_t s; const char *last = vkf_last(&s); if (s != s0) { R("%s\n", last); return; } swr_sleep_ms(10); }
        R("timed out\n");
    }
    else if (!strcmp(c, "texdump")) { vkr_texdump_next(); R("beside the log\n"); }
    else if (!strcmp(c, "poke") && ac > 2) {   // guest memory: poke <addr> <word> [<word>...], 32-bit words (hex 0x..., or a float written as f:<value>)
        uint64_t a = strtoull(av[1], NULL, 0); int k = 0;
        for (int i = 2; i < ac; i++, k++) { uint32_t v; uint64_t at = a + 4 * (uint64_t)k;
            if (!strncmp(av[i], "f:", 2)) { float f = strtof(av[i] + 2, NULL); memcpy(&v, &f, 4); } else v = (uint32_t)strtoul(av[i], NULL, 0);
            if (!swr_mem_readable(nxrt_g2h(at))) { R("not writable at %#llx\n", (unsigned long long)at); break; }
            dm_guest_write_prepare((void *)(uintptr_t)at, 4); memcpy(nxrt_g2h(at), &v, 4); }
        R("%d words written at %#llx\n", k, (unsigned long long)a);
    }
    else if (!strcmp(c, "pool") && ac > 1) { extern int vkm_pool_describe(uint64_t, char *, int); for (int i = 1; i < ac; i++) { char b[2400]; vkm_pool_describe(strtoull(av[i], NULL, 0), b, sizeof b); R("%s", b); } }
    else if (!strcmp(c, "peek") && ac > 1) {   // guest memory, 32-bit words
        uint64_t a = strtoull(av[1], NULL, 0); int k = ac > 2 ? atoi(av[2]) : 16; if (k > 4096) k = 4096;
        for (int i = 0; i < k; i++) { uint32_t v; if (!swr_mem_readable(nxrt_g2h(a + 4 * (uint64_t)i))) { R("\nnot readable at %#llx\n", (unsigned long long)(a + 4 * (uint64_t)i)); break; }
            memcpy(&v, nxrt_g2h(a + 4 * (uint64_t)i), 4); if (!(i & 7)) R("%s%#llx:", i ? "\n" : "", (unsigned long long)(a + 4 * (uint64_t)i)); R(" %08x", v); }
        R("\n");
    }
    else if (!strcmp(c, "wpage") && ac > 1) { extern void plat_watch_page_arm(unsigned long long); plat_watch_page_arm(strtoull(av[1], NULL, 16)); R("armed (Linux: wdump lists the writing sites)\n"); }
#ifdef __linux__
    else if (!strcmp(c, "wdump")) { extern int plat_watch_dump(char *, int); static char b[60000]; plat_watch_dump(b, sizeof b); R("%s", b); }   // the write watch's writing sites (nvn_host.c)
#endif
    else if (!strcmp(c, "wtrace") && ac > 2) { extern void plat_watch_range(unsigned long long, unsigned long long, int); plat_watch_range(strtoull(av[1], NULL, 16), strtoull(av[2], NULL, 16), ac > 3 && !strcmp(av[3], "huge")); R("armed\n"); }
    else if (!strcmp(c, "bp") && ac > 1) { extern void plat_bp(unsigned long long, long), plat_bp_min(unsigned long long); plat_bp_min(ac > 3 ? strtoull(av[3], NULL, 0) : 0); plat_bp(strtoull(av[1], NULL, 16), ac > 2 ? atol(av[2]) : 400); R("armed\n"); }
    else if (!strcmp(c, "rdoc")) {
        if (!g_rd && (!getenv("SWR_RDOC") || !rd_api(1))) { R(getenv("SWR_RDOC") ? "RenderDoc's API was not found\n" : "not started with SWR_RDOC=1\n"); return; }
        // rdoc [N]: N consecutive frames (TriggerMultiFrameCapture), one capture file each; the reply lists them
        uint32_t want = ac > 1 ? (uint32_t)atoi(av[1]) : 1; if (want < 1) want = 1; if (want > 8) want = 8;
        uint32_t n0 = g_rd->GetNumCaptures(); if (want > 1) g_rd->TriggerMultiFrameCapture(want); else g_rd->TriggerCapture();
        for (int i = 0; i < 12000 && g_rd->GetNumCaptures() < n0 + want; i++) swr_sleep_ms(10);
        uint32_t got = g_rd->GetNumCaptures() - n0;
        if (!got) R("no capture came\n");
        for (uint32_t k = 0; k < got; k++) { char path[1024] = ""; uint32_t len = sizeof path; uint64_t ts; if (g_rd->GetCapture(n0 + k, path, &len, &ts)) R("%s\n", path); }
    }
    else if (!strcmp(c, "inpool") && ac > 1) {   // is guest memory [ADDR, ADDR+LEN) in an NVN memory pool the GPU sees (hex)
        uint64_t a = strtoull(av[1], NULL, 16), len = ac > 2 ? strtoull(av[2], NULL, 16) : 4; VkBuffer pb; VkDeviceSize po;   // not o / n: R uses them
        int in1 = vkm_addr(a, 1, &pb, &po), inn = vkm_addr(a, len, &pb, &po);
        R("%#llx+%#llx: %s\n", (unsigned long long)a, (unsigned long long)len, inn ?"in a memory pool" : in1 ? "starts in a memory pool, does not fit in it" : "in no memory pool (CPU memory only)");
    }
    else if (!strcmp(c, "texat") && ac > 1) {   // the textures whose storage covers a guest address (hex)
        int vkt_list_at(uint64_t addr, char *out, int cap); static char buf[16384];
        vkt_list_at(strtoull(av[1], NULL, 16), buf, (int)sizeof buf); R("%s", buf);
    }
    else if (!strcmp(c, "report")) { extern void swr_report_request(const char *); char why[200] = "swrctl report"; if (ac > 1) { size_t n = 0; why[0] = 0; for (int i = 1; i < ac && n < sizeof why - 2; i++) n += (size_t)snprintf(why + n, sizeof why - n, "%s%s", i > 1 ? " " : "", av[i]); } swr_report_request(why); R("a report is being written (the log names its folder)\n"); }
    else if (!strcmp(c, "quit")) { g_quit = 1; R("quitting\n"); }
    else R("unknown command: %s\n", c);
}
#ifdef _WIN32
static unsigned long ctl_pid(void) { return GetCurrentProcessId(); }
#else
#include <unistd.h>
static unsigned long ctl_pid(void) { return (unsigned long)getpid(); }   // host/linux/windows.h has no GetCurrentProcessId
#endif
#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
// Linux: the same channel on a Unix socket, $XDG_RUNTIME_DIR/swr_ctl_<pid> (else /tmp), owner-only. One command per connection:
//   printf 'peek 0x22fc1e000 8\n' | socat - UNIX-CONNECT:$XDG_RUNTIME_DIR/swr_ctl_<pid>
static unsigned __stdcall ctl_main_unix(void) {
    static char in[4096], out[256 * 1024];
    struct sockaddr_un sa = {.sun_family = AF_UNIX}; const char *rd = getenv("XDG_RUNTIME_DIR");
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s/swr_ctl_%lu", rd && *rd ? rd : "/tmp", ctl_pid());
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); if (s < 0) { VKLOG("control socket: none (%s)", sa.sun_path); return 0; }
    unlink(sa.sun_path); mode_t um = umask(077);
    int ok = !bind(s, (struct sockaddr *)&sa, sizeof sa) && !listen(s, 4); umask(um);
    if (!ok) { VKLOG("control socket: %s not available", sa.sun_path); close(s); return 0; }
    VKLOG("control socket: %s", sa.sun_path);
    for (;;) {
        int c = accept(s, NULL, NULL); if (c < 0) continue;
        size_t n = 0; ssize_t got;
        while (n < sizeof in - 1 && (got = read(c, in + n, sizeof in - 1 - n)) > 0) { n += (size_t)got; if (memchr(in, '\n', n)) break; }
        in[n] = 0; out[0] = 0;
        command(in, out, sizeof out);
        for (size_t o = 0, len = strlen(out); o < len; ) { ssize_t w = send(c, out + o, len - o, MSG_NOSIGNAL); /* no SIGPIPE: a client that hangs up early (a killed swrctl) killed the game */ if (w <= 0) break; o += (size_t)w; }
        close(c);
    }
}
#endif
static unsigned __stdcall ctl_main(void *arg) {
    (void)arg;
#ifndef _WIN32
    return ctl_main_unix();
#else
    static char in[4096], out[256 * 1024];
    for (;;) {
        // This game's own pipe, \\.\pipe\swr_ctl_<pid>. The one shared name went to whichever game started first, so with two games running a command meant for
        // one reached the other (a texdump asked of Ocarina of Time was taken by a Mario Kart 8 Deluxe). tools/plza_probe.py names its game's process.
        static char name[64]; if (!name[0]) snprintf(name, sizeof name, "\\\\.\\pipe\\swr_ctl_%lu", (unsigned long)ctl_pid());
        HANDLE p = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, sizeof out, sizeof in, 0, NULL);
        if (p == INVALID_HANDLE_VALUE) { VKLOG("control pipe: %s not available", name); return 0; }
        if (ConnectNamedPipe(p, NULL) || GetLastError() == ERROR_PIPE_CONNECTED) {
            DWORD got = 0, k; size_t n = 0;
            while (n < sizeof in - 1 && ReadFile(p, in + n, (DWORD)(sizeof in - 1 - n), &got, NULL) && got) { n += got; if (memchr(in, '\n', n)) break; }
            in[n] = 0;
            command(in, out, sizeof out);
            WriteFile(p, out, (DWORD)strlen(out), &k, NULL);
            FlushFileBuffers(p); DisconnectNamedPipe(p);
        }
        CloseHandle(p);
    }
#endif
}
void vkc_start(void) {
    static int on; if (on) return; on = 1;
    swr_thread *t = swr_thread_start(ctl_main, NULL, 0);
    if (t) swr_thread_close(t);
}
