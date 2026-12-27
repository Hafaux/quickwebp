/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>
#include <string.h>

#include "cli.h"

static const char* basename_of(const char* path) {
  const char* name = strrchr(path, '/');
  name = name ? name + 1 : path;
#ifdef _WIN32
  const char* backslash = strrchr(name, '\\');
  if (backslash)
    name = backslash + 1;
  else if (name[0] && name[1] == ':')
    name += 2;
#endif
  return name;
}

static int lower(unsigned char c) {
  return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c;
}

static int compare_names(const char* a, const char* b) {
  while (*a && lower(*a) == lower(*b)) ++a, ++b;
  return lower(*a) - lower(*b);
}

InputKind input_kind(const char* path) {
  const char* name = basename_of(path);
  const char* dot = strrchr(name, '.');
  if (!dot || dot == name) return UNKNOWN_INPUT;
  if (!compare_names(dot, ".webp")) return WEBP_INPUT;
  static const char* const extensions[] = {".png", ".pam", ".ppm",
                                           ".pgm", ".jpg", ".jpeg"};
  for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); ++i)
    if (!compare_names(dot, extensions[i])) return IMAGE_INPUT;
  return UNKNOWN_INPUT;
}

/* Input has a recognized extension. Keep its directory unless redirected. */
char* output_name(const char* input, const char* directory, const char* suffix) {
  const char* start = directory ? basename_of(input) : input;
  size_t stem = (size_t)(strrchr(start, '.') - start);
  size_t prefix = directory ? strlen(directory) : 0;
  char* result = malloc(prefix + stem + strlen(suffix) + 2);
  if (!result) return NULL;
  if (directory) {
    memcpy(result, directory, prefix);
    if (prefix && directory[prefix - 1] != '/') result[prefix++] = '/';
  }
  memcpy(result + prefix, start, stem);
  strcpy(result + prefix + stem, suffix);
  return result;
}

static int compare_outputs(const void* a, const void* b) {
  return compare_names(*(char* const*)a, *(char* const*)b);
}

int unique_outputs(char** outputs, size_t count) {
  char** sorted = malloc(count * sizeof(*sorted));
  if (!sorted) return log_error("out of memory");
  memcpy(sorted, outputs, count * sizeof(*sorted));
  qsort(sorted, count, sizeof(*sorted), compare_outputs);
  int ok = 1;
  for (size_t i = 1; i < count; ++i) {
    if (!compare_names(sorted[i - 1], sorted[i])) {
      ok = log_error("%s: multiple inputs have the same output name", sorted[i]);
      break;
    }
  }
  free(sorted);
  return ok;
}
