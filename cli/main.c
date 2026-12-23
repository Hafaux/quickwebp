/* SPDX-License-Identifier: Apache-2.0
 * quickwebp: inspect, encode and decode still WebP files. */
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "wll.h"

#define MOST_PIXELS ((uint64_t)WLL_MAX_DIMENSION * WLL_MAX_DIMENSION)
#define DEFAULT_QUALITY 75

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

typedef enum { INFO = 1, ENCODE = 2, DECODE = 4 } Command;
typedef enum { FAST, COMPACT, LOSSY, LOSSY_COMPACT, MODE_COUNT } Mode;

static const char* const mode_names[MODE_COUNT] = {"fast", "compact", "lossy",
                                                   "lossy-compact"};

typedef struct {
  Command command;
  Mode mode;
  int quality; /* -1 if not given */
  int threads;
  uint64_t max_pixels;
  int raw_width, raw_height; /* 0 unless the input is raw RGBA */
  Format format;
  int force, verbose, help;
  char** files; /* the arguments that are not options, moved to the front */
  int file_count;
} Options;

static const struct {
  char letter;
  const char* name;
  int commands;
  int has_value;
} option_table[] = {
    {'m', "mode", ENCODE, 1},
    {'q', "quality", ENCODE, 1},
    {'r', "raw", ENCODE, 1},
    {'o', "format", DECODE, 1},
    {'t', "threads", ENCODE | DECODE, 1},
    {'p', "max-pixels", ENCODE | DECODE, 1},
    {'f', "force", ENCODE | DECODE, 0},
    {'v', "verbose", ENCODE | DECODE, 0},
    {'h', "help", INFO | ENCODE | DECODE, 0},
};
#define OPTION_COUNT (sizeof(option_table) / sizeof(option_table[0]))

static void print_help(void) {
  printf(
      "Usage:\n"
      "  quickwebp encode [options] INPUT OUTPUT.webp\n"
      "  quickwebp decode [options] INPUT.webp OUTPUT\n"
      "  quickwebp info FILE.webp...\n"
      "\n"
      "INPUT and OUTPUT can be - for stdin and stdout.\n"
      "\n"
      "Encode reads %s8-bit binary PAM, PPM and PGM, or raw RGBA:\n"
#ifndef QUICKWEBP_NO_LOSSLESS
      "  -m, --mode MODE       fast (default)  lossless, fastest\n"
      "                        compact         lossless, usually smaller\n"
#else
      "  -m, --mode MODE       required in this lossy-only build\n"
#endif
#ifndef QUICKWEBP_NO_LOSSY
      "                        lossy           fastest for photos\n"
      "                        lossy-compact   photos, usually smaller\n"
      "  -q, --quality N       0 to 100 for the lossy modes (default %d)\n"
#endif
      "  -r, --raw WxH         read INPUT as raw RGBA bytes of this size\n"
      "\n"
      "Decode picks the format from the extension of OUTPUT:\n"
      "  -o, --format FORMAT   %spam, ppm (opaque images only) or rgba\n"
      "\n"
      "Encode and decode:\n"
      "  -t, --threads N       1 to %d, or 0 to choose by image size (default)\n"
      "  -f, --force           replace OUTPUT if it exists\n"
      "  -p, --max-pixels N    refuse larger images (default %zu)\n"
      "  -v, --verbose         print a summary to stderr\n"
      "\n"
      "  -h, --help            show this help\n"
      "      --version         show the version\n",
      png_available() ? "PNG, " : "",
#ifndef QUICKWEBP_NO_LOSSY
      DEFAULT_QUALITY,
#endif
      png_available() ? "png, " : "", WLL_MAX_WORKERS,
      WLL_DEFAULT_MAX_PIXELS);
}

static int parse_size(const char* text, int* width, int* height) {
  uint64_t w, h;
  const char* x = strchr(text, 'x');
  if (!x || !parse_number(text, (size_t)(x - text), WLL_MAX_DIMENSION, &w) ||
      !parse_number(x + 1, strlen(x + 1), WLL_MAX_DIMENSION, &h) || !w || !h)
    return 0;
  *width = (int)w;
  *height = (int)h;
  return 1;
}

