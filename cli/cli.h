/* SPDX-License-Identifier: Apache-2.0
 * Internal interfaces of the quickwebp command-line tool. */
#ifndef QUICKWEBP_CLI_H
#define QUICKWEBP_CLI_H

#include <stddef.h>
#include <stdint.h>

/* Functions that can fail return 1 on success. On failure they return 0
 * after printing one message to stderr. */

#if defined(__GNUC__)
#define CLI_PRINTF __attribute__((format(printf, 1, 2)))
#else
#define CLI_PRINTF
#endif

/* Prints "quickwebp: MESSAGE" to stderr. log_error() always returns 0. */
int log_error(const char* format, ...) CLI_PRINTF;
void log_note(const char* format, ...) CLI_PRINTF;

/* A growable byte buffer. Release `data` with free(). */
typedef struct {
  uint8_t* data;
  size_t size, capacity;
} Buffer;

/* Returns 0 without a message if memory runs out. */
int buffer_append(Buffer* buffer, const void* data, size_t size);

/* Packed, straight RGBA. `rgba` points into `storage`, which free() releases. */
typedef struct {
  uint8_t* rgba;
  void* storage;
  int width, height;
} Image;

/* files.c: "-" stands for stdin or stdout. */
int read_input(const char* path, size_t limit, Buffer* out);
/* Writes `head`, then `body`. Existing files are only replaced with `force`,
 * and then only once all the bytes are on disk. */
int write_output(const char* path, int force, const void* head,
                 size_t head_size, const void* body, size_t body_size);

/* images.c */
/* Reads an unsigned decimal of exactly `length` digits, at most `max`. */
int parse_number(const char* text, size_t length, uint64_t max,
                 uint64_t* value);
int check_dimensions(const char* path, uint64_t width, uint64_t height,
                     uint64_t max_pixels);
int is_pnm(const Buffer* file);
/* These take over the contents of `file` and set file->data to NULL when the
 * image can use them in place. The caller releases `file` either way. */
int read_raw(const char* path, Buffer* file, int width, int height,
             Image* image);
int read_pnm(const char* path, Buffer* file, uint64_t max_pixels,
             Image* image);

typedef enum { FORMAT_NONE, FORMAT_PNG, FORMAT_PAM, FORMAT_PPM, FORMAT_RGBA } Format;
/* FORMAT_NONE if the name is not known. */
Format format_from_name(const char* name);
/* PPM output overwrites the pixels of `image`. */
int write_image(const char* path, int force, Format format, Image* image);

/* png.c */
int png_available(void);
int is_png(const Buffer* file);
int read_png(const char* path, const Buffer* file, uint64_t max_pixels,
             Image* image);
int encode_png(const char* path, const Image* image, Buffer* out);

#endif
