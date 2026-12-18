/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Paths and files for the NVN layer (runtime/nvn), native on each platform (c3 slice 3a, 2026-12-05). Paths are UTF-8 char strings with the
   platform's separator (SWR_SEP: '/' on Linux, '\\' on Windows, where '/' is taken too). Before, the layer built Windows paths ("%s\\vk\\x")
   and the Linux stand-in windows.h turned backslashes into slashes in some calls but not in plain fopen: files whose names held
   backslashes ("vk\\pipelines-....csdone", "flight\\..."), found 2026-11-30 and 2026-12-03 and patched per call. Included by swr_sync.h. */
#ifndef SWR_FS_H
#define SWR_FS_H
#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>

#ifdef _WIN32
#define SWR_SEP "\\"
#define SWR_SEPC '\\'
static inline int swr_fs_w_(const char *u, wchar_t *w, int n) { return MultiByteToWideChar(CP_UTF8, 0, u, -1, w, n) > 0; }
static inline FILE *swr_fopen(const char *path, const char *mode) {
    wchar_t w[1100], m[16]; if (!swr_fs_w_(path, w, 1100) || !swr_fs_w_(mode, m, 16)) return NULL; return _wfopen(w, m); }
static inline int swr_is_dir(const char *path) { wchar_t w[1100]; if (!swr_fs_w_(path, w, 1100)) return 0; DWORD a = GetFileAttributesW(w); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static inline int swr_is_file(const char *path) { wchar_t w[1100]; if (!swr_fs_w_(path, w, 1100)) return 0; DWORD a = GetFileAttributesW(w); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
/* one folder; 1 when it is there afterwards (made now or before) */
static inline int swr_mkdir(const char *path) { wchar_t w[1100]; if (!swr_fs_w_(path, w, 1100)) return 0; return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS; }
/* replaces b (rename over an existing file) */
static inline int swr_rename(const char *a, const char *b) { wchar_t wa[1100], wb[1100]; if (!swr_fs_w_(a, wa, 1100) || !swr_fs_w_(b, wb, 1100)) return 0; return MoveFileExW(wa, wb, MOVEFILE_REPLACE_EXISTING) != 0; }
static inline int swr_remove(const char *path) { wchar_t w[1100]; if (!swr_fs_w_(path, w, 1100)) return 0; return DeleteFileW(w) != 0; }
/* the names in a folder (files and folders, without . and ..): cb(name, arg) for each; -1 when it cannot be read */
static inline int swr_dir_each(const char *dir, void (*cb)(const char *name, void *arg), void *arg) {
    wchar_t w[1100]; char pat[1100]; snprintf(pat, sizeof pat, "%s\\*", dir); if (!swr_fs_w_(pat, w, 1100)) return -1;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(w, &fd); if (h == INVALID_HANDLE_VALUE) return -1;
    do { char n[780]; if (!WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, n, sizeof n, NULL, NULL)) continue;
         if (strcmp(n, ".") && strcmp(n, "..")) cb(n, arg); } while (FindNextFileW(h, &fd));
    FindClose(h); return 0; }
/* data written to tmp, flushed to the disk, then put in place of path in one step (a crash leaves the old file or the new, never half) */
static inline int swr_write_replace(const char *path, const char *tmp, const void *d, size_t n) {
    wchar_t wp[1100], wt[1100]; if (!swr_fs_w_(path, wp, 1100) || !swr_fs_w_(tmp, wt, 1100)) return 0;
    HANDLE h = CreateFileW(wt, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD w = 0; int ok = WriteFile(h, d, (DWORD)n, &w, NULL) && w == n && FlushFileBuffers(h); CloseHandle(h);
    return ok && MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH); }
/* the user's local data folder (%LOCALAPPDATA%); 0 when there is none */
static inline int swr_local_data_dir(char *out, size_t n) {
    const char *e = getenv("LOCALAPPDATA"); if (!e || !*e) return 0; snprintf(out, n, "%s", e); return 1; }
#else
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#include <unistd.h>
#ifndef SWR_SEP
#define SWR_SEP "/"
#endif
#define SWR_SEPC '/'
static inline FILE *swr_fopen(const char *path, const char *mode) { return fopen(path, mode); }
static inline int swr_is_dir(const char *path) { struct stat s; return !stat(path, &s) && S_ISDIR(s.st_mode); }
static inline int swr_is_file(const char *path) { struct stat s; return !stat(path, &s) && !S_ISDIR(s.st_mode); }
static inline int swr_mkdir(const char *path) { return !mkdir(path, 0755) || errno == EEXIST; }
static inline int swr_rename(const char *a, const char *b) { return !rename(a, b); }
static inline int swr_remove(const char *path) { return !unlink(path); }
#include <fcntl.h>
#include <stdlib.h>
static inline int swr_write_replace(const char *path, const char *tmp, const void *d, size_t n) {
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644); if (fd < 0) return 0;
    const char *b = (const char *)d; size_t done = 0; int ok = 1;
    while (ok && done < n) { ssize_t r = write(fd, b + done, n - done); if (r > 0) done += (size_t)r; else if (r < 0 && errno == EINTR) continue; else ok = 0; }
    ok = ok && !fsync(fd); close(fd);
    return ok && !rename(tmp, path); }
/* $XDG_CACHE_HOME or ~/.cache (what the Linux stand-in gave for LocalAppData) */
static inline int swr_local_data_dir(char *out, size_t n) {
    const char *x = getenv("XDG_CACHE_HOME"), *h = getenv("HOME");
    if (x && *x) snprintf(out, n, "%s", x); else snprintf(out, n, "%s/.cache", h ? h : "."); return 1; }
