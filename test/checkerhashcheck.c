/* Every arithmetic dependency of checking must invalidate its cached verdicts. */
#define _POSIX_C_SOURCE 200809L
#define main checker_tool_main
#include "../src/db/checkerhashtool.c"
#undef main

#include <sys/stat.h>
#include <unistd.h>

/* TinyCC's stdlib header omits this POSIX declaration on macOS. */
extern char *mkdtemp(char *template_path);

static const char *const DEPENDENCIES[] = {
  "src/base/field.c", "src/base/field.h", "src/db/fr.c", "src/db/fr.h"
};
static const char *const DIRS[] = {
  "src", "src/front", "src/db", "src/base", "domain"
};

static int copy_source(const char *root, const char *source) {
  char path[CHECKER_PATH_BYTES];
  unsigned char bytes[4096];
  FILE *in;
  FILE *out;
  size_t n;
  int ok = 1;
  snprintf(path, sizeof path, "%s/%s", root, source);
  in = fopen(source, "rb");
  if (in == NULL) return 0;
  out = fopen(path, "wb");
  if (out == NULL) {
    fclose(in);
    return 0;
  }
  while ((n = fread(bytes, 1u, sizeof bytes, in)) != 0u) {
    if (fwrite(bytes, 1u, n, out) != n) {
      ok = 0;
      break;
    }
  }
  if (ferror(in)) ok = 0;
  if (fclose(in) != 0) ok = 0;
  if (fclose(out) != 0) ok = 0;
  return ok;
}

int main(void) {
  /* Q-S6-11: the work folder is in $TMPDIR, or in /tmp when that is not set. */
  const char *tmp = getenv("TMPDIR");
  char root[CHECKER_PATH_BYTES / 2];
  char path[CHECKER_PATH_BYTES];
  unsigned char before[CHECKER_HASH_BYTES], after[CHECKER_HASH_BYTES];
  size_t i;
  int ok = 1;
  int root_len = snprintf(root, sizeof root, "%s/trustee-checker-hash-XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
  if (root_len < 0 || (size_t)root_len >= sizeof root || mkdtemp(root) == NULL) {
    fprintf(stderr, "FAIL checker hash dependencies: no work folder in %s\n", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    return 1;
  }
  for (i = 0; i < sizeof DIRS / sizeof DIRS[0]; i++) {
    snprintf(path, sizeof path, "%s/%s", root, DIRS[i]);
    if (mkdir(path, 0700) != 0) ok = 0;
  }
  for (i = 0; ok && i < CHECKER_FILE_COUNT; i++)
    ok = copy_source(root, CHECKER_FILES[i]);
  for (i = 0; ok && i < sizeof DEPENDENCIES / sizeof DEPENDENCIES[0]; i++)
    ok = copy_source(root, DEPENDENCIES[i]);
  for (i = 0; ok && i < sizeof DEPENDENCIES / sizeof DEPENDENCIES[0]; i++) {
    FILE *out;
    int changed;
    ok = checker_hash(before, root);
    if (!ok) break;
    snprintf(path, sizeof path, "%s/%s", root, DEPENDENCIES[i]);
    out = fopen(path, "ab");
    if (out == NULL) {
      ok = 0;
      break;
    }
    changed = fputs("\n/* checker hash regression */\n", out) >= 0;
    if (fclose(out) != 0) changed = 0;
    ok = changed && checker_hash(after, root);
    if (ok && memcmp(before, after, sizeof before) == 0) {
      fprintf(stderr, "FAIL checker hash ignores %s\n", DEPENDENCIES[i]);
      ok = 0;
    }
  }
  for (i = 0; i < CHECKER_FILE_COUNT; i++) {
    snprintf(path, sizeof path, "%s/%s", root, CHECKER_FILES[i]);
    remove(path);
  }
  for (i = 0; i < sizeof DEPENDENCIES / sizeof DEPENDENCIES[0]; i++) {
    snprintf(path, sizeof path, "%s/%s", root, DEPENDENCIES[i]);
    remove(path);
  }
  for (i = sizeof DIRS / sizeof DIRS[0]; i > 0u; i--) {
    snprintf(path, sizeof path, "%s/%s", root, DIRS[i - 1u]);
    if (rmdir(path) != 0) ok = 0;
  }
  if (rmdir(root) != 0) ok = 0;
  if (ok) puts("checker hash dependencies: passed");
  else fputs("FAIL checker hash dependencies: a work folder or hash step failed\n", stderr);
  return ok ? 0 : 1;
}
