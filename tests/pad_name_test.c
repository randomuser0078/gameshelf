/* pad_name.h on its own (2026-12-10), with a made-up /sys in a temporary
   folder. gcc -O1 -o /tmp/pad_name_test tests/pad_name_test.c &&
   /tmp/pad_name_test */
#include "../runtime/pad_name.h"
#include <stdlib.h>
#include <sys/stat.h>

static int fails;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c);                       \
      fails++;                                                                 \
    }                                                                          \
  } while (0)

static char root[256];
static void
put(const char *dirs, const char *file,
    const char *text) { /* dirs: a/b/c under root, made one level at a time */
  char p[1024], d[512];
  snprintf(d, sizeof d, "%s", dirs);
  for (char *s = d; (s = strchr(s, '/')); s++) {
    *s = 0;
    snprintf(p, sizeof p, "%s/%s", root, d);
    mkdir(p, 0700);
    *s = '/';
  }
  snprintf(p, sizeof p, "%s/%s", root, d);
  mkdir(p, 0700);
  snprintf(p, sizeof p, "%s/%s/%s", root, dirs, file);
  FILE *f = fopen(p, "w");
  fputs(text, f);
  fclose(f);
}
static int is(const char *path, const char *fb, const char *want) {
  char out[96];
  pad_own_name(root, path, fb, out, sizeof out);
  if (strcmp(out, want))
    printf("  %s -> [%s], wanted [%s]\n", path ? path : "(null)", out, want);
  return !strcmp(out, want);
}
int main(void) {
  snprintf(root, sizeof root, "/tmp/pad_name_test.XXXXXX");
  if (!mkdtemp(root))
    return 2;
  put("class/input/event20/device", "name", "Backbone Pro\n");
  put("class/input/event21/device", "name", "\n");
  put("class/hidraw/hidraw3/device", "uevent",
      "DRIVER=playstation\nHID_NAME=Sony Interactive Entertainment DualSense "
      "Wireless Controller\nHID_UNIQ=aa\n");
  CHECK(is("/dev/input/event20", "Xbox Series X Controller", "Backbone Pro"));
  CHECK(is("/dev/hidraw3", "PS5 Controller", "DualSense Wireless Controller"));
  CHECK(is("/dev/input/event21", "Xbox Series X Controller",
           "Xbox Series X Controller")); /* blank: SDL's */
  CHECK(
      is("/dev/input/event99", "8BitDo Pro 3", "8BitDo Pro 3")); /* not there */
  CHECK(is("", "Controller", "Controller"));
  CHECK(is(NULL, "Controller", "Controller"));
  CHECK(is("/dev/input/", "Controller", "Controller"));
  printf("%s (%d failed)\n", fails ? "FAIL" : "pass", fails);
  return fails != 0;
}
