/* SPDX-License-Identifier: Apache-2.0
 * Use Unicode command line arguments even on a legacy Windows code page. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int quickwebp_main(int argc, char** argv);

int wmain(int argc, wchar_t** args) {
  /* Parsing can reorder argv. Keep its backing strings in one allocation. */
  int status = EXIT_FAILURE;
  size_t bytes = 0;
  char** argv = calloc((size_t)argc + 1, sizeof(*argv));
  char* strings = NULL;
  if (!argv) goto error;
  for (int i = 0; i < argc; ++i) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, args[i], -1,
                                NULL, 0, NULL, NULL);
    if (!n) goto error;
    bytes += (size_t)n;
  }
  strings = malloc(bytes);
  if (!strings) goto error;
  size_t pos = 0;
  for (int i = 0; i < argc; ++i) {
    argv[i] = strings + pos;
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, args[i], -1,
                                argv[i], (int)(bytes - pos), NULL, NULL);
    if (!n) goto error;
    pos += (size_t)n;
  }
  status = quickwebp_main(argc, argv);
  goto done;
error:
  fputs("quickwebp: could not read Unicode arguments\n", stderr);
done:
  free(strings);
  free(argv);
  return status;
}
#endif
