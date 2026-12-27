/* SPDX-License-Identifier: Apache-2.0
 * Whole-file input and output. */
#ifndef _WIN32
#define _XOPEN_SOURCE 700 /* realpath, fileno */
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#define fileno _fileno
#define isatty _isatty
#define getpid _getpid

/* All paths received from the option parser are UTF-8. */
static wchar_t* wide_path(const char* path) {
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  if (!n) {
    errno = EINVAL;
    return NULL;
  }
  wchar_t* wide = malloc((size_t)n * sizeof(*wide));
  if (!wide) {
    errno = ENOMEM;
    return NULL;
  }
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, n)) {
    free(wide);
    errno = EINVAL;
    return NULL;
  }
  return wide;
}

typedef wchar_t PathChar;
#define open_path(path, mode) _wfopen(path, L##mode)
#define remove_path _wremove
#else
#include <unistd.h>
typedef char PathChar;
#define open_path fopen
#define remove_path remove
#endif

#include "cli.h"

int is_directory(const char* path) {
#ifdef _WIN32
  wchar_t* name = wide_path(path);
  if (!name) return 0;
  DWORD attributes = GetFileAttributesW(name);
  free(name);
  return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
#else
  struct stat info;
  return !stat(path, &info) && S_ISDIR(info.st_mode);
#endif
}

int buffer_append(Buffer* buffer, const void* data, size_t size) {
  if (size > buffer->capacity - buffer->size) {
    size_t capacity = buffer->capacity ? buffer->capacity : 65536;
    while (capacity - buffer->size < size) {
      if (capacity > SIZE_MAX / 2) return 0;
      capacity *= 2;
    }
    uint8_t* grown = realloc(buffer->data, capacity);
    if (!grown) return 0;
    buffer->data = grown;
    buffer->capacity = capacity;
  }
  if (size) memcpy(buffer->data + buffer->size, data, size);
  buffer->size += size;
  return 1;
}

static int is_stdio(const char* path) { return strcmp(path, "-") == 0; }

static void use_binary(FILE* file) {
#ifdef _WIN32
  _setmode(_fileno(file), _O_BINARY);
#else
  (void)file;
#endif
}

const char* read_input(const char* path, size_t limit, Buffer* out) {
  const int standard = is_stdio(path);
  FILE* file = stdin;
  if (standard) {
    if (isatty(fileno(stdin))) {
      log_error("stdin is a terminal. Pipe an image into it");
      return "io";
    }
    use_binary(stdin);
  } else {
#ifdef _WIN32
    wchar_t* wide = wide_path(path);
    if (!wide) {
      log_error("%s: %s", path, strerror(errno));
      return "io";
    }
    file = open_path(wide, "rb");
    free(wide);
#else
    file = open_path(path, "rb");
#endif
    if (!file) {
      log_error("%s: %s", path, strerror(errno));
      return "io";
    }
  }

  const char* error = "memory";
  uint8_t* chunk = malloc(1 << 18);
  if (!chunk) {
    log_error("%s: out of memory", path);
    goto done;
  }
  for (;;) {
    errno = 0;
    const size_t n = fread(chunk, 1, 1 << 18, file);
    if (n > limit - out->size) {
      error = "limit";
      log_error("%s: file is larger than the input limit of %zu MiB%s", path, limit >> 20,
                limit == QW_DEFAULT_MAX_INPUT_BYTES ? "" : ". Raise it with --max-pixels");
      goto done;
    }
    if (!buffer_append(out, chunk, n)) {
      log_error("%s: out of memory", path);
      goto done;
    }
    if (n == 1 << 18) continue;
    if (ferror(file)) {
      error = "io";
      log_error("%s: %s", path, errno ? strerror(errno) : "read error");
      goto done;
    }
    break;
  }
  error = out->size ? NULL : "invalid_data";
  if (error) log_error("%s: file is empty", path);
done:
  free(chunk);
  if (!standard) fclose(file);
  return error;
}