static inline int swr_dir_each(const char *dir, void (*cb)(const char *name, void *arg), void *arg) {
    DIR *d = opendir(dir); if (!d) return -1; struct dirent *e;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) cb(e->d_name, arg);
    closedir(d); return 0; }
#endif

/* A file handle for reading and writing at given places (the ASTC pack): opened read+write, made when missing; on Windows others may read it
   but not write it. Each call is one read or write (bytes done returned, -1 on failure), as the stand-in's ReadFile/WriteFile did. */
typedef struct swr_file swr_file;
#ifdef _WIN32
struct swr_file { HANDLE h; };
static inline swr_file *swr_file_open_rw(const char *path) {
    wchar_t w[1100]; if (!swr_fs_w_(path, w, 1100)) return NULL;
    HANDLE h = CreateFileW(w, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL); if (h == INVALID_HANDLE_VALUE) return NULL;
    swr_file *f = (swr_file *)malloc(sizeof *f); if (!f) { CloseHandle(h); return NULL; } f->h = h; return f; }
static inline int64_t swr_file_size(swr_file *f) { LARGE_INTEGER s; return GetFileSizeEx(f->h, &s) ? (int64_t)s.QuadPart : -1; }
static inline int64_t swr_file_pread(swr_file *f, void *b, uint32_t n, uint64_t off) {
    OVERLAPPED ov; memset(&ov, 0, sizeof ov); ov.Offset = (DWORD)off; ov.OffsetHigh = (DWORD)(off >> 32); DWORD r = 0; return ReadFile(f->h, b, n, &r, &ov) ? (int64_t)r : -1; }
static inline int64_t swr_file_pwrite(swr_file *f, const void *b, uint32_t n, uint64_t off) {
    OVERLAPPED ov; memset(&ov, 0, sizeof ov); ov.Offset = (DWORD)off; ov.OffsetHigh = (DWORD)(off >> 32); DWORD r = 0; return WriteFile(f->h, b, n, &r, &ov) ? (int64_t)r : -1; }
static inline int64_t swr_file_read(swr_file *f, void *b, uint32_t n) { DWORD r = 0; return ReadFile(f->h, b, n, &r, NULL) ? (int64_t)r : -1; }
static inline int64_t swr_file_write(swr_file *f, const void *b, uint32_t n) { DWORD r = 0; return WriteFile(f->h, b, n, &r, NULL) ? (int64_t)r : -1; }
/* the file ends at off, and the next plain read/write is there */
static inline int swr_file_cut(swr_file *f, uint64_t off) { LARGE_INTEGER z; z.QuadPart = (LONGLONG)off; return SetFilePointerEx(f->h, z, NULL, FILE_BEGIN) && SetEndOfFile(f->h); }
static inline void swr_file_close(swr_file *f) { if (f) { CloseHandle(f->h); free(f); } }
#else
struct swr_file { int fd; };
static inline swr_file *swr_file_open_rw(const char *path) {
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644); if (fd < 0) return NULL;
    swr_file *f = (swr_file *)malloc(sizeof *f); if (!f) { close(fd); return NULL; } f->fd = fd; return f; }
static inline int64_t swr_file_size(swr_file *f) { struct stat st; return fstat(f->fd, &st) ? -1 : (int64_t)st.st_size; }
static inline int64_t swr_file_pread(swr_file *f, void *b, uint32_t n, uint64_t off) { return pread(f->fd, b, n, (off_t)off); }
static inline int64_t swr_file_pwrite(swr_file *f, const void *b, uint32_t n, uint64_t off) { return pwrite(f->fd, b, n, (off_t)off); }
static inline int64_t swr_file_read(swr_file *f, void *b, uint32_t n) { return read(f->fd, b, n); }
static inline int64_t swr_file_write(swr_file *f, const void *b, uint32_t n) { return write(f->fd, b, n); }
static inline int swr_file_cut(swr_file *f, uint64_t off) { return lseek(f->fd, (off_t)off, SEEK_SET) >= 0 && !ftruncate(f->fd, (off_t)off); }
static inline void swr_file_close(swr_file *f) { if (f) { close(f->fd); free(f); } }
#endif

/* the running program's own path (UTF-8); its length, 0 when unknown */
static inline size_t swr_exe_path(char *out, size_t n) {
#ifdef _WIN32
    wchar_t w[1100]; DWORD k = GetModuleFileNameW(NULL, w, 1100); if (!k || k >= 1100) { out[0] = 0; return 0; }
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)n, NULL, NULL)) { out[0] = 0; return 0; } return strlen(out);
#else
    ssize_t k = readlink("/proc/self/exe", out, n - 1); if (k < 0) k = 0; out[k] = 0; return (size_t)k;
#endif
}

/* every folder of path, from the top (mkdir -p); 1 when the last is there afterwards */
static inline int swr_mkdirs(const char *path) {
    char p[1100]; snprintf(p, sizeof p, "%s", path); size_t n = strlen(p);
    for (size_t i = 1; i < n; i++) if (p[i] == '/' || p[i] == SWR_SEPC) { if (i == 2 && p[1] == ':') continue; char c = p[i]; p[i] = 0; swr_mkdir(p); p[i] = c; }
    return swr_mkdir(p); }
/* the folder part of a path, in place (what is before the last separator); the path itself when it has none */
static inline void swr_dirname(char *path) { char *a = strrchr(path, '/'), *b = strrchr(path, SWR_SEPC), *s = a > b ? a : b; if (s) *s = 0; }
#endif
