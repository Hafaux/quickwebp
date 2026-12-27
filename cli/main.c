/* SPDX-License-Identifier: Apache-2.0
 * quickwebp: inspect, encode and decode WebP files. */
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

#define MOST_PIXELS ((uint64_t)QW_MAX_DIMENSION * QW_MAX_DIMENSION)

enum { EXIT_USAGE = 2 };

static void print_message(const char* format, va_list args) {
  fputs("quickwebp: ", stderr);
  vfprintf(stderr, format, args);
  fputc('\n', stderr);
}

int log_error(const char* format, ...) {
  va_list args;
  va_start(args, format);
  print_message(format, args);
  va_end(args);
  return 0;
}

void log_note(const char* format, ...) {
  va_list args;
  va_start(args, format);
  print_message(format, args);
  va_end(args);
}

/* ------------------------------------------------------------------------ */
/* Command line */

typedef enum { INFO = 1, ENCODE = 2, DECODE = 4, ANIMATE = 8 } Command;

typedef struct {
  Command command;
  qw_encode_options encoding;
  int threads;
  uint64_t max_pixels;
  int raw_width, raw_height; /* 0 unless the input is raw RGBA */
  Format format;
  WriteMode force;
  int verbose, help, quality_set, json;
  const char* out_dir;
  char** files; /* the arguments that are not options, moved to the front */
  int file_count;
  int loops, frame;
  const char* durations;
} Options;

enum { OPT_OUT_DIR = 256, OPT_JSON };

static const struct {
  int key;
  const char* name;
  int commands;
  int has_value;
} option_table[] = {
    {OPT_JSON, "json", INFO, 0},
    {OPT_OUT_DIR, "out-dir", ENCODE, 1},
    {'d', "duration", ANIMATE, 1},
    {'L', "loop", ANIMATE, 1},
    {'n', "frame", DECODE, 1},
    {'l', "lossless", ENCODE | ANIMATE, 0},
    {'e', "effort", ENCODE | ANIMATE, 1},
    {'q', "quality", ENCODE | ANIMATE, 1},
    {'r', "raw", ENCODE | ANIMATE, 1},
    {'o', "format", DECODE, 1},
    {'t', "threads", ENCODE | ANIMATE | DECODE, 1},
    {'p', "max-pixels", ENCODE | ANIMATE | DECODE, 1},
    {'f', "force", ENCODE | ANIMATE | DECODE, 0},
    {'v', "verbose", ENCODE | ANIMATE | DECODE, 0},
    {'h', "help", INFO | ENCODE | ANIMATE | DECODE, 0},
};
#define OPTION_COUNT (sizeof(option_table) / sizeof(option_table[0]))

static void print_help(void) {
  printf(
      "Usage:\n"
      "  quickwebp [options] IMAGE\n"
      "  quickwebp encode [options] INPUT [OUTPUT.webp]\n"
      "  quickwebp encode [options] --out-dir DIR INPUT...\n"
      "  quickwebp animate [options] FRAME... OUTPUT.webp\n"
      "  quickwebp decode [options] INPUT.webp [OUTPUT]\n"
      "  quickwebp info [--json] FILE.webp...\n"
      "\n"
      "A single image becomes .webp. WebP input defaults to .png.\n"
      "Use --out-dir with an existing directory for batch encoding.\n"
      "Use info --json for one result per input in a JSON array.\n"
      "INPUT and OUTPUT can be - for stdin and stdout.\n"
      "\n"
      "Encode reads %s%s8-bit binary PAM, PPM and PGM, or raw RGBA:\n"
#ifndef QUICKWEBP_NO_LOSSLESS
      "  -l, --lossless        preserve every RGBA byte\n"
#endif
#ifndef QUICKWEBP_NO_LOSSY
      "  -q, --quality N       lossy color quality, 0 to 100 (default %d)\n"
#endif
      "  -e, --effort N        0, 1 (default)"
#ifndef QUICKWEBP_NO_LOSSLESS
      ", 2 lossless only"
#endif
      "\n"
      "  -r, --raw WxH         read INPUT as raw RGBA bytes of this size\n"
      "\n"
      "Animate accepts encode options and equal-sized inputs, including still WebP:\n"
      "  -d, --duration MS     one value (default 100) or a comma-separated list\n"
      "  -L, --loop N          loop count, 0 to 65535 (default 0, forever)\n"
      "\n"
      "Decode picks the format from the extension of OUTPUT:\n"
      "  -n, --frame N         extract displayed frame N, starting at 1\n"
      "  -o, --format FORMAT   %spam, ppm (opaque images only) or rgba\n"
      "\n"
      "Encode, animate and decode:\n"
      "  -t, --threads N       1 to %d, or 0 to choose by image size (default)\n"
      "  -f, --force           replace OUTPUT if it exists\n"
      "  -p, --max-pixels N    refuse larger images (default %zu)\n"
      "  -v, --verbose         print a summary to stderr\n"
      "\n"
      "  -h, --help            show this help\n"
      "      --version         show the version\n",
      png_available() ? "PNG, " : "", jpeg_available() ? "JPEG, " : "",
#ifndef QUICKWEBP_NO_LOSSY
      ((qw_encode_options)QW_ENCODE_OPTIONS_INIT).quality,
#endif
      png_available() ? "png, " : "", QW_MAX_WORKERS,
      QW_DEFAULT_MAX_PIXELS);
}

