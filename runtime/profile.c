/* Game profile: what is known about one title, as data (nxnative's habit: dm/games/<title id>/game.tsv).
   The build copies profiles/<title id>/game.tsv into <game>_data/game.tsv (switchrecomp.py copy_profile); the runtime reads it
   once at start, before anything looks at its switches.

   Format, nxnative's: one "key<TAB or spaces>value" per line, '#' starts a comment, blank lines ignored. nxnative's own keys
   (title_id, tex_flush_upload, mem_map_limit, app_pool, ...) keep their names and meaning, so its profiles can be taken over
   line by line; keys this runtime does not read are kept and ignored. One key of ours:
     env NAME VALUE    a runtime switch's default for this title (setenv without overwrite: the user's environment wins)
     mouse_hint TEXT   the pause menu shows TEXT under its Mouse sensitivity and Invert mouse rows (overlay.c)
   A missing file is no error: every key then has the runtime's general default. */
#include "rt.h"
#include <ctype.h>

enum { PROF_MAX = 256 };
static char g_pk[PROF_MAX][64], g_pv[PROF_MAX][512];
static int g_pn, g_loaded;
static char g_ppath[1100];

static char* trim(char* s) {
  while(*s && isspace((unsigned char)*s)) s++;
  char* e = s + strlen(s);
  while(e > s && isspace((unsigned char)e[-1])) *--e = 0;
  return s;
}

static void prof_env(const char* v) {
  char name[128];
  const char* p = v;
  size_t n = 0;
  while(*p && !isspace((unsigned char)*p) && n < sizeof name - 1) name[n++] = *p++;
  name[n] = 0;
  while(*p && isspace((unsigned char)*p)) p++;
  if(!n) return;
  int had = getenv(name) != NULL;
#ifdef _WIN32
  if(!had) {
    char kv[700];
    snprintf(kv, sizeof kv, "%s=%s", name, p);
    _putenv(kv);
  }
#else
  setenv(name, p, 0);
#endif
  LOG("profile: %s=%s%s\n", name, getenv(name) ? getenv(name) : "", had ? " (from the environment, profile's value not used)" : "");
}

void profile_load(void) {
  if(g_loaded) return;
  g_loaded = 1;
  snprintf(g_ppath, sizeof g_ppath, "%sgame.tsv", g_datadir);
  FILE* f = fopen(g_ppath, "rb");
  if(!f) {
    LOG("profile: none (%s): general defaults\n", g_ppath);
    return;
  }
  char line[1024];
  while(fgets(line, sizeof line, f)) {
    char* h = strchr(line, '#');
    if(h) *h = 0;
    char* s = trim(line);
    if(!*s) continue;
    char* sp = s;
    while(*sp && !isspace((unsigned char)*sp)) sp++;
    char* v = *sp ? (*sp++ = 0, trim(sp)) : sp;
    if(!strcmp(s, "env")) {
      prof_env(v);
      continue;
    }
    int i = 0;
    while(i < g_pn && strcmp(g_pk[i], s)) i++;
    if(i == g_pn) {
      if(g_pn == PROF_MAX) continue;
      g_pn++;
    }
    snprintf(g_pk[i], sizeof g_pk[i], "%s", s);
    snprintf(g_pv[i], sizeof g_pv[i], "%s", v);
  }
  fclose(f);
  LOG("profile: %s, %d keys%s%s\n", g_ppath, g_pn, profile_str("name", NULL) ? ": " : "", profile_str("name", ""));
}

/* the profile's title_id against the program's: a profile copied into the wrong game's folder is reported, not used quietly */
void profile_check_title(u64 tid) {
  const char* t = profile_str("title_id", NULL);
  if(t && strtoull(t, NULL, 16) != tid)
    LOG("[RED] profile: %s is for title %s, this program is %016llX\n", g_ppath, t, (unsigned long long)tid);
}

const char* profile_str(const char* key, const char* def) {
  for(int i = 0; i < g_pn; i++)
    if(!strcmp(g_pk[i], key)) return g_pv[i];
  return def;
}

/* on/off keys: on, 1, yes, true / off, 0, no, false */
int profile_bool(const char* key, int def) {
  const char* v = profile_str(key, NULL);
  if(!v || !*v) return def;
  if(!strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "yes") || !strcmp(v, "true")) return 1;
  if(!strcmp(v, "off") || !strcmp(v, "0") || !strcmp(v, "no") || !strcmp(v, "false")) return 0;
  return def;
}

u64 profile_u64(const char* key, u64 def) {
  const char* v = profile_str(key, NULL);
  if(!v || !*v) return def;
  return strtoull(v, NULL, 0);
}
