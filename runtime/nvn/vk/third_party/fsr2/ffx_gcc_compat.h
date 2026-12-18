/* s2r (2026-12-01): what FSR 2.2.1's sources take from MSVC, for GCC/Clang. Force-included by tools/build_nvn.py into the FSR 2 files
   only (-include ffx_gcc_compat.h, with -DFFX_GCC), so the upstream files stay as AMD wrote them. Not part of AMD's release. */
#pragma once
#ifdef __cplusplus
#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <cstdarg>
#include <locale>     /* std::wstring_convert (ffx_fsr2_vk.cpp: the shader binding names; deprecated in C++17, still in libstdc++) */
template <typename T, size_t N> constexpr size_t ffx_countof_(T (&)[N]) { return N; }
#define _countof(a) ffx_countof_(a)
#ifndef __MINGW32__   /* MinGW-w64's headers have both (a24) */
/* wcscpy_s(dst[N], src): copies at most N-1 characters and always terminates (the MSVC template overload FSR 2 uses) */
template <size_t N> inline int wcscpy_s(wchar_t (&dst)[N], const wchar_t *src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < N; i++) dst[i] = src[i];
    dst[i] = 0;
    return 0;
}
inline int sprintf_s(char *buf, size_t n, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int r = vsnprintf(buf, n, fmt, ap); va_end(ap); return r;
}
#endif
#else
#include <stddef.h>
#endif