static int parse_size(const char* text, int* width, int* height) {
  uint64_t w, h;
  const char* x = strchr(text, 'x');
  if (!x || !parse_number(text, (size_t)(x - text), QW_MAX_DIMENSION, &w) ||
      !parse_number(x + 1, strlen(x + 1), QW_MAX_DIMENSION, &h) || !w || !h)
    return 0;
  *width = (int)w;
  *height = (int)h;
  return 1;
}

static int set_option(Options* options, int key, const char* value) {
  uint64_t number = 0;
  const size_t length = value ? strlen(value) : 0;
  switch (key) {
    case OPT_JSON: options->json = 1; return 1;
    case OPT_OUT_DIR: options->out_dir = value; return 1;
    case 'd': options->durations = value; return 1;
    case 'L':
      if (!parse_number(value, length, 65535, &number))
        return log_error("--loop must be between 0 and 65535");
      options->loops = (int)number;
      return 1;
    case 'n':
      if (!parse_number(value, length, QW_DEFAULT_MAX_FRAMES, &number) || !number)
        return log_error("--frame must be a positive frame number");
      options->frame = (int)number;
      return 1;
    case 'l':
      options->encoding.lossless = 1;
      return 1;
    case 'e':
      if (!parse_number(value, length, 2, &number))
        return log_error("--effort must be 0, 1 or 2");
      options->encoding.effort = (int)number;
      return 1;
    case 'q':
      if (!parse_number(value, length, 100, &number))
        return log_error("--quality must be a whole number from 0 to 100");
      options->encoding.quality = (int)number;
      options->quality_set = 1;
      return 1;
    case 'r':
      if (!parse_size(value, &options->raw_width, &options->raw_height))
        return log_error("--raw must look like 640x480, with sides of 1 to %d",
                         QW_MAX_DIMENSION);
      return 1;
    case 'o':
      options->format = format_from_name(value);
      if (options->format == FORMAT_NONE)
        return log_error("unknown format '%s'. Choose png, pam, ppm or rgba",
                         value);
      return 1;
    case 't':
      if (!parse_number(value, length, QW_MAX_WORKERS, &number))
        return log_error("--threads must be a whole number from 0 to %d",
                         QW_MAX_WORKERS);
      options->threads = (int)number;
      return 1;
    case 'p':
      if (!parse_number(value, length, MOST_PIXELS, &number) || !number)
        return log_error("--max-pixels must be a whole number from 1 to %" PRIu64,
                         MOST_PIXELS);
      options->max_pixels = number;
      return 1;
    case 'f': options->force = REPLACE; return 1;
    case 'v': options->verbose = 1; return 1;
    default: options->help = 1; return 1;
  }
}

