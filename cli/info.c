/* SPDX-License-Identifier: Apache-2.0 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

/* Finds the kind of image in a file that qw_get_info() has accepted. */
static void inspect(const Buffer* file, int* lossless, int* alpha) {
  const uint8_t* p = file->data;
  size_t left = file->size;
  *lossless = *alpha = 0;
  if (is_webp(file)) p += 12, left -= 12;
  while (left >= 8) {
    if (!memcmp(p, "VP8L", 4)) {
      p += 8, left -= 8;
      break;
    }
    if (!memcmp(p, "VP8 ", 4)) return;
    if (!memcmp(p, "ALPH", 4))
      *alpha = 1;
    else if (memcmp(p, "VP8X", 4) && !is_webp(file))
      break;
    const uint64_t size = (uint64_t)p[4] | (uint64_t)p[5] << 8 |
                          (uint64_t)p[6] << 16 | (uint64_t)p[7] << 24;
    const uint64_t chunk = 8 + size + (size & 1);
    if (chunk > left) break;
    p += chunk, left -= (size_t)chunk;
  }
  /* A bare VP8L stream starts with a signature byte. */
  if (left >= 5 && p[0] == 0x2f) {
    *lossless = 1;
    *alpha = p[4] >> 4 & 1;
  }
}

static void print_animation(const char* path, const Buffer* file,
                            const qw_animation* animation) {
  const qw_anim_info* info = qw_animation_info(animation);
  printf("%s: %dx%d, animated, %zu frames, %" PRIu64
         " ms, loop count %d, "
         "background 0x%08" PRIx32 ", %zu bytes\n",
         path, info->width, info->height, info->frame_count, info->duration_ms,
         info->loop_count, info->bgcolor, file->size);
  for (size_t i = 0; i < info->frame_count; i++) {
    const qw_anim_frame* f = qw_animation_frame(animation, i);
    printf("  %zu: %dx%d+%d+%d, %d ms, %s, %s, %s, %s\n", i + 1, f->width, f->height,
           f->x, f->y, f->duration_ms, f->lossless ? "lossless" : "lossy",
           f->has_alpha ? "alpha" : "opaque", f->replace ? "replace" : "blend",
           f->dispose ? "dispose" : "keep");
  }
}

/* Reject overlong encodings, surrogates and values above U+10FFFF. */
static size_t utf8_length(const unsigned char* p) {
  if (*p < 0x80) return 1;
  if (*p < 0xc2 || *p > 0xf4) return 0;
  size_t n = *p < 0xe0 ? 2 : *p < 0xf0 ? 3 : 4;
  for (size_t i = 1; i < n; ++i)
    if ((p[i] & 0xc0) != 0x80) return 0;
  if ((*p == 0xe0 && p[1] < 0xa0) || (*p == 0xed && p[1] >= 0xa0) ||
      (*p == 0xf0 && p[1] < 0x90) || (*p == 0xf4 && p[1] >= 0x90))
    return 0;
  return n;
}

static void json_path(const char* path) {
  const unsigned char* p = (const unsigned char*)path;
  fputs("{\"path\":\"", stdout);
  while (*p) {
    size_t n = utf8_length(p);
    if (!n)
      fputs("\\ufffd", stdout);
    else if (*p < 32)
      printf("\\u%04x", (unsigned)*p);
    else {
      if (*p == '"' || *p == '\\') putchar('\\');
      fwrite(p, 1, n, stdout);
    }
    p += n ? n : 1;
  }
  putchar('"');
}

static void print_json(size_t bytes, int width, int height, int lossless, int alpha,
                       const qw_animation* animation) {
  int mixed = 0;
  if (animation) {
    const qw_anim_info* info = qw_animation_info(animation);
    width = info->width;
    height = info->height;
    lossless = qw_animation_frame(animation, 0)->lossless;
    for (size_t i = 0; i < info->frame_count; ++i) {
      const qw_anim_frame* frame = qw_animation_frame(animation, i);
      mixed |= lossless != frame->lossless;
      alpha |= frame->has_alpha;
    }
    printf(",\"frame_count\":%zu,\"loop_count\":%d,\"duration_ms\":%" PRIu64,
           info->frame_count, info->loop_count, info->duration_ms);
  }
  printf(
      ",\"bytes\":%zu,\"width\":%d,\"height\":%d,\"animated\":%s,"
      "\"alpha\":%s,\"compression\":\"%s\"}",
      bytes, width, height, animation ? "true" : "false", alpha ? "true" : "false",
      mixed      ? "mixed"
      : lossless ? "lossless"
                 : "lossy");
}

static const char* info_error(qw_status status) {
  switch (status) {
    case QW_ERR_OUT_OF_MEMORY:
      return "memory";
    case QW_ERR_LIMIT:
      return "limit";
    case QW_ERR_UNSUPPORTED:
      return "unsupported";
    default:
      return "invalid_data";
  }
}

int run_info(char** files, int count, int json) {
  int all = 1;
  if (json) putchar('[');
  for (int i = 0; i < count; ++i) {
    const char* path = files[i];
    Buffer file = {0};
    int width = 0, height = 0, lossless = 0, alpha = 0;
    qw_animation* animation = NULL;
    const char* error = read_input(path, QW_DEFAULT_MAX_INPUT_BYTES, &file);
    if (!error) {
      qw_status status = qw_get_info(file.data, file.size, &width, &height);
      if (status == QW_ERR_UNSUPPORTED) {
        qw_anim_limits limits = QW_ANIM_LIMITS_INIT;
        limits.pixels = limits.total_pixels = limits.workspace_bytes = SIZE_MAX;
        status = qw_animation_open(file.data, file.size, &limits, &animation);
      } else if (status == QW_OK) {
        inspect(&file, &lossless, &alpha);
      }
      if (status) {
        error = info_error(status);
        log_error("%s: %s", path, describe(status));
      }
    }
    if (json) {
      if (i) putchar(',');
      json_path(path);
      if (error)
        printf(",\"error\":\"%s\"}", error);
      else
        print_json(file.size, width, height, lossless, alpha, animation);
    } else if (!error) {
      if (animation)
        print_animation(path, &file, animation);
      else
        printf("%s: %dx%d, %s, %s, %zu bytes\n", path, width, height,
               lossless ? "lossless" : "lossy", alpha ? "alpha" : "opaque",
               file.size);
    }
    if (error) all = 0;
    qw_animation_free(animation);
    free(file.data);
  }
  if (json) puts("]");
  return all;
}
