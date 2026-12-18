/* s2r: portable replacement for ooz's Windows stdafx.h (GCC/Clang on x86-64): the same types, and the MSVC intrinsics the decoder uses */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <assert.h>
#include <emmintrin.h>
typedef unsigned char byte;
typedef unsigned char uint8;
typedef unsigned int uint32;
typedef uint64_t uint64;
typedef int64_t int64;
typedef signed int int32;
typedef unsigned short uint16;
typedef signed short int16;
typedef unsigned int uint;
typedef int64_t __int64;
static inline unsigned char _BitScanReverse(unsigned long *i, uint32 x) { if (!x) return 0; *i = 31 - __builtin_clz(x); return 1; }
static inline unsigned char _BitScanForward(unsigned long *i, uint32 x) { if (!x) return 0; *i = __builtin_ctz(x); return 1; }
static inline uint32 _rotl(uint32 x, int n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
#define _byteswap_ushort __builtin_bswap16
#define _byteswap_ulong __builtin_bswap32
#define _byteswap_uint64 __builtin_bswap64
#define __forceinline inline __attribute__((always_inline))