/* Returns 0 or an errno value. Always closes files other than stdout. */
static int write_parts(FILE* file, const void* head, size_t head_size,
                       const void* body, size_t body_size) {
  errno = 0;
  int ok = (!head_size || fwrite(head, 1, head_size, file) == head_size) &&
           (!body_size || fwrite(body, 1, body_size, file) == body_size) &&
           fflush(file) == 0;
  int error = ok ? 0 : errno ? errno : EIO;
  if (file != stdout && fclose(file) != 0 && !error) error = errno ? errno : EIO;
  return error;
}

/* Puts a finished temporary file in place of `path`. */
static int replace_file(const PathChar* temporary, const PathChar* path) {
#ifdef _WIN32
  if (MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING)) return 0;
  return GetLastError() == ERROR_ACCESS_DENIED ? EACCES : EIO;
#else
  return rename(temporary, path) == 0 ? 0 : errno;
#endif
}

/* Writes a sibling of `path`, then renames it, so that a failure leaves the
 * previous file intact. Devices and pipes are written directly. */
static int overwrite(const PathChar* path, int generated,
                     const void* head, size_t head_size,
                     const void* body, size_t body_size) {
#ifdef _WIN32
  if (generated) {
    DWORD attributes = GetFileAttributesW(path);
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return EACCES;
  }
  struct _stat64 info;
  const int exists = _wstat64(path, &info) == 0;
#else
  struct stat info;
  const int exists = (generated ? lstat(path, &info) : stat(path, &info)) == 0;
#endif
  if (exists && (info.st_mode & S_IFMT) != S_IFREG) {
    if (generated) return EACCES;
    FILE* file = open_path(path, "wb");
    return file ? write_parts(file, head, head_size, body, body_size) : errno;
  }

  PathChar* resolved = NULL;
#ifndef _WIN32
  /* Keep a symbolic link and replace the file it points to. */
  if (exists && !generated) {
    resolved = realpath(path, NULL);
    if (!resolved) return errno;
    path = resolved;
  }
#endif
  int error = ENOMEM;
#ifdef _WIN32
  const size_t length = wcslen(path) + 32;
#else
  const size_t length = strlen(path) + 32;
#endif
  PathChar* temporary = malloc(length * sizeof(*temporary));
  if (temporary) {
#ifdef _WIN32
    swprintf(temporary, length, L"%ls.%ld.tmp", path, (long)getpid());
#else
    snprintf(temporary, length, "%s.%ld.tmp", path, (long)getpid());
#endif
    FILE* file = open_path(temporary, "wbx");
    if (!file) {
      error = errno;
    } else {
      error = write_parts(file, head, head_size, body, body_size);
#ifndef _WIN32
      if (!error && exists && chmod(temporary, info.st_mode & 0777) != 0)
        error = errno;
#endif
      if (!error) error = replace_file(temporary, path);
      if (error) remove_path(temporary);
    }
  }
  free(temporary);
  free(resolved);
  return error;
}

int write_output(const char* path, WriteMode force, const void* head,
                 size_t head_size, const void* body, size_t body_size) {
  int error;
  if (is_stdio(path)) {
    if (isatty(fileno(stdout)))
      return log_error(
          "refusing to write image data to a terminal. Redirect stdout or "
          "name a file");
    use_binary(stdout);
    error = write_parts(stdout, head, head_size, body, body_size);
    return error ? log_error("stdout: %s", strerror(error)) : 1;
  }
#ifdef _WIN32
  wchar_t* name = wide_path(path);
  if (!name) return log_error("%s: %s", path, strerror(errno));
#else
  const char* name = path;
#endif
  if (force == REPLACE || force == REPLACE_GENERATED) {
    error = overwrite(name, force == REPLACE_GENERATED, head, head_size, body, body_size);
  } else {
    /* Exclusive creation avoids replacing an existing file. */
    FILE* file = open_path(name, "wbx");
    error = file ? write_parts(file, head, head_size, body, body_size) : errno;
    if (file && error) remove_path(name);
  }
#ifdef _WIN32
  free(name);
#endif
  if (force == CREATE_IMAGE && error == EEXIST)
    return log_error("%s: refusing to replace an input image. Use a .webp output "
                     "or encode --out-dir DIR for multiple files", path);
  if (!force && error == EEXIST)
    return log_error("%s: already exists. Use --force to replace it", path);
  return error ? log_error("%s: %s", path, strerror(error)) : 1;
}
