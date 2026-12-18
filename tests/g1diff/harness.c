/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen.

   g1diff harness (tests/g1diff/g1diff.py writes the rest): every listed function exists twice, A_ (the reference code generator) and B_
   (the one under test). Each runs alone, from the same seeded state, several times: registers, flags, vector and FP state at random,
   guest memory a seeded 4 MiB sandbox of mixed pages (random, zero, small numbers) (cpu.h's MP folds every address into it), and every way out of the function is a stub that
   logs what it sees: calls (direct or dynamic), SVCs, undefined instructions, BRK, system-register side effects. A call stub logs a
   fingerprint of the whole register file (so a register not written back before a call shows) and then scrambles the registers from
   that fingerprint, as a callee may (so a register not reloaded after a call shows). Loops on random data stop at a label budget, through
   the function's normal exit. After both runs everything is compared exactly: CPU state, the stub log, and the whole sandbox.
   Output: one line per function (PASS / DIFF with the first difference), then a summary. Exit 1 when any function differs. */
#include "cpu.h"
#include <stdio.h>
#include <stdlib.h>

unsigned long long h_ticks, h_budget = 20000;
static u8 *g_pristine, *g_mem[2];
static u64 g_log[2], g_logn[2]; static int g_side;
static u64 g_rng;
static int g_trace; static FILE *g_tf[2]; static CPU *g_cur;   /* G1D_TRACE=NAME:SEED: blocks and stub events of one run, both sides */

static u64 mix(u64 x) { x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ull; x ^= x >> 27; x *= 0x94d049bb133111ebull; x ^= x >> 31; return x; }
static u64 rnd(void) { g_rng += 0x9e3779b97f4a7c15ull; return mix(g_rng); }
static u64 fnv(u64 h, const void *p, size_t n) { const u8 *b = p; for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; } return h; }

/* NaN payloads: the vector float templates take whichever NaN the C compiler's operand order gives (x86 keeps the first operand's), not ARM's
   rule, so two correct builds may differ there. Two NaNs count as equal (reported apart as 'NaN payload only'); everything else is exact. */
static int nan32(u32 w) { return (w & 0x7f800000u) == 0x7f800000u && (w & 0x007fffffu); }
static int nan64(u64 w) { return (w & 0x7ff0000000000000ull) == 0x7ff0000000000000ull && (w & 0x000fffffffffffffull); }
static void canon_v(V128 *v) { for (int k = 0; k < 4; k++) if (nan32(v->s[k])) v->s[k] = 0x7fc00000u; }
/* 1 when every differing byte of the two lane sets lies in a 4- or 8-byte window that is a NaN on both sides */
static size_t g_nan_fail;
static int nan_only(const u8 *a, const u8 *b, size_t n, size_t from) {
    for (size_t o = from; o < n; o++) {
        if (a[o] == b[o]) continue;
        size_t end = 0;
        for (int sz = 4; sz <= 8 && !end; sz += 4)
            for (size_t st = o >= (size_t)sz - 1 ? o - (sz - 1) : 0; st <= o && st + sz <= n && !end; st++) {
                u32 a4, b4; u64 a8, b8;
                if (sz == 4) { memcpy(&a4, a + st, 4); memcpy(&b4, b + st, 4); if (nan32(a4) && nan32(b4)) end = st + 4; }
                else { memcpy(&a8, a + st, 8); memcpy(&b8, b + st, 8); if (nan64(a8) && nan64(b8)) end = st + 8; }
            }
        if (!end) { g_nan_fail = o; return 0; }
        o = end - 1;
    }
    return 1;
}
/* the architectural state a function can leave behind (no host pointers) */
static u64 state_hash(const CPU *c) {
    u64 h = 0xcbf29ce484222325ull;
    h = fnv(h, c->x, sizeof c->x); h = fnv(h, &c->pc, 8); h = fnv(h, &c->n, 16);
    for (int i = 0; i < 32; i++) { V128 v = c->v[i]; canon_v(&v); h = fnv(h, &v, 16); }
    h = fnv(h, &c->fpcr, 8); h = fnv(h, &c->tpidr, 16); h = fnv(h, &c->excl_addr, 32);
    return h;
}
static void log_event(CPU *c, u64 kind, u64 a, u64 b) {
    u64 e[4] = {kind, a, b, state_hash(c)};
    if (g_trace) { fprintf(g_tf[g_side], "E %llu %llx %llx state %llx\n", (unsigned long long)kind, (unsigned long long)a, (unsigned long long)b, (unsigned long long)e[3]);
        for (int i = 0; i < 32; i++) fprintf(g_tf[g_side], " x%d=%llx", i, (unsigned long long)c->x[i]); fputc('\n', g_tf[g_side]); }
    g_log[g_side] = fnv(g_log[g_side], e, sizeof e); g_logn[g_side]++;
}
/* what a callee may do: any register, the flags, the low vector registers; seeded by the log so far (the same on both sides only
   if everything before was the same) */