static int set_option(Options* options, char letter, const char* value) {
  uint64_t number = 0;
  const size_t length = value ? strlen(value) : 0;
  switch (letter) {
    case 'm':
      for (int i = 0; i < MODE_COUNT; ++i) {
        if (strcmp(value, mode_names[i])) continue;
        options->mode = (Mode)i;
        return 1;
      }
      return log_error("unknown mode '%s'. Choose fast, compact, lossy or "
                       "lossy-compact", value);
    case 'q':
      if (!parse_number(value, length, 100, &number))
        return log_error("--quality must be a whole number from 0 to 100");
      options->quality = (int)number;
      return 1;
    case 'r':
      if (!parse_size(value, &options->raw_width, &options->raw_height))
        return log_error("--raw must look like 640x480, with sides of 1 to %d",
                         WLL_MAX_DIMENSION);
      return 1;
    case 'o':
      options->format = format_from_name(value);
      if (options->format == FORMAT_NONE)
        return log_error("unknown format '%s'. Choose png, pam, ppm or rgba",
                         value);
      return 1;
    case 't':
      if (!parse_number(value, length, WLL_MAX_WORKERS, &number))
        return log_error("--threads must be a whole number from 0 to %d",
                         WLL_MAX_WORKERS);
      options->threads = (int)number;
      return 1;
    case 'p':
      if (!parse_number(value, length, MOST_PIXELS, &number) || !number)
        return log_error("--max-pixels must be a whole number from 1 to %" PRIu64,
                         MOST_PIXELS);
      options->max_pixels = number;
      return 1;
    case 'f': options->force = 1; return 1;
    case 'v': options->verbose = 1; return 1;
    default: options->help = 1; return 1;
  }
}

/* Accepts "--name value", "--name=value" and "-n value". */
static int parse_options(int argc, char** argv, Options* options) {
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
                        : length == 2 && arg[1] == option_table[k].letter)
        break;
    }
    if (k == OPTION_COUNT) return log_error("unknown option '%s'", arg);
    if (!(option_table[k].commands & options->command))
      return log_error("--%s does not apply to this command",
                       option_table[k].name);
    const char* value = equals ? equals + 1 : NULL;
    if (!option_table[k].has_value && value)
      return log_error("--%s does not take a value", option_table[k].name);
    if (option_table[k].has_value && !value) {
      if (++i == argc)
        return log_error("--%s needs a value", option_table[k].name);
      value = argv[i];
    }
    if (!set_option(options, option_table[k].letter, value)) return 0;
  }
  return 1;
}

