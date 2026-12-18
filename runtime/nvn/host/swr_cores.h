/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* A reserved core for the NVN translation thread (steady frames, 2026-12-05). The translation thread is on every frame's
   critical path (the game waits for the last frame's GPU work, which waits for the translation), and on a CPU with two kinds
   of core it ran wherever the scheduler put it: an HX 370 has 4 Zen 5 cores (5.16 GHz, 16 MB L3) and 8 Zen 5c (3.29 GHz,
   8 MB L3). Longshot measured the same thread ~1.7x slower on a core shared with game threads, and 48.7 against 60 FPS on an
   i7-13700K's efficiency core (git.magicbean.dev/MagicBeanDev/Longshot host/hos_thread.c pick_reserved_core, GPL-3: the idea
   only, this code is our own).
   NXRT_RESERVE_CORE: unset or "auto" (the default since the replay A/B of 12-05: Ocarina +1.3 fps with no preload +2.6, the
   translation thread 100% on a Zen 5 core with no moves; MKW 9.35 -> 8.35 ms a frame translating), the last physical core of
   the fastest kind (highest cpuinfo_max_freq), with its SMT siblings, when the fastest kind has at least 4 cores and the process at least 6. Or a list of
   logical CPUs ("3,15"). 0: off (every thread where the scheduler puts it, as before). swr_cores_init() runs on the main thread before any other thread starts: the process's threads then
   leave the reserved CPUs to the translation thread (they inherit the mask), and swr_cores_take() moves the calling thread
   onto them. Logical CPUs 0-63 only. Windows: not yet (both do nothing). */
#ifndef SWR_CORES_H
#define SWR_CORES_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sched.h>
#include <unistd.h>
__attribute__((weak)) uint64_t g_swr_reserved_cpus_ = 0;
static inline uint64_t swr_cores_read_list_(const char *s) {   /* "3,15" or "0-3,12-15" -> mask */
    uint64_t m = 0; while (s && *s) { char *e; long a = strtol(s, &e, 10), b = a; if (e == s) break;
        if (*e == '-') { s = e + 1; b = strtol(s, &e, 10); if (e == s) break; }
        for (long i = a; i <= b && i >= 0 && i < 64; i++) m |= 1ull << i;
        s = *e == ',' ? e + 1 : e; if (*e != ',') break; }
    return m; }
static inline long swr_cores_file_long_(const char *path) { FILE *f = fopen(path, "r"); long v = -1; if (f) { if (fscanf(f, "%ld", &v) != 1) v = -1; fclose(f); } return v; }
static inline uint64_t swr_cores_auto_(uint64_t allowed) {
    long best = -1; int n = (int)sysconf(_SC_NPROCESSORS_CONF); if (n > 64) n = 64; long fmax[64]; char p[128];
    for (int i = 0; i < n; i++) { snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i); fmax[i] = (allowed >> i & 1) ? swr_cores_file_long_(p) : -1; if (fmax[i] > best) best = fmax[i]; }
    if (best <= 0) return 0;
    uint64_t seen = 0, last = 0; int cores = 0;
    for (int i = 0; i < n; i++) {
        if (fmax[i] != best || (seen >> i & 1)) continue;
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", i);
        FILE *f = fopen(p, "r"); char l[64] = ""; if (f) { if (!fgets(l, sizeof l, f)) l[0] = 0; fclose(f); }
        uint64_t sib = swr_cores_read_list_(l); if (!sib) sib = 1ull << i;
        if (sib & ~allowed) continue;   /* a core the process may not use wholly is no candidate */
        seen |= sib; cores++; last = sib; }
    int phys = 0; uint64_t all = 0;   /* every physical core the process may use: on fewer than 6, a core of its own costs the game too much */
    for (int i = 0; i < n; i++) { if (!(allowed >> i & 1) || (all >> i & 1)) continue;
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", i);
        FILE *f = fopen(p, "r"); char l[64] = ""; if (f) { if (!fgets(l, sizeof l, f)) l[0] = 0; fclose(f); }
        uint64_t sib = swr_cores_read_list_(l); all |= sib ? sib : 1ull << i; phys++; }
    return cores >= 4 && phys >= 6 ? last : 0; }
static inline uint64_t swr_cores_init(void) {   /* the reserved CPUs, 0 for none */
    const char *e = getenv("NXRT_RESERVE_CORE"); if (!e || !*e) e = "auto"; if (!strcmp(e, "0")) return 0;
    cpu_set_t cs; CPU_ZERO(&cs); if (sched_getaffinity(0, sizeof cs, &cs)) return 0;
    uint64_t allowed = 0; for (int i = 0; i < 64; i++) if (CPU_ISSET(i, &cs)) allowed |= 1ull << i;
    uint64_t r = !strcmp(e, "auto") ? swr_cores_auto_(allowed) : swr_cores_read_list_(e) & allowed;
    if (!r || !(allowed & ~r)) return 0;
    CPU_ZERO(&cs); for (int i = 0; i < 64; i++) if ((allowed & ~r) >> i & 1) CPU_SET(i, &cs);
    if (sched_setaffinity(0, sizeof cs, &cs)) return 0;
    g_swr_reserved_cpus_ = r; return r; }
static inline int swr_cores_take(void) {   /* 1: the calling thread now runs on the reserved CPUs */
    uint64_t r = g_swr_reserved_cpus_; if (!r) return 0;
    cpu_set_t cs; CPU_ZERO(&cs); for (int i = 0; i < 64; i++) if (r >> i & 1) CPU_SET(i, &cs);
    return !sched_setaffinity(0, sizeof cs, &cs); }
#else
static inline uint64_t swr_cores_init(void) { return 0; }
static inline int swr_cores_take(void) { return 0; }
#endif
#endif
