/* Report: everything about the last moments of a run in one folder, for when something looks or sounds wrong (2026-11-30).
   F12, the controller's Capture / Share button (SDL Misc1) or "swrctl report [note]" writes <exe folder>/reports/<Name>-<YYYYmmdd-HHMMSS>/:
     report.txt    why, when (run time, frame), the process, the title
     screen.png    the next presented frame (Vulkan renderer: the window as shown too, screen.window.png)
     audio.wav     the last REPORT_AUDIO_S seconds of what was played (audio.c keeps them all the time)
     threads.txt   every game thread's state and stack (as F5)
   and the GPU flight recorder writes its last frames as shown, and what each drew, to <exe folder>/flight/<time>/ (tools/flight.py).
   Then SWR_REPORT_CMD runs with the folder as its last argument (run-game sets it to tools/report.py, which adds the last 60 s of
   the log and frames.csv, the input recording, the memory log, versions and settings). One report at a time; the log says where. */
#include "rt.h"
#ifdef _WIN32
void swr_report_request(const char* why) {
  (void)why;
  LOG("report: not on Windows yet\n");
}
#else
#include <time.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#define REPORT_AUDIO_S 15
extern char** environ;
extern int swr_audio_dump_wav(const char* path, unsigned seconds);
extern void dm_gfx_shot_at(const char* path) __attribute__((weak));
extern void vkf_trigger(const char* label) __attribute__((weak));
extern void kernel_dump_threads(void);
extern __thread FILE* g_log_redirect;
extern u64 g_title_id;
extern int g_frames;

static volatile int g_report_busy;
static char g_report_why[256];

static void report_run(void* arg) {
  (void)arg;
  char stamp[32], dir[1400], p[1600];
  time_t now = time(NULL);
  struct tm t;
  localtime_r(&now, &t);
  strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &t);
  snprintf(p, sizeof p, "%sreports", g_gp.logs);
  plat_mkdir(p);
  snprintf(dir, sizeof dir, "%sreports/%s-%s", g_gp.logs, g_exename, stamp);
  if(plat_mkdir(dir)) {
    WARN("report: %s could not be made\n", dir);
    __atomic_store_n(&g_report_busy, 0, __ATOMIC_RELEASE);
    return;
  }
  LOG("report: %s (%s)\n", dir, g_report_why);
  if(dm_gfx_shot_at) {
    snprintf(p, sizeof p, "%s/screen.png", dir);
    dm_gfx_shot_at(p);
  }
  if(vkf_trigger) vkf_trigger("report");
  snprintf(p, sizeof p, "%s/audio.wav", dir);
  int a = swr_audio_dump_wav(p, REPORT_AUDIO_S);
  snprintf(p, sizeof p, "%s/threads.txt", dir);
  {
    FILE* f = fopen(p, "w");
    if(f) {
      g_log_redirect = f;
      kernel_dump_threads();
      g_log_redirect = NULL;
      fclose(f);
    }
  }
  snprintf(p, sizeof p, "%s/report.txt", dir);
  {
    FILE* f = fopen(p, "w");
    if(f) {
      extern u64 swr_run_ns(void);
      fprintf(f, "why\t%s\ntime\t%s\nrun_s\t%.1f\nframes\t%d\npid\t%d\ntitle_id\t%016llX\nexe\t%s%s\naudio_s\t%d\n", g_report_why,
              stamp, swr_run_ns() / 1e9, g_frames, (int)getpid(), (unsigned long long)g_title_id, g_exedir, g_exename, a);
      fclose(f);
    }
  }
  /* the rest is gathered outside the game: SWR_REPORT_CMD <folder> */
  const char* cmd = getenv("SWR_REPORT_CMD");
  if(cmd && *cmd) {
    char sh[2048];
    snprintf(sh, sizeof sh, "%s \"$1\"", cmd);
    char* av[] = {"sh", "-c", sh, "report", dir, NULL};
    pid_t pid;
    if(posix_spawnp(&pid, "sh", NULL, NULL, av, environ) == 0) {
      int st;
      waitpid(pid, &st, 0);
    } else
      WARN("report: SWR_REPORT_CMD could not be started\n");
  }
  LOG("report: done (%s)\n", dir);
  __atomic_store_n(&g_report_busy, 0, __ATOMIC_RELEASE);
}

/* any thread; a second request while one is being written is dropped (said in the log) */
void swr_report_request(const char* why) {
  if(__atomic_exchange_n(&g_report_busy, 1, __ATOMIC_ACQ_REL)) {
    LOG("report: one is being written already\n");
    return;
  }
  snprintf(g_report_why, sizeof g_report_why, "%s", why && *why ? why : "requested");
  if(plat_thread(report_run, NULL, 1u << 20)) {
    WARN("report: no thread for it\n");
    __atomic_store_n(&g_report_busy, 0, __ATOMIC_RELEASE);
  }
}
#endif