static void scramble(CPU *c, int nx) {
    u64 s = mix(g_log[g_side] ^ 0x5eed);
    for (int i = 0; i < nx; i++) { s = mix(s + i); c->x[i] = s; }
    s = mix(s); c->n = s & 1; c->z = (s >> 1) & 1; c->cf = (s >> 2) & 1; c->vf = (s >> 3) & 1;
    for (int i = 0; i < 8; i++) { s = mix(s + 100 + i); c->v[i].d[0] = s; c->v[i].d[1] = mix(s); }
}
static void h_call_(CPU *c, u64 kind, u64 target) {
    log_event(c, kind, target, 0);
    u64 ret = c->x[30];
    scramble(c, 31);
    /* mostly a normal return (pc = the return address the caller put in x30); now and then not, so the caller's own exit runs */
    c->pc = (mix(g_log[g_side]) & 15) ? ret : ret + 0x40;
}
void h_dyn(CPU *c, u64 t) { h_call_(c, 2, t); }
void h_direct(CPU *c, u64 t, u64 e) { (void)e; h_call_(c, 1, t); }
static void rt_svc(CPU *c, u32 imm) { log_event(c, 3, imm, 0); scramble(c, 8); }
static void rt_undef(CPU *c, u64 pc, u32 w) { log_event(c, 4, pc, w); }
static void rt_brk(CPU *c, u64 pc, u32 imm) { log_event(c, 5, pc, imm); }
static void rt_fpcr(CPU *c) { log_event(c, 6, c->fpcr, 0); }
static u64 g_ticks_now; static u64 rt_ticks(void) { return g_ticks_now += 1234; }
static void rt_sev(void) {}
static void rt_wfe(CPU *c) { log_event(c, 7, 0, 0); }
static void rt_hint(u64 pc) { (void)pc; }
static const RtAPI g_rt = { rt_svc, rt_undef, rt_hint, rt_ticks, rt_brk, rt_fpcr, rt_sev, rt_wfe, 0, 0, 0 };
GuestFn swr_interp_entry;
/* coverage: the distinct block labels a function's runs reached (side A), in a small open-addressing set cleared per function */
#define COV_BITS 16
static u64 g_cov[1 << COV_BITS]; static int g_covn;
int h_label(u64 pc) {
    if (g_trace > 1) { fprintf(g_tf[g_side], "V %llx", (unsigned long long)pc); for (int i = 0; i < 32; i++) fprintf(g_tf[g_side], " %08x%08x%08x%08x", g_cur->v[i].s[3], g_cur->v[i].s[2], g_cur->v[i].s[1], g_cur->v[i].s[0]); fputc('\n', g_tf[g_side]); }
    if (g_trace) fprintf(g_tf[g_side], "L %llx v %llx mem %llx\n", (unsigned long long)pc, (unsigned long long)fnv(0xcbf29ce484222325ull, g_cur->v, sizeof g_cur->v), (unsigned long long)fnv(0xcbf29ce484222325ull, g_mem[g_side], H_MASK + 1));
    if (g_side == 0 && g_covn < (1 << COV_BITS) / 2) {
        u32 i = (u32)(mix(pc) >> (64 - COV_BITS));
        while (g_cov[i] && g_cov[i] != pc) i = (i + 1) & ((1 << COV_BITS) - 1);
        if (!g_cov[i]) { g_cov[i] = pc; g_covn++; }
    }
    return ++h_ticks > h_budget;
}

typedef struct { const char *name; GuestFn a, b; u64 entry; int labels; } TestFn;
extern const TestFn TESTS[]; extern const int NTESTS;

