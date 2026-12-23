/* SPDX-License-Identifier: Apache-2.0
 * PNG input and output through libpng, when the build has it. */
#include "cli.h"
#include <webp/quickwebp.h>

#include <string.h>

int is_png(const Buffer* file) {
  return file->size >= 8 && memcmp(file->data, "\x89PNG\r\n\x1a\n", 8) == 0;
}

#ifndef QUICKWEBP_CLI_PNG

int png_available(void) { return 0; }

int read_png(const char* path, const Buffer* file, uint64_t max_pixels,
             Image* image) {
  (void)file;
  (void)max_pixels;
  (void)image;
  return log_error("%s: this build has no PNG support. Use PAM or --raw", path);
}

int encode_png(const char* path, const Image* image, Buffer* out) {
  (void)image;
  (void)out;
  return log_error("%s: this build has no PNG support. Use pam, ppm or rgba",
                   path);
}

#else

#include <png.h>
#include <setjmp.h>
#include <stdlib.h>

int png_available(void) { return 1; }

/* libpng reports an error through on_error, which must not return. Values
 * needed after the jump live here or in the caller's structures. */
typedef struct {
  const char* path;
  const Buffer* in;
  size_t position;
  Buffer* out;
} Context;

static void on_error(png_structp png, png_const_charp message) {
  const Context* context = png_get_error_ptr(png);
  log_error("%s: PNG: %s", context->path, message);
  png_longjmp(png, 1);
}

/* These concern metadata, which is not used. */
static void on_warning(png_structp png, png_const_charp message) {
  (void)png;
  (void)message;
}

static void read_bytes(png_structp png, png_bytep out, size_t size) {
  Context* context = png_get_io_ptr(png);
  if (size > context->in->size - context->position)
    png_error(png, "file is truncated");
  memcpy(out, context->in->data + context->position, size);
  context->position += size;
}

static void write_bytes(png_structp png, png_bytep data, size_t size) {
  Context* context = png_get_io_ptr(png);
  if (!buffer_append(context->out, data, size)) png_error(png, "out of memory");
}

static void flush_bytes(png_structp png) { (void)png; }

/* Expands every PNG type to RGBA8 without any color conversion. Returns 0 if
 * the image is refused. Leaves through on_error if libpng fails. */
static int read_pixels(png_structp png, png_infop info, const char* path,
                       uint64_t max_pixels, Image* image) {
  png_read_info(png, info);
  const png_uint_32 width = png_get_image_width(png, info);
  const png_uint_32 height = png_get_image_height(png, info);
  if (!check_dimensions(path, width, height, max_pixels)) return 0;
  const int color = png_get_color_type(png, info);
  if (png_get_bit_depth(png, info) == 16) {
    log_note("%s: reducing 16-bit channels to 8 bits", path);
    png_set_scale_16(png);
  }
  png_set_expand(png);
  if (!(color & PNG_COLOR_MASK_COLOR)) png_set_gray_to_rgb(png);
  if (!(color & PNG_COLOR_MASK_ALPHA) &&
      !png_get_valid(png, info, PNG_INFO_tRNS))
    png_set_add_alpha(png, 255, PNG_FILLER_AFTER);
  const int passes = png_set_interlace_handling(png);
  png_read_update_info(png, info);
  if (png_get_rowbytes(png, info) != (size_t)width * 4)
    png_error(png, "unexpected pixel layout");

  image->storage = image->rgba = malloc((size_t)width * height * 4);
  if (!image->rgba) png_error(png, "out of memory");
  image->width = (int)width;
  image->height = (int)height;
  for (int pass = 0; pass < passes; ++pass)
    for (png_uint_32 y = 0; y < height; ++y)
      png_read_row(png, image->rgba + (size_t)y * width * 4, NULL);
  png_read_end(png, NULL);
  return 1;
}

int read_png(const char* path, const Buffer* file, uint64_t max_pixels,
             Image* image) {
  Context context = {.path = path, .in = file};
  png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, &context,
                                           on_error, on_warning);
  png_infop info = png ? png_create_info_struct(png) : NULL;
  if (!info) {
    png_destroy_read_struct(&png, NULL, NULL);
    return log_error("%s: could not initialize libpng", path);
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_read_struct(&png, &info, NULL);
    return 0;
  }
#ifdef PNG_SET_USER_LIMITS_SUPPORTED
  png_set_user_limits(png, QW_MAX_DIMENSION, QW_MAX_DIMENSION);
  png_set_chunk_cache_max(png, 16);
  png_set_chunk_malloc_max(png, 1u << 20);
#endif
  png_set_read_fn(png, &context, read_bytes);
  const int ok = read_pixels(png, info, path, max_pixels, image);
  png_destroy_read_struct(&png, &info, NULL);
  return ok;
}

int encode_png(const char* path, const Image* image, Buffer* out) {
  Context context = {.path = path, .out = out};
  png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, &context,
                                            on_error, on_warning);
  png_infop info = png ? png_create_info_struct(png) : NULL;
  if (!info) {
    png_destroy_write_struct(&png, NULL);
    return log_error("%s: could not initialize libpng", path);
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    return 0;
  }
  png_set_write_fn(png, &context, write_bytes, flush_bytes);
  png_set_IHDR(png, info, (png_uint_32)image->width,
               (png_uint_32)image->height, 8, PNG_COLOR_TYPE_RGB_ALPHA,
               PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
               PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png, info);
  for (int y = 0; y < image->height; ++y)
    png_write_row(png, image->rgba + (size_t)y * (size_t)image->width * 4);
  png_write_end(png, info);
  png_destroy_write_struct(&png, &info);
  return 1;
}

#endif
