#ifndef QUICKWEBP_CONVERT_H
#define QUICKWEBP_CONVERT_H
#include <stddef.h>
#include <stdint.h>
/* Full-resolution Y and A, half-resolution U and V rounded up.
 * All planes are tightly packed. A is needed only if the return is nonzero. */
int qw_import(const uint8_t *rgba, size_t stride, int width, int height,
              int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a);
int qw_import_mapped(const uint8_t *rgba, size_t stride, int width, int height,
                     int workers, uint8_t *y, uint8_t *u, uint8_t *v, uint8_t *a,
                     const uint8_t *table);
#endif