/* A shortcut may put options before the file that selects the command. */
static int parse_options(int argc, char** argv, Options* options) {
  int used[OPTION_COUNT] = {0};
  options->files = argv;
  int only_files = 0;
  for (int i = 0; i < argc; ++i) {
    char* arg = argv[i];
    if (only_files || arg[0] != '-' || !arg[1]) {
      options->files[options->file_count++] = arg;
      continue;
    }
    if (!strcmp(arg, "--")) {
      only_files = 1;
      continue;
    }
    const char* equals = arg[1] == '-' ? strchr(arg, '=') : NULL;
    const size_t length = equals ? (size_t)(equals - arg) : strlen(arg);
    size_t k = 0;
    for (; k < OPTION_COUNT; ++k) {
      const char* name = option_table[k].name;
      if (arg[1] == '-' ? length == strlen(name) + 2 &&
                              !memcmp(arg + 2, name, length - 2)
                        : arg[1] == option_table[k].key && (length == 2 || option_table[k].has_value))
        break;
    }
    if (k == OPTION_COUNT) return log_error("unknown option '%s'", arg);
    used[k] = 1;
    const char* value = equals ? equals + 1 : NULL;
    if (arg[1] != '-' && arg[2]) value = arg + 2;
    if ((options->command & (ENCODE | ANIMATE)) && option_table[k].key == 'o')
      return log_error("-o selects the decode format. Put the output path last");
    if (!option_table[k].has_value && value)
      return log_error("--%s does not take a value", option_table[k].name);
    if (option_table[k].has_value && !value) {
      if (++i == argc)
        return log_error("--%s needs a value", option_table[k].name);
      value = argv[i];
    }
    if (!set_option(options, option_table[k].key, value)) return 0;
  }
  if (options->help) return 1;
  if (!options->command) {
    if (options->out_dir)
      return log_error("use encode --out-dir DIR INPUT... for batch encoding");
    if (options->file_count != 1)
      return log_error("expected one image. Use encode or decode for an explicit output");
    InputKind kind = input_kind(options->files[0]);
    if (kind == UNKNOWN_INPUT)
      return log_error("%s: specify encode or decode and an output path", options->files[0]);
    options->command = kind == WEBP_INPUT ? DECODE : ENCODE;
  }
  for (size_t k = 0; k < OPTION_COUNT; ++k) {
    if (used[k] && !(option_table[k].commands & options->command))
      return log_error("--%s does not apply to this command", option_table[k].name);
  }
  return 1;
}

static int check_options(Options* options) {
  if (options->command == INFO)
    return options->file_count ? 1 : log_error("info needs at least one file");
  if (options->command == ANIMATE) {
    if (options->file_count < 2) return log_error("animate needs frames and an output path");
    if (options->file_count - 1 > QW_DEFAULT_MAX_FRAMES)
      return log_error("too many frames (maximum %d)", QW_DEFAULT_MAX_FRAMES);
    if (options->durations) {
      int count = 0;
      const char* text = options->durations;
      for (;;) {
        const char* comma = strchr(text, ',');
        uint64_t ms;
        if (!parse_number(text, comma ? (size_t)(comma - text) : strlen(text), 0xffffff, &ms))
          return log_error("--duration values must be between 0 and 16777215 ms");
        ++count;
        if (!comma) break;
        text = comma + 1;
      }
      if (count != 1 && count != options->file_count - 1)
        return log_error("--duration needs one value in milliseconds or one per frame");
    }
  } else if (options->out_dir) {
    if (!options->file_count || options->raw_width)
      return log_error("--out-dir needs one or more named image inputs");
    if (!is_directory(options->out_dir))
      return log_error("%s: expected an existing output directory", options->out_dir);
    for (int i = 0; i < options->file_count; ++i)
      if (input_kind(options->files[i]) != IMAGE_INPUT)
        return log_error("%s: expected an image filename for batch encoding", options->files[i]);
  } else if (options->file_count == 1) {
    InputKind kind = options->command == ENCODE ? IMAGE_INPUT : WEBP_INPUT;
    if (options->raw_width || options->format == FORMAT_RGBA ||
        input_kind(options->files[0]) != kind)
      return log_error("specify both INPUT and OUTPUT for this format");
    if (options->command == DECODE && !options->format) options->format = FORMAT_PNG;
  } else if (options->file_count != 2)
    return log_error("expected INPUT and OUTPUT. For batch encoding use --out-dir DIR");
  if (options->command == ENCODE || options->command == ANIMATE) {
#ifdef QUICKWEBP_NO_LOSSLESS
    if (options->encoding.lossless)
      return log_error("lossless support disabled in this build");
#endif
    if (options->encoding.lossless && options->quality_set)
      log_note("--quality is ignored with --lossless");
    if (!options->encoding.lossless && options->encoding.effort > 1)
      return log_error("--effort 2 requires --lossless");
    return 1;
  }
  if (options->format == FORMAT_NONE) {
    const char* path = options->files[1];
    if (!strcmp(path, "-"))
      return log_error("choose the format for stdout with --format");
    const char* dot = strrchr(path, '.');
    if (dot) options->format = format_from_name(dot + 1);
    if (options->format == FORMAT_NONE)
      return log_error("%s: unknown extension. Choose a format with --format",
                       path);
  }
  if (options->format == FORMAT_PNG && !png_available())
    return log_error("this build has no PNG support. Try decode --format pam INPUT.webp");
  return 1;
}

