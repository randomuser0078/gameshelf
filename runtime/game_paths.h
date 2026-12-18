/* game_paths.h: where one game's files are, in either folder layout (b45, 2026-12-15). The same rules as tools/gamepaths.py
   (read its header for both layouts); tests/gamepaths_test.py holds the two to one table.

   Layout 1 (every game before b45): everything beside the program, told apart by name (<Name>_data, <Name>.ini, <Name>.log ...).
   Layout 2: <Title>/Game/<Name> with Saves/, Screenshots/, Settings/, Prepared graphics/ and Logs/ beside Game/.
   A game is in layout 2 only when its program's folder is named Game and holds a file "layout" whose first line is 2;
   anything else is layout 1, with exactly the paths the runtime made before this file existed.

   Header-only and free of rt.h on purpose: entry.c needs it before anything else runs, and the test builds it alone. */
#ifndef GAME_PATHS_H
#define GAME_PATHS_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#define GAME_PATHS_FULL(in, out, n) _fullpath(out, in, n)
#else
#include <limits.h>
#define GAME_PATHS_FULL(in, out, n) realpath(in, out)
#endif

#define GAME_PATHS_N 1400
typedef struct {
  int layout;                  /* 1 or 2 */
  /* folders, each ending in a separator (ready for "%sfile") */
  char data[GAME_PATHS_N];     /* the game files from the dump: exefs, fonts, game.tsv, romfs pointers */
  char settings[GAME_PATHS_N]; /* <Name>.ini, .env, .hints */
  char logs[GAME_PATHS_N];     /* <Name>.log, reports/, the measuring files */
  char save[GAME_PATHS_N];     /* holds user/, system/, device/ ... */
  char shots[GAME_PATHS_N];    /* the player's screenshots. Layout 1: "captures/", from the working folder, as it always was */
  /* folders without a separator at the end (they go into environment variables for the graphics layer) */
  char shaders[GAME_PATHS_N], pipelines[GAME_PATHS_N];
  char textures[GAME_PATHS_N]; /* the texture pack; "" in layout 1 = the graphics layer's own default (astc_cache beside the program) */
} GamePaths;

/* exedir: the program's folder ending in a separator, or "" for the working folder (main.c's split_path). name: the program's
   name without .exe */
static inline void game_paths_fill(GamePaths* g, const char* exedir, const char* name) {
  char full[4200], root[4200] = "";
  memset(g, 0, sizeof *g);
  g->layout = 1;
  /* the folder's real name: "./" or "" say nothing about it */
#if defined(_WIN32)
  char* ok = GAME_PATHS_FULL(exedir[0] ? exedir : ".", full, 4096);
#else
  char real[PATH_MAX + 1];
  char* ok = GAME_PATHS_FULL(exedir[0] ? exedir : ".", real, 0);
  if(ok) snprintf(full, sizeof full, "%s", real);
#endif
  if(ok) {
    size_t n = strlen(full);
    while(n > 1 && (full[n - 1] == '/' || full[n - 1] == '\\')) full[--n] = 0;
    char *s1 = strrchr(full, '/'), *s2 = strrchr(full, '\\'), *s = s1 > s2 ? s1 : s2;
    if(s && !strcmp(s + 1, "Game")) {
      char m[4300], line[16] = "";
      snprintf(m, sizeof m, "%s/layout", full);
      FILE* f = fopen(m, "r");
      if(f) {
        if(fgets(line, sizeof line, f)) line[strcspn(line, " \t\r\n")] = 0;
        fclose(f);
        if(!strcmp(line, "2")) {
          g->layout = 2;
          s[1] = 0; /* keeps the separator: the game's own folder */
          snprintf(root, sizeof root, "%s", full);
        }
      }
    }
  }
  if(g->layout == 2) {
    snprintf(g->data, GAME_PATHS_N, "%sGame/data/", root);
    snprintf(g->settings, GAME_PATHS_N, "%sSettings/", root);
    snprintf(g->logs, GAME_PATHS_N, "%sLogs/", root);
    snprintf(g->save, GAME_PATHS_N, "%sSaves/Current/", root);
    snprintf(g->shots, GAME_PATHS_N, "%sScreenshots/", root);
    snprintf(g->shaders, GAME_PATHS_N, "%sPrepared graphics/Shaders", root);
    snprintf(g->pipelines, GAME_PATHS_N, "%sPrepared graphics/Pipelines", root);
    snprintf(g->textures, GAME_PATHS_N, "%sPrepared graphics/Textures", root);
  } else {
#if defined(_WIN32)
#define GAME_PATHS_SEP "\\"
#else
#define GAME_PATHS_SEP "/"
#endif
    snprintf(g->data, GAME_PATHS_N, "%s%s_data/", exedir, name);
    snprintf(g->settings, GAME_PATHS_N, "%s", exedir);
    snprintf(g->logs, GAME_PATHS_N, "%s", exedir);
    snprintf(g->save, GAME_PATHS_N, "%s%s_data/save/", exedir, name);
    snprintf(g->shots, GAME_PATHS_N, "captures/");
    snprintf(g->shaders, GAME_PATHS_N, "%s%s_nvn" GAME_PATHS_SEP "cache", exedir, name);
    snprintf(g->pipelines, GAME_PATHS_N, "%s%s_nvn" GAME_PATHS_SEP "vk", exedir, name);
    g->textures[0] = 0;
  }
}
#endif
