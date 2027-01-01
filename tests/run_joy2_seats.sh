#!/bin/bash
# tests/joy2_seats_test.c (or another: joy2_rumble_test) with stand-ins for the rest of the runtime, where SDL sees no real controller.
# run_joy2_seats.sh [runtime folder] [test]
set -e
cd "$(dirname "$0")/.."
D=$(mktemp -d); RT=${1:-runtime}
sed "s#\.\./runtime/#$(realpath "$RT")/#" "tests/${2:-joy2_seats_test}.c" > "$D/t.c"
gcc -O1 -w -I"$RT" -c -o "$D/t.o" "$D/t.c"
{ echo '#include <stdio.h>'; echo '#include <stdarg.h>'; echo '#include <time.h>'
  echo 'unsigned long long plat_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }'
  echo 'void logf_(int l, const char* f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); }'
  nm -u "$D/t.o" | awk '{print $2}' | grep -E '^(g_|gpu_|hid_|ini_set|joy2_|kernel_|mcam_|nvn_|ovl_|plat_mess|plat_mkdir|save_hints|swr_|vkc_|fatal$)' |
    while read -r n; do case $n in g_log_redirect) echo "__thread void* $n;";; g_*) echo "char $n[65536];";; ovl_suppress_seat) echo "unsigned long $n(int a, int s, unsigned long b) { return b; }";; *) echo "long $n() { return 0; }";; esac; done
} > "$D/stubs.c"
gcc -w -std=gnu11 -o "$D/t" "$D/t.o" "$D/stubs.c" -lX11 -lGL -ldl -lpthread -lm
rc=0
SWR_JOY2_BLE=1 SWR_JOY2_FIND=x SWR_PYTHON=/bin/true timeout 60 bwrap --ro-bind / / --dev /dev --proc /proc --unshare-net --die-with-parent "$D/t" 2> "$D/log" || rc=$?
[ $rc = 0 ] || tail -20 "$D/log"
rm -r -- "$D"
exit $rc
