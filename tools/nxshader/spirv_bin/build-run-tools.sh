#!/bin/bash
# Older-Linux build environment (2026-12-02, checklist a8): a stock Ubuntu 22.04.5 base (glibc 2.35, sha256-checked against
# Ubuntu's SHA256SUMS) as the whole system, in a bubblewrap sandbox as a pretend root (nothing outside changes). Network is ON
# only for "setup" (apt installs the compilers into ubuntu2204/), OFF for "build". Sources are bound read-only; only out/ is
# written. Usage: run-tools.sh setup | run-tools.sh build spirv
set -u
D="$(cd "$(dirname "$0")" && pwd)"
# SPIRV-Tools and SPIRV-Headers 1.4.363.0, unpacked: SWR_EXT_REF names the folder that holds both
REF="${SWR_EXT_REF:?set SWR_EXT_REF to the folder holding spirv-tools-1.4.363.0 and spirv-headers-1.4.363.0}"
step="${1:-}"
net=(--unshare-net)   # (after the root bind below, or the root covers it)
[ "$step" = setup ] && net=(--share-net --ro-bind /etc/resolv.conf /etc/resolv.conf)
mkdir -p "$D/out" "$D/ubuntu2204/src/spirv-tools" "$D/ubuntu2204/src/spirv-headers" "$D/ubuntu2204/out"
exec bwrap --unshare-user --uid 0 --gid 0 --unshare-pid --unshare-ipc --unshare-uts --die-with-parent --new-session \
  --bind "$D/ubuntu2204" / \
  "${net[@]}" \
  --dev /dev --proc /proc --tmpfs /tmp --tmpfs /run \
  --ro-bind "$REF"/spirv-tools-1.4.363.0 /src/spirv-tools \
  --ro-bind "$REF"/spirv-headers-1.4.363.0 /src/spirv-headers \
  --bind "$D/out" /out \
  --ro-bind "$D/inside-tools.sh" /inside.sh \
  --clearenv --setenv HOME /root --setenv LANG C.UTF-8 --setenv DEBIAN_FRONTEND noninteractive \
  --setenv PATH /usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
  /bin/bash /inside.sh "$@"