/* ------------------------------------------------------------------------ */
/* Commands */

const char* describe(qw_status status) {
  switch (status) {
    case QW_OK: return "no error";
    case QW_ERR_INVALID_ARG: return "invalid image or settings";
    case QW_ERR_OUT_OF_MEMORY: return "out of memory";
    case QW_ERR_INVALID_DATA: return "not a WebP file, or it is damaged";
    case QW_ERR_UNSUPPORTED:
      return "unsupported WebP file or disabled codec. Use decode --frame N for animations";
    case QW_ERR_PARTITION:
      return "VP8 partition too large. Try a lower quality or --lossless";
    case QW_ERR_DIMENSIONS:
    case QW_ERR_OUTPUT:
    case QW_ERR_LIMIT:
      return qw_status_str(status);
  }
  return "unknown codec error";
}

/* No supported format needs more than 8 bytes per pixel, apart from headers
 * and metadata. */
static int read_file(const Options* options, const char* path, Buffer* file) {
  const uint64_t limit = options->max_pixels * 8 + ((uint64_t)64 << 20);
  if (options->command == DECODE && limit > QW_DEFAULT_MAX_INPUT_BYTES)
    return read_input(path, QW_DEFAULT_MAX_INPUT_BYTES, file) == NULL;
  return read_input(path, limit > SIZE_MAX ? SIZE_MAX : (size_t)limit, file) == NULL;
}

/* --max-pixels checks the size. Let the workspace grow with it. */
static size_t decoder_workspace(const Options* options, size_t bytes_per_pixel) {
  const uint64_t bytes = options->max_pixels * bytes_per_pixel;
  if (bytes <= QW_DEFAULT_MAX_WORKSPACE_BYTES) return QW_DEFAULT_MAX_WORKSPACE_BYTES;
  return bytes > SIZE_MAX ? SIZE_MAX : (size_t)bytes;
}

/* Only one canvas is in memory at a time, so any number of pixels in total is fine. */
static qw_anim_limits animation_limits(const Options* options) {
  qw_anim_limits limits = QW_ANIM_LIMITS_INIT;
  limits.pixels = (size_t)options->max_pixels;
  limits.total_pixels = SIZE_MAX;
  /* The workspace also holds a decoded frame. */
  limits.workspace_bytes = decoder_workspace(options, 20);
  return limits;
}

int is_webp(const Buffer* file) {
  return file->size >= 12 && !memcmp(file->data, "RIFF", 4) &&
         !memcmp(file->data + 8, "WEBP", 4);
}

static int load_webp(const Options* options, const char* path, const Buffer* file, Image* image) {
  qw_decoder* decoder = qw_decoder_new();
  if (!decoder) return log_error("out of memory");
  qw_decoder_set_limits(decoder, options->max_pixels, QW_DEFAULT_MAX_INPUT_BYTES,
                        decoder_workspace(options, 16));
  qw_decoder_set_threads(decoder, options->threads);
  qw_status status = qw_decoder_check(decoder, file->data, file->size, &image->width,
                                      &image->height);
  if (!status) {
    size_t stride = 4u * image->width;
    image->storage = image->rgba = malloc(stride * image->height);
    status = image->storage ? qw_decoder_decode(decoder, file->data, file->size, image->rgba,
                                                image->width, image->height, stride)
                            : QW_ERR_OUT_OF_MEMORY;
  }
  qw_decoder_free(decoder);
  return status == QW_OK || log_error("%s: %s", path, describe(status));
}

