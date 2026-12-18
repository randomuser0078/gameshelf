#!/bin/bash
# Inside the Ubuntu 22.04 sandbox (run-tools.sh). setup: the compilers from Ubuntu's own archive. build spirv: SPIRV-Tools
# vulkan-sdk-1.4.363.0 (the pinned source, = this PC's spirv-tools 1:1.4.363.0) the same way as the first build: Release,
# static, -static-libstdc++ -static-libgcc, so only libc/libm are needed; spirv-opt and spirv-val to /out/spirv.
set -eu
case "${1:-}" in
setup)
  # apt's sandbox user can't exist in a pretend root
  apt-get -o APT::Sandbox::User=root update
  apt-get -o APT::Sandbox::User=root install -y --no-install-recommends build-essential cmake ninja-build python3 binutils
  gcc --version | head -1; cmake --version | head -1 ;;
build)
  [ "${2:-}" = spirv ] || { echo "build what? (spirv)"; exit 2; }
  rm -rf /tmp/b && mkdir -p /tmp/b /out/spirv
  cmake -S /src/spirv-tools -B /tmp/b -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DSPIRV-Headers_SOURCE_DIR=/src/spirv-headers -DSPIRV_SKIP_TESTS=ON -DSPIRV_WERROR=OFF -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" > /out/spirv/cmake.log 2>&1
  ninja -C /tmp/b -j"$(nproc)" spirv-opt spirv-val > /out/spirv/ninja.log 2>&1
  cp /tmp/b/tools/spirv-opt /tmp/b/tools/spirv-val /out/spirv/
  strip /out/spirv/spirv-opt /out/spirv/spirv-val
  /out/spirv/spirv-opt --version | head -1
  echo "needs glibc: $(objdump -T /out/spirv/spirv-opt /out/spirv/spirv-val | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
  echo "libraries: $(objdump -p /out/spirv/spirv-opt | awk '/NEEDED/{print $2}' | tr '\n' ' ')" ;;
*) echo "usage: setup | build spirv"; exit 2 ;;
esac
