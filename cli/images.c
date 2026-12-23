/* SPDX-License-Identifier: Apache-2.0
 * Raw RGBA and the binary Netpbm formats: PAM (P7), PPM (P6) and PGM (P5). */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include <webp/quickwebp.h>

int parse_number(const char* text, size_t length, uint64_t max,
                 uint64_t* value) {
  uint64_t n = 0;
  if (!length) return 0;
  for (size_t i = 0; i < length; ++i) {
    if (text[i] < '0' || text[i] > '9') return 0;
    const unsigned digit = (unsigned)(text[i] - '0');
    if (digit > max || n > (max - digit) / 10) return 0;
    n = n * 10 + digit;
  }
  *value = n;
  return 1;
}

int check_dimensions(const char* path, uint64_t width, uint64_t height,
                     uint64_t max_pixels) {
  if (!width || !height || width > QW_MAX_DIMENSION ||
      height > QW_MAX_DIMENSION)
    return log_error("%s: %" PRIu64 "x%" PRIu64
                     " is out of range. Each side must be 1 to %d pixels",
                     path, width, height, QW_MAX_DIMENSION);
  if (width * height > max_pixels)
    return log_error("%s: %" PRIu64 "x%" PRIu64 " has %" PRIu64
                     " pixels. The limit is %" PRIu64
                     " (change it with --max-pixels)",
                     path, width, height, width * height, max_pixels);
  return 1;
}

/* Uses the pixels at `offset` where they are, without a copy. */
static void take_pixels(Buffer* file, size_t offset, int width, int height,
                        Image* image) {
  image->storage = file->data;
  image->rgba = file->data + offset;
  image->width = width;
  image->height = height;
  file->data = NULL;
}

static int check_payload(const char* path, size_t size, size_t expected) {
  if (size == expected) return 1;
  return log_error("%s: expected %zu bytes of pixels, found %zu", path,
                   expected, size);
}

int read_raw(const char* path, Buffer* file, int width, int height,
             Image* image) {
  if (!check_payload(path, file->size, (size_t)width * (size_t)height * 4))
    return 0;
  take_pixels(file, 0, width, height, image);
  return 1;
}

int is_pnm(const Buffer* file) {
  return file->size >= 3 && file->data[0] == 'P' && file->data[1] >= '5' &&
         file->data[1] <= '7';
}

