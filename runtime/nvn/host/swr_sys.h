/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Shared libraries and process exit for the NVN layer, native on each platform (c3 slice 3b, 2026-12-05). Same calls the Linux stand-in
   windows.h made (dlopen RTLD_NOW|RTLD_LOCAL, RTLD_NOLOAD for "already loaded", _exit); Windows keeps LoadLibrary/GetProcAddress/ExitProcess.
   Included by swr_sync.h. */
#ifndef SWR_SYS_H
#define SWR_SYS_H
typedef void *swr_lib;
#ifdef _WIN32
static inline swr_lib swr_lib_open(const char *name) { return (swr_lib)LoadLibraryA(name); }
static inline swr_lib swr_lib_loaded(const char *name) { return (swr_lib)GetModuleHandleA(name); }   /* NULL when not loaded; loads nothing */
static inline swr_lib swr_lib_self(void) { return (swr_lib)GetModuleHandleA(NULL); }                 /* the program (global symbols on Linux) */
static inline void *swr_lib_sym(swr_lib l, const char *sym) { return l ? (void *)GetProcAddress((HMODULE)l, sym) : NULL; }
static inline void swr_exit(int code) { ExitProcess((UINT)code); }                                   /* now, without atexit handlers */
#else
#include <dlfcn.h>
#include <unistd.h>
static inline swr_lib swr_lib_open(const char *name) { return dlopen(name, RTLD_NOW | RTLD_LOCAL); }
static inline swr_lib swr_lib_loaded(const char *name) { return dlopen(name, RTLD_NOW | RTLD_NOLOAD); }
static inline swr_lib swr_lib_self(void) { return dlopen(NULL, RTLD_NOW); }
static inline void *swr_lib_sym(swr_lib l, const char *sym) { return l ? dlsym(l, sym) : NULL; }
static inline void swr_exit(int code) { _exit(code); }
#endif

/* swr_proc_run (c3 slice 4, 2026-12-06): runs a command line, its output (stdout + stderr) into log, and waits for it. below: below-normal
   priority. Returns its exit code; 999 when it could not start (what nxs_rt reported before Linux could start one). On Linux the line goes
   to /bin/sh -c, so the double-quoted paths nxs_rt writes keep working (a path holding $, ` or " would not). */
#ifdef _WIN32
static inline int swr_proc_run(const char *cmd, const char *log, int below) {
    wchar_t wcmd[4096], wlog[1200];
    if (!MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 4096)) return 999;
    if (!MultiByteToWideChar(CP_UTF8, 0, log, -1, wlog, 1200)) wlog[0] = 0;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE lh = wlog[0] ? CreateFileW(wlog, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL) : INVALID_HANDLE_VALUE;
    STARTUPINFOW si = {sizeof si}; PROCESS_INFORMATION pi;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE); si.hStdOutput = si.hStdError = lh;
    DWORD code = 999;
    if (CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, (below ? BELOW_NORMAL_PRIORITY_CLASS : 0) | CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, INFINITE); GetExitCodeProcess(pi.hProcess, &code); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    if (lh != INVALID_HANDLE_VALUE) CloseHandle(lh);
    return (int)code;
}
#else
#include <spawn.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/wait.h>
#include <sys/resource.h>
extern char **environ;
static inline int swr_proc_run(const char *cmd, const char *log, int below) {
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    if (log && *log) { posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0644); posix_spawn_file_actions_adddup2(&fa, 1, 2); }
    char *av[] = {(char *)"sh", (char *)"-c", (char *)cmd, NULL};
    pid_t pid; int rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, av, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc) return 999;
    if (below) setpriority(PRIO_PROCESS, (id_t)pid, 5);   /* nice 5 = the BELOW_NORMAL of swr_thread_priority; set right after start */
    int st; while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return 999;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}
#endif
#endif
