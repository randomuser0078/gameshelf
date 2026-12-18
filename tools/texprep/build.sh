#!/bin/bash
# build.sh: builds tools/texprep/texprep from the runtime's objects (run tools/build_nvn.py --linux first).
# Portable like the runtime (2026-12-03, for the release): zstd's decompressor built in from the runtime's copy (no libzstd),
# libgcc static (libstdc++ as the runtime has it, under pins.json glibcxx_floor), and runtime/glibc_compat.c with the same --wrap, so it needs glibc 2.34 and nothing else uncommon.
set -e; cd "$(dirname "$0")/../.."; B=build/nvn_lin; O=$B/texprep_objs; Z=runtime/edenvk/deps/zstd/lib
# sources are named from the checkout (relative), so no full path of the builder's folder gets into the program
mkdir -p $O
gcc -O2 -std=gnu11 -I $Z -c tools/texprep/texprep.c -o $O/texprep.o
gcc -O2 -std=gnu11 -c runtime/glibc_compat.c -o $O/glibc_compat.o
for f in common/entropy_common common/error_private common/fse_decompress common/xxhash common/zstd_common \
         decompress/huf_decompress decompress/zstd_ddict decompress/zstd_decompress decompress/zstd_decompress_block; do
  gcc -O2 -DZSTD_DISABLE_ASM=1 -DXXH_NAMESPACE=ZSTD_ -I $Z -c $Z/$f.c -o $O/zstd_$(basename $f).o
done
g++ -o tools/texprep/texprep $O/*.o $B/vk_vk_astc_cpp.o $B/s2tex_s2tex_c.o $B/vk_third_party_astcenc_*.o $B/vk_third_party_bc7enc_*.o \
  -static-libgcc -lpthread -lm -Wl,--wrap=sqrtf,--wrap=log10f
echo "built tools/texprep/texprep (needs glibc $(objdump -T tools/texprep/texprep | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1 | cut -d_ -f2);" \
     "libraries: $(objdump -p tools/texprep/texprep | awk '/NEEDED/{print $2}' | tr '\n' ' '))"
