/* SPDX-License-Identifier: Apache-2.0 */
#include "cli.h"

int is_jpeg(const Buffer* file) {
  return file->size >= 2 && file->data[0] == 0xff && file->data[1] == 0xd8;
}

#ifndef QUICKWEBP_CLI_JPEG
int jpeg_available(void) {
  return 0;
}

int read_jpeg(const char* path, const Buffer* file, uint64_t max_pixels,
              Image* image) {
  (void)file;
  (void)max_pixels;
  (void)image;
  return log_error("%s: this build has no JPEG support", path);
}
#else
#include <stdlib.h>
#include <string.h>
#include <turbojpeg.h>

int jpeg_available(void) {
  return 1;
}

static unsigned word(const uint8_t* p, int little) {
  return (unsigned)p[little] << 8 | p[!little];
}

static uint32_t dword(const uint8_t* p, int le) {
  return (uint32_t)word(p + (le ? 2 : 0), le) << 16 | word(p + (le ? 0 : 2), le);
}

/* Only read the inline SHORT orientation tag in the primary TIFF directory. */
static int orientation(const uint8_t* p, size_t size) {
  if (size < 8) return 1;
  int le = !memcmp(p, "II", 2);
  if ((!le && memcmp(p, "MM", 2)) || word(p + 2, le) != 42) return 1;
  size_t offset = dword(p + 4, le);
  if (offset < 8 || offset > size - 2) return 1;
  unsigned count = word(p + offset, le);
  offset += 2;
  for (unsigned i = 0; i < count && size - offset >= 12; ++i, offset += 12) {
    const uint8_t* tag = p + offset;
    if (word(tag, le) != 0x112 || word(tag + 2, le) != 3 || dword(tag + 4, le) != 1)
      continue;
    unsigned value = word(tag + 8, le);
    if (value >= 1 && value <= 8) return (int)value;
  }
  return 1;
}

/* Inspect APP markers before the first scan, without retaining metadata. */
static int metadata(const char* path, const Buffer* file) {
  const uint8_t* p = file->data + 2;
  const uint8_t* end = file->data + file->size;
  int rotate = 1, profile = 0;
  while (end - p >= 4 && *p == 0xff) {
    while (p < end && *p == 0xff) ++p;
    if (end - p < 3) break;
    int marker = *p++;
    if (marker == 0xda || marker == 0xd9) break;
    size_t size = word(p, 0);
    if (size < 2 || size > (size_t)(end - p)) break;
    if (marker == 0xe1 && size >= 8 && !memcmp(p + 2, "Exif\0\0", 6))
      rotate = orientation(p + 8, size - 8);
    if (marker == 0xe2 && size >= 14 && !memcmp(p + 2, "ICC_PROFILE", 12))
      profile = 1;
    p += size;
  }
  if (profile) log_note("%s: ignoring embedded JPEG color profile", path);
  return rotate;
}

static int orient(const char* path, Image* image, int transform) {
  if (transform == 1) return 1;
  const int w = image->width, h = image->height;
  const int transpose = transform >= 5;
  uint8_t* out = malloc((size_t)w * h * 4);
  if (!out) return log_error("%s: out of memory", path);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      int u = transform == 2 || transform == 3 || transform == 7 || transform == 8
                  ? w - 1 - x
                  : x;
      int v = transform == 3 || transform == 4 || transform == 6 || transform == 7
                  ? h - 1 - y
                  : y;
      size_t index = transpose ? u * h + v : v * w + u;
      memcpy(out + 4 * index, image->rgba + 4 * (y * w + x), 4);
    }
  }
  free(image->storage);
  image->storage = image->rgba = out;
  image->width = transpose ? h : w;
  image->height = transpose ? w : h;
  return 1;
}

int read_jpeg(const char* path, const Buffer* file, uint64_t max_pixels,
              Image* image) {
  tjhandle decoder = tj3Init(TJINIT_DECOMPRESS);
  if (!decoder) return log_error("%s: cannot initialize JPEG decoder", path);
  int ok = 0;
  /* Progressive files need up to 6 bytes per pixel for their coefficients. */
  const uint64_t memory = max_pixels * 8 > QW_DEFAULT_MAX_WORKSPACE_BYTES
                              ? max_pixels * 8 : QW_DEFAULT_MAX_WORKSPACE_BYTES;
  if (tj3Set(decoder, TJPARAM_STOPONWARNING, 1) ||
      tj3Set(decoder, TJPARAM_SCANLIMIT, 100) ||
      tj3Set(decoder, TJPARAM_MAXMEMORY, (int)(memory >> 20)) ||
      tj3Set(decoder, TJPARAM_MAXPIXELS, (int)max_pixels) ||
      tj3DecompressHeader(decoder, file->data, file->size))
    goto error;
  int w = tj3Get(decoder, TJPARAM_JPEGWIDTH);
  int h = tj3Get(decoder, TJPARAM_JPEGHEIGHT);
  if (!check_dimensions(path, w, h, max_pixels)) goto done;
  int color = tj3Get(decoder, TJPARAM_COLORSPACE);
  if (color == TJCS_CMYK || color == TJCS_YCCK) {
    log_error("%s: convert CMYK JPEG to RGB first", path);
    goto done;
  }
  if (tj3Get(decoder, TJPARAM_PRECISION) != 8) {
    log_error("%s: expected an 8-bit JPEG", path);
    goto done;
  }
  image->width = w;
  image->height = h;
  image->storage = image->rgba = malloc((size_t)w * h * 4);
  if (!image->rgba) {
    log_error("%s: out of memory", path);
    goto done;
  }
  if (tj3Decompress8(decoder, file->data, file->size, image->rgba, 0, TJPF_RGBA))
    goto error;
  ok = orient(path, image, metadata(path, file));
  goto done;
error:
  log_error("%s: %s", path, tj3GetErrorStr(decoder));
done:
  tj3Destroy(decoder);
  return ok;
}
#endif
