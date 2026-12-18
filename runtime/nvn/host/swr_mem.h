/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Address space for the NVN layer, native on each platform (c3 slice 3c, 2026-12-05): reserve, commit, protect, release, and "what is at this
   address". Linux answers the same way the stand-in windows.h did (a mapping is "committed" when readable; protections none / read / read+write),
   but asks the kernel about the one address (PROCMAP_QUERY, Linux 6.11+) in place of reading and parsing all of /proc/self/maps on each call:
   the pool sync asks for every run of pages it has not seen committed yet, and the game's address space holds thousands of mappings (the dirty
   tracker's protections split them). Also async-signal-safe now (the dirty tracker's fault path asks; the parse used stdio).
   SWR_MEM_QUERY=0, or a kernel without the query: the /proc/self/maps parse, as before. Included by swr_sync.h. */
#ifndef SWR_MEM_H
#define SWR_MEM_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
enum { SWR_MEM_FREE, SWR_MEM_RESERVED, SWR_MEM_COMMITTED };
enum { SWR_PROT_NONE, SWR_PROT_READ, SWR_PROT_RW };
/* base: the page holding the address; end: the end of the region it is in (base..end has the same state and protection) */
typedef struct { uintptr_t base, end; int state, prot; } swr_mem_info;

#ifdef _WIN32
static inline DWORD swr_page_prot_(int p) { return p == SWR_PROT_RW ? PAGE_READWRITE : p == SWR_PROT_READ ? PAGE_READONLY : PAGE_NOACCESS; }
/* address space only (no memory behind it); NULL on failure */
static inline void *swr_mem_reserve(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE, PAGE_NOACCESS); }
/* address space with memory, read+write */
static inline void *swr_mem_alloc(size_t n) { return VirtualAlloc(NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE); }
/* a reservation (or allocation) made above, all of it; n is its size */
static inline int swr_mem_release(void *a, size_t n) { (void)n; return VirtualFree(a, 0, MEM_RELEASE) != 0; }
static inline int swr_mem_protect(void *a, size_t n, int prot) { DWORD old; return VirtualProtect(a, n, swr_page_prot_(prot), &old) != 0; }
static inline unsigned long swr_mem_error(void) { return (unsigned long)GetLastError(); }
static inline int swr_mem_query(const void *a, swr_mem_info *m) {
    MEMORY_BASIC_INFORMATION mi; memset(m, 0, sizeof *m); if (!VirtualQuery(a, &mi, sizeof mi)) return 0;
    m->base = (uintptr_t)mi.BaseAddress; m->end = m->base + mi.RegionSize;
    m->state = mi.State == MEM_COMMIT ? SWR_MEM_COMMITTED : mi.State == MEM_RESERVE ? SWR_MEM_RESERVED : SWR_MEM_FREE;
    m->prot = m->state != SWR_MEM_COMMITTED || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ? SWR_PROT_NONE :
              (mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) ? SWR_PROT_RW : SWR_PROT_READ;
    return 1; }
#else
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <linux/fs.h>
static inline int swr_mmap_prot_(int p) { return p == SWR_PROT_RW ? PROT_READ | PROT_WRITE : p == SWR_PROT_READ ? PROT_READ : PROT_NONE; }
static inline void *swr_mem_reserve(size_t n) { void *p = mmap(NULL, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? NULL : p; }
static inline void *swr_mem_alloc(size_t n) { void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); return p == MAP_FAILED ? NULL : p; }
static inline int swr_mem_release(void *a, size_t n) { return n && !munmap(a, n); }
/* a and n need not be page aligned: the pages they touch (as the stand-in's VirtualProtect) */
static inline int swr_mem_protect(void *a, size_t n, int prot) {
    uintptr_t x = (uintptr_t)a, lo = x & ~(uintptr_t)4095; return !mprotect((void *)lo, n + (x - lo), swr_mmap_prot_(prot)); }
static inline unsigned long swr_mem_error(void) { return (unsigned long)errno; }
static inline void swr_mem_fill_(swr_mem_info *m, uintptr_t x, uintptr_t hi, int rd, int wr) {
    m->base = x & ~(uintptr_t)4095; m->end = hi; m->state = rd ? SWR_MEM_COMMITTED : SWR_MEM_RESERVED; m->prot = wr ? SWR_PROT_RW : rd ? SWR_PROT_READ : SWR_PROT_NONE; }
static inline int swr_mem_query_maps_(uintptr_t x, swr_mem_info *m) {   /* the /proc/self/maps parse (the stand-in's VirtualQuery) */
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return 0; char l[512]; uintptr_t lo, hi; char pr[8]; int r = 0;
    while (fgets(l, sizeof l, f)) if (sscanf(l, "%lx-%lx %7s", &lo, &hi, pr) == 3 && x >= lo && x < hi) { swr_mem_fill_(m, x, hi, pr[0] == 'r', pr[1] == 'w'); r = 1; break; }
    fclose(f);
    if (!r) { m->base = x & ~(uintptr_t)4095; m->end = m->base + 4096; m->state = SWR_MEM_FREE; m->prot = SWR_PROT_NONE; }
    return 1; }
#ifdef PROCMAP_QUERY
__attribute__((weak)) int g_swr_maps_fd_ = -2;   /* one for the program; -2 not opened yet, -1 the query is not there: parse */
static inline int swr_mem_query_fd_(void) {
    int fd = __atomic_load_n(&g_swr_maps_fd_, __ATOMIC_ACQUIRE); if (fd != -2) return fd;
    const char *e = getenv("SWR_MEM_QUERY"); int nfd = e && *e == '0' ? -1 : open("/proc/self/maps", O_RDONLY | O_CLOEXEC); if (nfd < 0) nfd = -1;
    int want = -2; if (!__atomic_compare_exchange_n(&g_swr_maps_fd_, &want, nfd, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) { if (nfd >= 0) close(nfd); return want; }
    return nfd; }
#endif
static inline int swr_mem_query(const void *a, swr_mem_info *m) {
    uintptr_t x = (uintptr_t)a; memset(m, 0, sizeof *m);
#ifdef PROCMAP_QUERY
    int fd = swr_mem_query_fd_();
    if (fd >= 0) {
        struct procmap_query q; memset(&q, 0, sizeof q); q.size = sizeof q; q.query_addr = x;
        if (!ioctl(fd, PROCMAP_QUERY, &q)) { swr_mem_fill_(m, x, (uintptr_t)q.vma_end, !!(q.vma_flags & PROCMAP_QUERY_VMA_READABLE), !!(q.vma_flags & PROCMAP_QUERY_VMA_WRITABLE)); return 1; }
        if (errno == ENOENT) { m->base = x & ~(uintptr_t)4095; m->end = m->base + 4096; m->state = SWR_MEM_FREE; m->prot = SWR_PROT_NONE; return 1; }
        /* any other answer (an older kernel: ENOTTY): the parse from now on; the fd stays open (another thread may be using it) */
        __atomic_store_n(&g_swr_maps_fd_, -1, __ATOMIC_RELEASE);
    }
#endif
    return swr_mem_query_maps_(x, m); }
#endif
/* 1 when a can be read (committed, not no-access); the stand-in's IsBadReadPtr looked at the state only, which on Linux is the same */
static inline int swr_mem_readable(const void *a) { swr_mem_info m; return swr_mem_query(a, &m) && m.state == SWR_MEM_COMMITTED && m.prot != SWR_PROT_NONE; }
#endif
