/* oozd: Oodle decompression for the shader prebuild (tools/nxshader/nxs_prebuild.py), as a separate process.

   The decoder is ooz (third_party/ooz, GPL-3.0-or-later, Copyright (C) 2016 Powzix), built from the copy in this repository:
   nothing is downloaded or installed. It runs in its own process because ooz is not hardened against bad input (its README:
   "not fuzz safe"): a block it cannot follow can end this process, never the prebuild, which then reports that file and goes on.

   Protocol, binary, little-endian, over stdin/stdout; any number of requests:
     request:  u64 packed size, u64 unpacked size, then the packed bytes
     answer:   i64 result (the unpacked size on success, -1 when the data did not decode to exactly that size), then the bytes on success
   Sizes above LIMIT are refused (-1) without reading further: the process then exits, since the stream is no longer in step.
   Copyright (C) 2026, this project's authors; AGPL-3.0 like the rest of the repository. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

typedef unsigned char byte;
int Kraken_Decompress(const byte *src, size_t src_len, byte *dst, size_t dst_len);

static const uint64_t LIMIT = 1ull << 30;   /* 1 GB: the decoder counts in int */
static const size_t SAFE_SPACE = 64;          /* ooz writes up to 64 bytes past the end of its output */

static bool read_all(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }
static void answer(int64_t r, const byte *d) {
  fwrite(&r, 8, 1, stdout);
  if (r > 0) fwrite(d, 1, (size_t)r, stdout);
  fflush(stdout);
}

int main() {
  std::vector<byte> in, out;
  for (;;) {
    uint64_t hdr[2];
    if (!read_all(hdr, sizeof hdr)) return 0;   /* the prebuild closed the pipe: done */
    if (hdr[0] == 0 || hdr[0] > LIMIT || hdr[1] == 0 || hdr[1] > LIMIT) { answer(-1, NULL); return 2; }
    in.resize(hdr[0] + SAFE_SPACE); out.resize(hdr[1] + SAFE_SPACE);
    memset(&in[hdr[0]], 0, SAFE_SPACE);
    if (!read_all(&in[0], hdr[0])) return 3;
    int r = Kraken_Decompress(&in[0], hdr[0], &out[0], hdr[1]);
    answer(r == (int64_t)hdr[1] ? (int64_t)r : -1, &out[0]);
  }
}