static int load_image(const Options* options, const char* path, Image* image) {
  Buffer file = {0};
  int ok = 0;
  /* Check the requested size before reading the file. */
  if (options->raw_width &&
      !check_dimensions(path, (uint64_t)options->raw_width,
                        (uint64_t)options->raw_height, options->max_pixels))
    return 0;
  if (read_file(options, path, &file)) {
    if (options->raw_width)
      ok = read_raw(path, &file, options->raw_width, options->raw_height, image);
    else if (is_jpeg(&file))
      ok = read_jpeg(path, &file, options->max_pixels, image);
    else if (is_png(&file))
      ok = read_png(path, &file, options->max_pixels, image);
    else if (is_pnm(&file))
      ok = read_pnm(path, &file, options->max_pixels, image);
    else if (options->command == ANIMATE && is_webp(&file))
      ok = load_webp(options, path, &file, image);
    else if (is_webp(&file))
      log_error("%s: already a WebP file. Decode it first", path);
    else
      log_error("%s: unknown image format. Use %s%sPAM, PPM or PGM, or give the "
                "size of raw RGBA with --raw",
                path, png_available() ? "PNG, " : "", jpeg_available() ? "JPEG, " : "");
  }
  free(file.data);
  return ok;
}

static int write_webp(const Options* options, const char* output,
                      const uint8_t* webp, size_t size) {
  /* A two-file glob without --out-dir must never overwrite its second input. */
  WriteMode mode = input_kind(output) == IMAGE_INPUT ? CREATE_IMAGE : options->force;
  return write_output(output, mode, NULL, 0, webp, size);
}

static int run_encode(const Options* options, const char* input, const char* output) {
  Image image = {0};
  uint8_t* webp = NULL;
  size_t size = 0;
  int ok = 0;
  qw_encoder* encoder = NULL;
  if (!load_image(options, input, &image)) goto done;

  const int lossy = !options->encoding.lossless;
  if (lossy && (image.width > QW_LOSSY_MAX_DIMENSION ||
                image.height > QW_LOSSY_MAX_DIMENSION)) {
    log_error("%s: each side of a lossy image must be at most %d pixels", input,
              QW_LOSSY_MAX_DIMENSION);
    goto done;
  }
  encoder = qw_encoder_new();
  if (!encoder) {
    log_error("out of memory");
    goto done;
  }
  qw_status status = qw_encoder_set_threads(encoder, options->threads);
  if (status == QW_OK)
    status = qw_encoder_encode(encoder, image.rgba, image.width, image.height,
                                (size_t)image.width * 4, &options->encoding,
                                &webp, &size);
  if (status != QW_OK) {
    webp = NULL;
    log_error("%s: %s", input, describe(status));
    goto done;
  }
  ok = write_webp(options, output, webp, size);
  if (ok && options->verbose)
    log_note("%s: %dx%d, %s, %zu bytes", output, image.width, image.height,
             lossy ? "lossy" : "lossless", size);
done:
  qw_free(webp);
  if (encoder) qw_encoder_free(encoder);
  free(image.storage);
  return ok;
}

static int run_batch(Options* options) {
  const size_t count = (size_t)options->file_count;
  char** outputs = calloc(count, sizeof(*outputs));
  if (!outputs) {
    log_error("out of memory");
    return EXIT_FAILURE;
  }
  int result = EXIT_FAILURE;
  for (size_t i = 0; i < count; ++i) {
    outputs[i] = output_name(options->files[i], options->out_dir, ".webp");
    if (!outputs[i]) {
      log_error("out of memory");
      goto done;
    }
  }
  if (!unique_outputs(outputs, count)) {
    result = EXIT_USAGE;
    goto done;
  }
  result = EXIT_SUCCESS;
  if (options->force) options->force = REPLACE_GENERATED;
  for (size_t i = 0; i < count; ++i)
    if (!run_encode(options, options->files[i], outputs[i])) result = EXIT_FAILURE;
done:
  for (size_t i = 0; i < count; ++i) free(outputs[i]);
  free(outputs);
  return result;
}

