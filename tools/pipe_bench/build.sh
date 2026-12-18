#!/bin/sh
# Builds pipe_bench against the bundled Vulkan headers and the system loader
cd "$(dirname "$0")" && gcc -O2 -Wall -I ../../external/deps/Vulkan-Headers/include -o pipe_bench pipe_bench.c -l:libvulkan.so.1
