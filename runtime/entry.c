/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the GNU Affero General Public License v3.0, see LICENSE.txt and NOTICE.txt.
   Forks and derived works have to keep the credit to SwitchRecomp by MZ Labs and the startup screen. */
/* executable entry point */
int swr_main(int argc, char** argv);
#if defined(_WIN32)
#include <windows.h>
#include <string.h>
int shp_main(void);

/* Hybrid systems otherwise put this unknown executable on the integrated GPU. These exports are the documented
   NVIDIA/AMD application hints and do nothing on systems without switchable graphics. */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

/* --shader-helper: this copy only compiles shaders for the game (shader_proc.c) */
int main(int argc, char** argv) {
  if(argc > 1 && !strcmp(argv[1], "--shader-helper")) return shp_main();
  return swr_main(argc, argv);
}
#else
#if defined(__x86_64__) && !defined(__TINYC__)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "game_paths.h"
/* The processor check (checklist a9, 2026-12-03). Parts of the runtime (astcenc, bc7enc, the FSR 2 glue: tools/build_nvn.py,
   nvn/vk/CMakeLists.txt) are built for x86-64-v3 (DESIGN D6): AVX2, FMA, F16C, POPCNT. On an older processor (Intel before
   2013 Haswell, many Pentium/Celeron until about 2020, AMD before 2015) they die with "illegal instruction" somewhere in
   the first frames. So: look once, before anything else runs (constructor 101 comes before the C++ code's own start-up
   in the AVX2 parts), and stop with words a person can act on. The same words come from tools/setup_check.py ("Processor").
   The log is <exe>.log like the runtime's own (its path isn't known yet this early); Game Shelf shows the FATAL line.
   SWR_CPU_PRETEND_MISSING=avx2,fma (testing): those count as missing */
static void cpu_refuse_(const char* missing) {
  char msg[600];
  snprintf(msg, sizeof msg,
           "This processor is too old for the game runtime. It needs AVX2, FMA, F16C and POPCNT "
           "(Intel Core from 2013 \"Haswell\" on, AMD from 2015 on; many Pentium and Celeron chips lack them). Missing here: %s.",
           missing);
  char exe[1024];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 5);
  if(n > 0) {
    exe[n] = 0;
    /* b45: the log's place in either layout (game_paths.h); the Logs folder may not exist this early */
    char *sl = strrchr(exe, '/'), dir[1024], log[GAME_PATHS_N + 300];
    GamePaths gp;
    snprintf(dir, sizeof dir, "%.*s", sl ? (int)(sl - exe + 1) : 0, exe);
    game_paths_fill(&gp, dir, sl ? sl + 1 : exe);
    if(gp.layout == 2) mkdir(gp.logs, 0755);
    snprintf(log, sizeof log, "%s%s.log", gp.logs, sl ? sl + 1 : exe);
    FILE* f = fopen(log, "w");
    if(f) {
      fprintf(f, "[   0.00] FATAL: %s\n", msg);
      fclose(f);
    }
  }
  fprintf(stderr, "FATAL: %s\n", msg);
  _exit(3);
}
__attribute__((constructor(101))) static void cpu_check_(void) {
  static const char *const need[] = {"avx2", "fma", "f16c", "popcnt"}, *const shown[] = {"AVX2", "FMA", "F16C", "POPCNT"};
  const char* pretend = getenv("SWR_CPU_PRETEND_MISSING");
  __builtin_cpu_init();
  char missing[64] = "";
  for(int i = 0; i < 4; i++) {
    int have = i == 0   ? __builtin_cpu_supports("avx2")
               : i == 1 ? __builtin_cpu_supports("fma")
               : i == 2 ? __builtin_cpu_supports("f16c")
                        : __builtin_cpu_supports("popcnt");
    if(pretend && strstr(pretend, need[i])) have = 0;
    if(!have) {
      if(missing[0]) strcat(missing, ", ");
      strcat(missing, shown[i]);
    }
  }
  if(missing[0]) cpu_refuse_(missing);
}
#endif
/* --list-gpus: the Vulkan devices as JSON lines, then exit, before any game code (nvn/vk/vk_dev.c vk_list_gpus; tools/gpus.py) */
#include <string.h>
int vk_list_gpus(void);
int main(int argc, char** argv) {
  if(argc > 1 && !strcmp(argv[1], "--list-gpus")) return vk_list_gpus();
  return swr_main(argc, argv);
}
#endif