static int run_animate(const Options* options) {
  const int count = options->file_count - 1;
  const char* output = options->files[count];
  const char* durations = options->durations ? options->durations : "100";
  const qw_anim_limits limits = animation_limits(options);
  qw_anim_encoder* encoder = NULL;
  int width = 0, height = 0, ok = 0;
  uint8_t* webp = NULL;
  size_t size = 0;
  for (int i = 0; i < count; ++i) {
    const char* path = options->files[i];
    const char* comma = strchr(durations, ',');
    uint64_t ms = 0;
    parse_number(durations, comma ? (size_t)(comma - durations) : strlen(durations),
                 0xffffff, &ms);
    if (comma) durations = comma + 1;
    Image image = {0};
    if (!load_image(options, path, &image)) {
      free(image.storage);
      goto done;
    }
    qw_status status = QW_OK;
    if (!i) {
      width = image.width;
      height = image.height;
      status = qw_anim_encoder_new(width, height, options->loops, 0, &limits, &encoder);
      if (!status) status = qw_anim_encoder_set_threads(encoder, options->threads);
    }
    if (width != image.width || height != image.height) {
      free(image.storage);
      log_error("%s: expected a %dx%d frame", path, width, height);
      goto done;
    }
    if (!status)
      status = qw_anim_encoder_add(encoder, image.rgba, 4u * width, (int)ms, &options->encoding);
    free(image.storage);
    if (status) {
      log_error("%s: %s", path, describe(status));
      goto done;
    }
  }
  qw_status status = qw_anim_encoder_assemble(encoder, &webp, &size);
  if (status) log_error("%s: %s", output, describe(status));
  else ok = write_webp(options, output, webp, size);
  if (ok && options->verbose)
    log_note("%s: %dx%d, %d frames, %zu bytes", output, width, height, count, size);
done:
  qw_free(webp);
  qw_anim_encoder_free(encoder);
  return ok;
}

static int extract(const Options* options, const Buffer* file) {
  qw_animation* animation = NULL;
  const qw_anim_limits limits = animation_limits(options);
  qw_status status = qw_animation_open(file->data, file->size, &limits, &animation);
  const qw_anim_info* info = qw_animation_info(animation);
  int ok = 0;
  if (!status && (size_t)options->frame > info->frame_count) {
    log_error("requested frame %d, file has %zu", options->frame, info->frame_count);
    goto done;
  }
  const uint8_t* pixels = NULL;
  if (!status) status = qw_animation_set_threads(animation, options->threads);
  for (int i = 0; !status && i < options->frame; ++i)
    status = qw_animation_next(animation, &pixels, NULL);
  if (status) log_error("%s: %s", options->files[0], describe(status));
  else {
    /* PPM conversion may compact this canvas in place. It is discarded next. */
    Image image = {(uint8_t*)pixels, NULL, info->width, info->height};
    ok = write_image(options->files[1], options->force, options->format, &image);
    if (ok && options->verbose)
      log_note("frame %d of %zu, %d ms, loop count %d", options->frame, info->frame_count,
               qw_animation_frame(animation, options->frame - 1)->duration_ms, info->loop_count);
  }
done:
  qw_animation_free(animation);
  return ok;
}