static int is_space(int c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

typedef struct {
  uint64_t width, height, depth, maximum;
  size_t end; /* offset of the first pixel */
} PnmHeader;

/* P5 and P6: three numbers separated by whitespace or comments, then a
 * single whitespace character. */
static int parse_pnm_header(const Buffer* file, PnmHeader* header) {
  const char* text = (const char*)file->data;
  uint64_t* fields[] = {&header->width, &header->height, &header->maximum};
  size_t p = 2;
  for (int i = 0; i < 3; ++i) {
    const size_t before = p;
    while (p < file->size && (is_space(text[p]) || text[p] == '#')) {
      if (text[p] == '#')
        while (p < file->size && text[p] != '\n') ++p;
      else
        ++p;
    }
    const size_t start = p;
    while (p < file->size && text[p] >= '0' && text[p] <= '9') ++p;
    if (start == before ||
        !parse_number(text + start, p - start, UINT32_MAX, fields[i]))
      return 0;
  }
  if (p == file->size || !is_space(text[p])) return 0;
  header->depth = text[1] == '6' ? 3 : 1;
  header->end = p + 1;
  return 1;
}

static int matches(const char* text, size_t length, const char* word) {
  return strlen(word) == length && memcmp(text, word, length) == 0;
}

/* P7: one "NAME value" per line, up to ENDHDR. */
static int parse_pam_header(const Buffer* file, PnmHeader* header) {
  static const char* const tuples[] = {"GRAYSCALE", "GRAYSCALE_ALPHA", "RGB",
                                       "RGB_ALPHA"};
  const struct {
    const char* name;
    uint64_t* value;
  } fields[] = {{"WIDTH", &header->width},
                {"HEIGHT", &header->height},
                {"DEPTH", &header->depth},
                {"MAXVAL", &header->maximum}};
  const char* text = (const char*)file->data;
  const char* tuple = NULL;
  size_t tuple_length = 0;
  if (text[2] != '\n') return 0;
  for (size_t p = 3; p < file->size;) {
    const char* newline = memchr(text + p, '\n', file->size - p);
    if (!newline) return 0;
    size_t start = p, end = (size_t)(newline - text);
    p = end + 1;
    while (start < end && is_space(text[start])) ++start;
    while (end > start && is_space(text[end - 1])) --end;
    if (start == end || text[start] == '#') continue;
    size_t name_end = start;
    while (name_end < end && !is_space(text[name_end])) ++name_end;
    const char* name = text + start;
    const size_t name_length = name_end - start;
    while (name_end < end && is_space(text[name_end])) ++name_end;
    const char* value = text + name_end;
    const size_t value_length = end - name_end;

    if (matches(name, name_length, "ENDHDR")) {
      if (value_length || header->depth < 1 || header->depth > 4) return 0;
      if (tuple && !matches(tuple, tuple_length, tuples[header->depth - 1]))
        return 0;
      header->end = p;
      return 1;
    }
    if (matches(name, name_length, "TUPLTYPE")) {
      if (tuple) return 0;
      tuple = value;
      tuple_length = value_length;
      continue;
    }
    int known = 0;
    for (int i = 0; i < 4; ++i) {
      if (!matches(name, name_length, fields[i].name)) continue;
      if (*fields[i].value ||
          !parse_number(value, value_length, UINT32_MAX, fields[i].value))
        return 0;
      known = 1;
    }
    if (!known) return 0;
  }
  return 0;
}

int read_pnm(const char* path, Buffer* file, uint64_t max_pixels,
             Image* image) {
  PnmHeader header = {0};
  if (!(file->data[1] == '7' ? parse_pam_header(file, &header)
                             : parse_pnm_header(file, &header)))
    return log_error("%s: invalid or unsupported PAM/PNM header", path);
  if (header.maximum != 255)
    return log_error("%s: only 8-bit PAM/PNM files (MAXVAL 255) are supported",
                     path);
  if (!check_dimensions(path, header.width, header.height, max_pixels))
    return 0;
  const size_t pixels = (size_t)header.width * (size_t)header.height;
  const int depth = (int)header.depth;
  if (!check_payload(path, file->size - header.end, pixels * (size_t)depth))
    return 0;
  if (depth == 4) {
    take_pixels(file, header.end, (int)header.width, (int)header.height, image);
    return 1;
  }

  uint8_t* out = malloc(pixels * 4);
  if (!out) return log_error("%s: out of memory", path);
  image->storage = image->rgba = out;
  image->width = (int)header.width;
  image->height = (int)header.height;
  const uint8_t* in = file->data + header.end;
  for (size_t i = 0; i < pixels; ++i, in += depth, out += 4) {
    out[0] = in[0];
    out[1] = depth == 3 ? in[1] : in[0];
    out[2] = depth == 3 ? in[2] : in[0];
    out[3] = depth == 2 ? in[1] : 255;
  }
  return 1;
}

Format format_from_name(const char* name) {
  static const struct {
    const char* name;
    Format format;
  } formats[] = {{"png", FORMAT_PNG},
                 {"pam", FORMAT_PAM},
                 {"ppm", FORMAT_PPM},
                 {"rgba", FORMAT_RGBA}};
  for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
    const char *a = name, *b = formats[i].name;
    while (*a && (*a >= 'A' && *a <= 'Z' ? *a + 32 : *a) == *b) ++a, ++b;
    if (!*a && !*b) return formats[i].format;
  }
  return FORMAT_NONE;
}

int write_image(const char* path, int force, Format format, Image* image) {
  const size_t pixels = (size_t)image->width * (size_t)image->height;
  char header[128];
  int length = 0;
  size_t size = pixels * 4;
  if (format == FORMAT_PNG) {
    Buffer png = {0};
    const int ok = encode_png(path, image, &png) &&
                   write_output(path, force, NULL, 0, png.data, png.size);
    free(png.data);
    return ok;
  }
  if (format == FORMAT_PAM) {
    length = snprintf(header, sizeof(header),
                      "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\n"
                      "TUPLTYPE RGB_ALPHA\nENDHDR\n",
                      image->width, image->height);
  } else if (format == FORMAT_PPM) {
    uint8_t* p = image->rgba;
    for (size_t i = 0; i < pixels; ++i)
      if (p[4 * i + 3] != 255)
        return log_error(
            "%s: PPM cannot store transparency. Choose png, pam or rgba", path);
    for (size_t i = 0; i < pixels; ++i) memmove(p + 3 * i, p + 4 * i, 3);
    size = pixels * 3;
    length = snprintf(header, sizeof(header), "P6\n%d %d\n255\n", image->width,
                      image->height);
  }
  return write_output(path, force, header, (size_t)length, image->rgba, size);
}