static void init_cpu(CPU *c, u64 seed, int k) {
    memset(c, 0, sizeof *c);
    g_rng = seed;
    for (int i = 0; i < 32; i++) {   /* a mix of small numbers, 32-bit values and full 64-bit ones */
        u64 r = rnd(), sel = rnd() % 8;
        c->x[i] = k == 1 ? (sel < 3 ? 0 : sel < 6 ? r & 7 : r) : k == 2 ? (u32)r : (sel == 0 ? 0 : r);
    }
    c->n = rnd() & 1; c->z = rnd() & 1; c->cf = rnd() & 1; c->vf = rnd() & 1;
    for (int i = 0; i < 32; i++) { c->v[i].d[0] = rnd(); c->v[i].d[1] = rnd(); }
    if (k == 3) for (int i = 0; i < 32; i++) { c->v[i].f[0] = (float)(i - 7) * 0.375f; c->v[i].df[1] = (double)(int)(rnd() % 2001 - 1000) / 7.0; }
    c->fpcr = k == 3 ? (u32)(rnd() & 3) << 22 : 0;   /* rounding mode now and then */
    c->tpidr = rnd(); c->tpidrro = rnd();
    c->rt = &g_rt;
}

int main(int argc, char **argv) {
    int seeds = argc > 1 ? atoi(argv[1]) : 6; int verbose = argc > 2 && atoi(argv[2]);
    size_t MS = H_MASK + 1 + 64;
    g_pristine = malloc(MS); g_mem[0] = malloc(MS); g_mem[1] = malloc(MS);
    if (!g_pristine || !g_mem[0] || !g_mem[1]) { fprintf(stderr, "no memory\n"); return 2; }
    /* pages of three kinds, so branches on 'is it zero', 'is it small' and plain data all get taken */
    g_rng = 0x1234567;
    for (size_t i = 0; i < MS; i += 8) {
        u64 kind = mix(i >> 12) % 4, r = rnd();
        if (kind == 1) r = 0; else if (kind == 2) r &= 0x0000000300000003ull;
        memcpy(g_pristine + i, &r, 8);
    }
    int bad = 0, budget_runs = 0; u64 runs = 0, events = 0, lab_all = 0, lab_hit = 0; int full = 0, nan_fns = 0;
    FILE *cov = fopen("coverage.txt", "w");
    for (int t = 0; t < NTESTS; t++) {
        const TestFn *T = &TESTS[t]; int diff = 0, nan_runs_fn = 0; char why[256] = "";
        const char *tr = getenv("G1D_TRACE"); int trseed = -1;
        if (tr) { const char *cl = strchr(tr, ':'); if (cl && (size_t)(cl - tr) == strlen(T->name) && !strncmp(tr, T->name, cl - tr)) trseed = atoi(cl + 1); else continue; }
        memset(g_cov, 0, sizeof g_cov); g_covn = 0;
        for (int s = 0; s < seeds && !diff; s++) {
            CPU c[2]; u64 budget_hit[2];
            for (int side = 0; side < 2; side++) {
                g_side = side; g_log[side] = 0xcbf29ce484222325ull; g_logn[side] = 0; g_ticks_now = 0;
                memcpy(g_mem[side], g_pristine, MS);
                init_cpu(&c[side], mix((u64)t * 1000003 + s), s % 4); c[side].mem = g_mem[side];
                h_ticks = 0;
                g_trace = s == trseed ? (getenv("G1D_TRACE_V") ? 2 : 1) : 0; if (g_trace && !g_tf[side]) g_tf[side] = fopen(side ? "trace-b.txt" : "trace-a.txt", "w");
                g_cur = &c[side]; (side ? T->b : T->a)(&c[side], T->entry);
                if (g_trace) fflush(g_tf[side]);
                budget_hit[side] = h_ticks > h_budget;
            }
            runs++; events += g_logn[0]; budget_runs += budget_hit[0] != 0;
            /* first difference, in a fixed order */
            for (int i = 0; i < 32 && !diff; i++) if (c[0].x[i] != c[1].x[i]) { diff = 1; snprintf(why, sizeof why, "x%d %llx vs %llx", i, (unsigned long long)c[0].x[i], (unsigned long long)c[1].x[i]); }
            if (!diff && c[0].pc != c[1].pc) { diff = 1; snprintf(why, sizeof why, "pc %llx vs %llx", (unsigned long long)c[0].pc, (unsigned long long)c[1].pc); }
            if (!diff && (c[0].n != c[1].n || c[0].z != c[1].z || c[0].cf != c[1].cf || c[0].vf != c[1].vf)) { diff = 1; snprintf(why, sizeof why, "flags %u%u%u%u vs %u%u%u%u", c[0].n, c[0].z, c[0].cf, c[0].vf, c[1].n, c[1].z, c[1].cf, c[1].vf); }
            for (int i = 0; i < 32 && !diff; i++) if (memcmp(&c[0].v[i], &c[1].v[i], 16)) {
                if (nan_only(c[0].v[i].b, c[1].v[i].b, 16, 0)) { nan_runs_fn = 1; continue; }
                int k = 0; while (c[0].v[i].s[k] == c[1].v[i].s[k]) k++;
                diff = 1; snprintf(why, sizeof why, "v%d word %d %08x vs %08x", i, k, c[0].v[i].s[k], c[1].v[i].s[k]); }
            if (!diff && (c[0].fpcr != c[1].fpcr || c[0].fpsr != c[1].fpsr)) { diff = 1; snprintf(why, sizeof why, "fpcr/fpsr %x/%x vs %x/%x", c[0].fpcr, c[0].fpsr, c[1].fpcr, c[1].fpsr); }
            if (!diff && (c[0].tpidr != c[1].tpidr || c[0].excl_addr != c[1].excl_addr || c[0].excl_val != c[1].excl_val || c[0].excl_val2 != c[1].excl_val2 || c[0].excl_size != c[1].excl_size || c[0].excl_on != c[1].excl_on)) { diff = 1; snprintf(why, sizeof why, "tpidr / exclusive monitor"); }
            if (!diff && (g_logn[0] != g_logn[1] || g_log[0] != g_log[1])) { diff = 1; snprintf(why, sizeof why, "calls/SVCs seen differently (%llu vs %llu events, or what they saw)", (unsigned long long)g_logn[0], (unsigned long long)g_logn[1]); }
            if (!diff && memcmp(g_mem[0], g_mem[1], MS)) {
                size_t o = 0; while (g_mem[0][o] == g_mem[1][o]) o++;
                if (nan_only(g_mem[0], g_mem[1], MS, o)) { nan_runs_fn = 1; goto mem_ok; }
                o = g_nan_fail;
                u32 wa, wb_; size_t o4 = o & ~(size_t)3; memcpy(&wa, g_mem[0] + o4, 4); memcpy(&wb_, g_mem[1] + o4, 4);
                diff = 1; snprintf(why, sizeof why, "memory at sandbox offset %zx (word %08x vs %08x)", o, wa, wb_);
            }
            mem_ok:
            if (diff) snprintf(why + strlen(why), sizeof why - strlen(why), " (seed %d)", s);
        }
        lab_all += T->labels; lab_hit += g_covn < T->labels ? g_covn : T->labels; full += g_covn >= T->labels;
        if (cov) { fprintf(cov, "%s %d %d", T->name, g_covn, T->labels);
            for (int i = 0; i < (1 << COV_BITS); i++) if (g_cov[i]) fprintf(cov, " %llx", (unsigned long long)g_cov[i]);
            fputc('\n', cov); }
        if (!diff && nan_runs_fn) { nan_fns++; if (verbose) printf("NAN %s\n", T->name); }
        if (diff) { bad++; printf("DIFF %s: %s\n", T->name, why); }
        else if (verbose) printf("PASS %s\n", T->name);
    }
    if (cov) fclose(cov);
    printf("coverage: %.1f%% of block labels reached (%d of %d functions fully)\n", 100.0 * lab_hit / (lab_all ? lab_all : 1), full, NTESTS);
    printf("%d functions, %llu runs each side (%d stopped by the loop budget), %llu calls/SVCs logged: %d differ (and %d differ only in NaN payloads)\n", NTESTS, (unsigned long long)runs, budget_runs, (unsigned long long)events, bad, nan_fns);
    return bad ? 1 : 0;
}