static int check_options(Options* options) {
  if (options->command == INFO)
    return options->file_count ? 1 : log_error("info needs at least one file");
  if (options->file_count != 2)
    return log_error("expected INPUT and OUTPUT, got %d file name%s",
                     options->file_count, options->file_count == 1 ? "" : "s");
  if (options->command == ENCODE) {
    const int lossy = options->mode == LOSSY || options->mode == LOSSY_COMPACT;
#ifdef QUICKWEBP_NO_LOSSLESS
    if (!lossy)
      return log_error("lossless support disabled. Specify --mode lossy or lossy-compact");
#elif defined(QUICKWEBP_NO_LOSSY)
    if (lossy)
      return log_error("lossy support disabled. Use --mode fast or compact");
#endif
    if (options->quality >= 0 && !lossy)
      return log_error("--quality needs --mode lossy or --mode lossy-compact");
    if (options->quality < 0) options->quality = DEFAULT_QUALITY;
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
    return log_error("this build has no PNG support. Use pam, ppm or rgba");
  return 1;
}

/* ------------------------------------------------------------------------ */
/* Commands */

static const char* describe(wll_status status) {
  switch (status) {
    case WLL_OK: return "no error";
    case WLL_ERR_INVALID_ARG: return "invalid image or settings";
    case WLL_ERR_OUT_OF_MEMORY: return "out of memory";
    case WLL_ERR_INVALID_DATA: return "not a WebP file, or it is damaged";
    case WLL_ERR_UNSUPPORTED:
      return "unsupported WebP file or disabled codec. Animations cannot be read";
    case WLL_ERR_PARTITION:
      return "VP8 partition too large. Try a lower quality or lossless mode";
    case WLL_ERR_DIMENSIONS:
    case WLL_ERR_OUTPUT:
    case WLL_ERR_LIMIT:
      return wll_status_str(status);
  }
  return "unknown codec error";
}

/* No supported format needs more than 8 bytes per pixel, apart from headers
 * and metadata. */
static int read_file(const Options* options, const char* path, Buffer* file) {
  const uint64_t limit = options->max_pixels * 8 + ((uint64_t)64 << 20);
  return read_input(path, limit > SIZE_MAX ? SIZE_MAX : (size_t)limit, file);
}

static int is_webp(const Buffer* file) {
  return file->size >= 12 && !memcmp(file->data, "RIFF", 4) &&
         !memcmp(file->data + 8, "WEBP", 4);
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
    else if (is_png(&file))
      ok = read_png(path, &file, options->max_pixels, image);
    else if (is_pnm(&file))
      ok = read_pnm(path, &file, options->max_pixels, image);
    else if (is_webp(&file))
      log_error("%s: already a WebP file. Decode it first", path);
    else
      log_error("%s: unknown image format. Use %sPAM, PPM or PGM, or give the "
                "size of raw RGBA with --raw",
                path, png_available() ? "PNG, " : "");
  }
  free(file.data);
  return ok;
}

static int run_encode(const Options* options) {
  const char *input = options->files[0], *output = options->files[1];
  Image image = {0};
  uint8_t* webp = NULL;
  size_t size = 0;
  int ok = 0;
  wll_encoder* encoder = NULL;
  if (!load_image(options, input, &image)) goto done;

  const int lossy = options->mode == LOSSY || options->mode == LOSSY_COMPACT;
  if (lossy && (image.width > WLL_LOSSY_MAX_DIMENSION ||
                image.height > WLL_LOSSY_MAX_DIMENSION)) {
    log_error("%s: each side of a lossy image must be at most %d pixels", input,
              WLL_LOSSY_MAX_DIMENSION);
    goto done;
  }
  encoder = wll_encoder_new();
  if (!encoder) {
    log_error("out of memory");
    goto done;
  }
  /* Set both explicitly, whatever the library's defaults are. */
  wll_status status = wll_encoder_set_threads(encoder, options->threads);
  if (status == WLL_OK)
    status = wll_encoder_set_level(encoder, options->mode == COMPACT
                                                ? WLL_LEVEL_COMPACT
                                                : WLL_LEVEL_FAST);
  if (status == WLL_OK) {
    const size_t stride = (size_t)image.width * 4;
    if (options->mode == LOSSY)
      status = wll_encoder_encode_lossy(encoder, image.rgba, image.width,
                                        image.height, stride, options->quality,
                                        &webp, &size);
    else if (options->mode == LOSSY_COMPACT)
      status = wll_encoder_encode_lossy_compact(
          encoder, image.rgba, image.width, image.height, stride,
          options->quality, &webp, &size);
    else
      status = wll_encoder_encode(encoder, image.rgba, image.width,
                                  image.height, stride, &webp, &size);
  }
  if (status != WLL_OK) {
    webp = NULL;
    log_error("%s: %s", input, describe(status));
    goto done;
  }
  ok = write_output(output, options->force, NULL, 0, webp, size);
  if (ok && options->verbose)
    log_note("%s: %dx%d, %s, %zu bytes", output, image.width, image.height,
             mode_names[options->mode], size);
done:
  wll_free(webp);
  if (encoder) wll_encoder_free(encoder);
  free(image.storage);
  return ok;
}

