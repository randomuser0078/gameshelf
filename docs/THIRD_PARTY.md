# What a Game Shelf release contains, and under which licences

The recompiler, the runtime and the tools are AGPL-3.0 (`LICENSE.txt`) with the additional terms and credits in
`NOTICE.txt`; Game Shelf itself is MIT (`gameshelf/LICENSE`). A release (`tools/release/make_release.py`) ships the
recompiler as committed (`recomp/`, its full source), so every licence text kept in the source tree travels with it.
This table lists what else is inside, where its notice is, and where its exact source comes from.

| Component | Licence | Notice in the release | Source |
| --- | --- | --- | --- |
| Game Shelf (the launcher) | MIT | `gameshelf/LICENSE` | `launcher/` in this repository, with its own licence file; built from its commit (BUILD-INFO.md names it) |
| Qt 6.8.5 (qtbase, qtdeclarative, qtsvg, qtwayland, qtshadertools; dynamic, unmodified) | LGPL-3.0 | `gameshelf/licenses/qt/` (texts, `THIRD_PARTY.txt` from Qt's attribution files, `SOURCE.txt`) | download.qt.io archive, sha256 in `SOURCE.txt` |
| SDL 2.32.10 | zlib | `gameshelf/licenses/sdl2/` | the SDL release archive, sha256 in `SOURCE.txt` |
| xcb-util family, brotli (copied from Ubuntu 22.04) | MIT / X11 | `gameshelf/licenses/system/` (Debian copyright files) | archive.ubuntu.com (jammy) |
| Noto Sans (Game Shelf's text) | OFL-1.1 | `gameshelf/licenses/noto-sans/` | notofonts release 2026.10.01 |
| Barlow Condensed, Lexend, Geist (the looks' text, Game Shelf and pause menu) | OFL-1.1 | `gameshelf/licenses/look-fonts/`, `recomp/third_party/overlay-fonts/` | `SOURCE.txt` there |
| CPython 3.14.10 (python-build-standalone 20261201) | PSF-2.0 | `recomp/python/lib/python3.14/LICENSE.txt` | pinned in `tools/release/pins.json` (sha256) |
| Libraries linked into that Python (OpenSSL 3, zlib, zlib-ng, libffi, mpdecimal, expat, bzip2, xz, zstd, libedit, ncurses, SQLite, Berkeley DB, libuuid, libX11/libXau/libxcb) | Apache-2.0, zlib, MIT, BSD, public domain and others | `recomp/python/licenses/` (each library's text, `SOURCE.txt`) | python-build-standalone's build for that tag |
| Game runtime `bin/runtime_linux_x11`: libvpx, dav1d, libopus, astc-encoder, bc7enc, stb_dxt, FSR 2, stb_truetype, RenderDoc's API header, the audio-effect DSP | BSD-3 (+ patent grant), BSD-2, BSD-3, Apache-2.0, MIT, MIT/PD, MIT, MIT/PD, MIT, MIT | beside each one's source under `recomp/runtime/` and `recomp/third_party/` | in `recomp/` (SOURCE.txt / README.md name upstream and commit) |
| nxnative, pokopia-native (the Vulkan NVN layer's origins) | MIT | `recomp/runtime/nvn/third_party/` | in `recomp/` |
| Eden renderer (`runtime/edenvk`, with yuzu code) | GPL-3.0-or-later / GPL-2.0-or-later | `recomp/runtime/edenvk/LICENSE.txt`, `LICENSES/` | in `recomp/` |
| Shader translator `dmsh_xlate` (Ryujinx's translator, nxnative, .NET runtime and packages) | MIT, Apache-2.0 | `recomp/tools/nxshader/xlate_bin/LICENSE-*`, `BUILD.txt` | `s2r-xlate.patch` + `BUILD.txt` there |
| SPIRV-Tools (spirv-opt, spirv-val) | Apache-2.0 | `recomp/tools/nxshader/spirv_bin/LICENSE-*` | pinned source, `BUILD.txt` there |
| ooz (`bin/oozd`) | GPL-3.0-or-later | `recomp/third_party/ooz/COPYING` | in `recomp/` |
| AppImage type-2 runtime (the head of the `.AppImage` download only; musl, squashfuse, libfuse, zstd and zlib built in, static) | MIT; musl MIT; squashfuse BSD-2-Clause; libfuse LGPL-2.1; zstd BSD-3-Clause; zlib | `licenses/appimage-runtime/` beside the AppImage in the release (texts and `SOURCE.txt`) | github.com/AppImage/type2-runtime, the build pinned by sha256 in `tools/release/pins.json` |
| Stand-in system fonts, overlay fonts (Noto Sans cuts) | OFL-1.1 | `recomp/third_party/shared-fonts/`, `overlay-fonts/` | `SOURCE.txt` there |

Not in a release: hactool (only needed for .nsp packages with unencrypted sections; the player installs it, `tools/hactool/LICENSE` is a
leftover of the old toolkit), games, keys, firmware, shader and pipeline caches, box art (all the player's own). Graphics drivers and
system libraries such as glibc, Vulkan, X11/Wayland and the sound server come from the player's system.

## Source of the LGPL parts

Qt is LGPL-3.0 and ships as programs, so its exact source is published with every release: `pack_release.py` puts the
five Qt source archives and SDL's in a `sources` folder beside the downloads, checked against their pinned sums, and
that folder is uploaded with the release. The AppImage runtime's libfuse (LGPL-2.1) is unmodified and named with its
upstream build in `licenses/appimage-runtime/SOURCE.txt`.