static int run_decode(const Options* options) {
  const char *input = options->files[0], *output = options->files[1];
  Buffer file = {0};
  Image image = {0};
  int ok = 0;
  qw_decoder* decoder = NULL;
  if (!read_file(options, input, &file)) goto done;
  if (options->frame) {
    ok = extract(options, &file);
    goto done;
  }
  qw_status status =
      qw_get_info(file.data, file.size, &image.width, &image.height);
  if (status != QW_OK) {
    log_error("%s: %s", input, describe(status));
    goto done;
  }
  if (!check_dimensions(input, (uint64_t)image.width, (uint64_t)image.height,
                        options->max_pixels))
    goto done;
  decoder = qw_decoder_new();
  if (!decoder) {
    log_error("%s: out of memory", input);
    goto done;
  }
  status = qw_decoder_set_limits(decoder, (size_t)options->max_pixels,
                                  QW_DEFAULT_MAX_INPUT_BYTES,
                                  decoder_workspace(options, 16));
  if (status == QW_OK)
    status = qw_decoder_set_threads(decoder, options->threads);
  /* A damaged file fails here, before the memory for its pixels. */
  if (status == QW_OK)
    status = qw_decoder_check(decoder, file.data, file.size, &image.width, &image.height);
  const size_t stride = (size_t)image.width * 4;
  if (status == QW_OK) {
    image.storage = image.rgba = malloc(stride * (size_t)image.height);
    status = image.rgba ? qw_decoder_decode(decoder, file.data, file.size, image.rgba,
                                            image.width, image.height, stride)
                        : QW_ERR_OUT_OF_MEMORY;
  }
  if (status != QW_OK) {
    log_error("%s: %s", input,
              status == QW_ERR_LIMIT
                  ? "decoding needs more memory than --max-pixels allows"
                  : describe(status));
    goto done;
  }
  ok = write_image(output, options->force, options->format, &image);
  if (ok && options->verbose)
    log_note("%s: %dx%d", output, image.width, image.height);
done:
  if (decoder) qw_decoder_free(decoder);
  free(image.storage);
  free(file.data);
  return ok;
}

/* Text on stdout can also fail, for example on a full disk. */
static int finish_stdout(int ok) {
  errno = 0;
  if (fflush(stdout) == 0 && !ferror(stdout)) return ok;
  if (!ok) return 0;
  return log_error("stdout: %s", errno ? strerror(errno) : "write error");
}

#ifdef _WIN32
int quickwebp_main(int argc, char** argv) {
#else
int main(int argc, char** argv) {
#endif
  const char* name = argc > 1 ? argv[1] : "";
  if (!strcmp(name, "--help") || !strcmp(name, "-h") || !strcmp(name, "help")) {
    print_help();
    return finish_stdout(1) ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (!strcmp(name, "--version")) {
    printf("quickwebp %s (PNG %s, JPEG %s)\n", QUICKWEBP_VERSION,
           png_available() ? "enabled" : "disabled", jpeg_available() ? "enabled" : "disabled");
    return finish_stdout(1) ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  Options options = {.encoding = QW_ENCODE_OPTIONS_INIT,
                     .max_pixels = QW_DEFAULT_MAX_PIXELS};
#ifdef QUICKWEBP_NO_LOSSY
  options.encoding.lossless = 1;
#endif
  if (!strcmp(name, "info")) options.command = INFO;
  else if (!strcmp(name, "encode")) options.command = ENCODE;
  else if (!strcmp(name, "animate")) options.command = ANIMATE;
  else if (!strcmp(name, "decode")) options.command = DECODE;

  const int start = options.command ? 2 : 1;
  int usable = parse_options(argc - start, argv + start, &options);
  if (usable && options.help) {
    print_help();
    return finish_stdout(1) ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (!usable || !check_options(&options)) {
    fputs("Run 'quickwebp --help' for usage.\n", stderr);
    return EXIT_USAGE;
  }
  if (options.out_dir) return run_batch(&options);

  char* generated = NULL;
  char* pair[2];
  if (options.file_count == 1 && options.command != INFO) {
    const char* suffix = options.command == ENCODE ? ".webp"
                         : options.format == FORMAT_PAM ? ".pam"
                         : options.format == FORMAT_PPM ? ".ppm" : ".png";
    pair[0] = options.files[0];
    generated = pair[1] = output_name(pair[0], NULL, suffix);
    if (!generated) {
      log_error("out of memory");
      return EXIT_FAILURE;
    }
    options.files = pair;
    options.file_count = 2;
    if (options.force) options.force = REPLACE_GENERATED;
  }
  int ok;
  switch (options.command) {
    case INFO: ok = run_info(options.files, options.file_count, options.json); break;
    case ANIMATE: ok = run_animate(&options); break;
    case ENCODE: ok = run_encode(&options, options.files[0], options.files[1]); break;
    case DECODE: ok = run_decode(&options); break;
    default: ok = 0; break;
  }
  free(generated);
  return finish_stdout(ok) ? EXIT_SUCCESS : EXIT_FAILURE;
}