static int run_decode(const Options* options) {
  const char *input = options->files[0], *output = options->files[1];
  Buffer file = {0};
  Image image = {0};
  int ok = 0;
  wll_decoder* decoder = NULL;
  if (!read_file(options, input, &file)) goto done;
  wll_status status =
      wll_get_info(file.data, file.size, &image.width, &image.height);
  if (status != WLL_OK) {
    log_error("%s: %s", input, describe(status));
    goto done;
  }
  if (!check_dimensions(input, (uint64_t)image.width, (uint64_t)image.height,
                        options->max_pixels))
    goto done;
  const size_t stride = (size_t)image.width * 4;
  image.storage = image.rgba = malloc(stride * (size_t)image.height);
  decoder = wll_decoder_new();
  if (!image.rgba || !decoder) {
    log_error("%s: out of memory", input);
    goto done;
  }
  /* The size is already checked. Let the codec's workspace limit grow with
   * the number of pixels that the user allows. */
  size_t workspace = (size_t)options->max_pixels * 16;
  if (workspace < WLL_DEFAULT_MAX_WORKSPACE_BYTES)
    workspace = WLL_DEFAULT_MAX_WORKSPACE_BYTES;
  status = wll_decoder_set_limits(decoder, (size_t)options->max_pixels,
                                  SIZE_MAX, workspace);
  if (status == WLL_OK)
    status = wll_decoder_set_threads(decoder, options->threads);
  if (status == WLL_OK)
    status = wll_decoder_decode(decoder, file.data, file.size, image.rgba,
                                image.width, image.height, stride);
  if (status != WLL_OK) {
    log_error("%s: %s", input,
              status == WLL_ERR_LIMIT
                  ? "decoding needs more memory than --max-pixels allows"
                  : describe(status));
    goto done;
  }
  ok = write_image(output, options->force, options->format, &image);
  if (ok && options->verbose)
    log_note("%s: %dx%d", output, image.width, image.height);
done:
  if (decoder) wll_decoder_free(decoder);
  free(image.storage);
  free(file.data);
  return ok;
}

/* Finds the kind of image in a file that wll_get_info() has accepted. */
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
    if (!memcmp(p, "ALPH", 4)) *alpha = 1;
    else if (memcmp(p, "VP8X", 4) && !is_webp(file)) break;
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

static int run_info(const Options* options) {
  int all = 1;
  for (int i = 0; i < options->file_count; ++i) {
    const char* path = options->files[i];
    Buffer file = {0};
    int width, height, lossless, alpha;
    int ok = read_file(options, path, &file);
    if (ok) {
      const wll_status status =
          wll_get_info(file.data, file.size, &width, &height);
      ok = status == WLL_OK || log_error("%s: %s", path, describe(status));
    }
    if (ok) {
      inspect(&file, &lossless, &alpha);
      printf("%s: %dx%d, %s, %s, %zu bytes\n", path, width, height,
             lossless ? "lossless" : "lossy", alpha ? "alpha" : "opaque",
             file.size);
    }
    free(file.data);
    all &= ok;
  }
  return all;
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
    printf("quickwebp %s (PNG %s)\n", QUICKWEBP_VERSION,
           png_available() ? "enabled" : "disabled");
    return finish_stdout(1) ? EXIT_SUCCESS : EXIT_FAILURE;
  }

  Options options = {.quality = -1, .max_pixels = WLL_DEFAULT_MAX_PIXELS};
  if (!strcmp(name, "info")) {
    options.command = INFO;
    options.max_pixels = MOST_PIXELS; /* info never allocates pixels */
  }
  else if (!strcmp(name, "encode")) options.command = ENCODE;
  else if (!strcmp(name, "decode")) options.command = DECODE;
  else if (*name) log_error("unknown command '%s'", name);
  else log_error("choose a command: encode, decode or info");

  int usable = options.command && parse_options(argc - 2, argv + 2, &options);
  if (usable && options.help) {
    print_help();
    return finish_stdout(1) ? EXIT_SUCCESS : EXIT_FAILURE;
  }
  if (!usable || !check_options(&options)) {
    fputs("Run 'quickwebp --help' for usage.\n", stderr);
    return EXIT_USAGE;
  }
  const int ok = options.command == INFO     ? run_info(&options)
                 : options.command == ENCODE ? run_encode(&options)
                                             : run_decode(&options);
  return finish_stdout(ok) ? EXIT_SUCCESS : EXIT_FAILURE;
}
