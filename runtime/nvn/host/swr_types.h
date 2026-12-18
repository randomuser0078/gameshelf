/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* Linux: the Win32 integer type names the NVN layer's shared code still writes (DWORD, LONG, ...), as the same types the stand-in windows.h
   gave them, and the system headers the layer took from it (c3 slice 3d, 2026-12-05). Names only: no Win32 behaviour is imitated here; that
   is host/swr_sync.h, swr_fs.h, swr_sys.h and swr_mem.h, native per platform. Windows: windows.h. Included by swr_sync.h. */
#ifndef SWR_TYPES_H
#define SWR_TYPES_H
#if !defined(_WIN32) && !defined(SWR_LINUX_WINDOWS_H)   /* with the stand-in still in the build (tools/build_nvn.py --standin) it has them */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <signal.h>
#include <wchar.h>
#include <stddef.h>
typedef uint32_t DWORD; typedef int32_t LONG; typedef uint32_t ULONG; typedef int BOOL; typedef uint8_t BYTE; typedef uint16_t WORD;
typedef int64_t LONGLONG; typedef uint64_t ULONGLONG; typedef uint64_t DWORD64; typedef uintptr_t ULONG_PTR; typedef uintptr_t SIZE_T;
typedef intptr_t LONG_PTR; typedef uint64_t ULONG64; typedef uint16_t USHORT; typedef uint8_t UCHAR;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef MAX_PATH
#define MAX_PATH 260
#endif
#ifndef __stdcall
#define __stdcall
#endif
#ifndef CALLBACK
#define CALLBACK
#endif
#ifndef WINAPI
#define WINAPI
#endif
#endif
#endif
