/* SPDX-License-Identifier: Apache-2.0 */
/* VP8L image writer. Bitstream syntax follows RFC 9649, section 3.
 * Fixed strip boundaries keep worker scheduling out of the byte stream.
 * Each strip owns residuals, a list of exceptions to literal coding, and
 * the counts needed to assign exact bit positions before parallel output. */
#ifndef QUICKWEBP_NO_LOSSLESS
#include "write_compact.h"

qw_status qw_vp8l_write(qw_workspace *mem, int workers, int level, const uint8_t *rgba, int width,
                         int height, size_t stride, uint8_t **out, size_t *out_size) {
  uint32_t first_pixel = read_pixel(rgba);
  if (one_colour(rgba, width, height, stride, first_pixel)) {
    *out = solid(mem, width, height, first_pixel, 0, out_size);
    return *out ? QW_OK : QW_ERR_OUT_OF_MEMORY;
  }
  const int success = compact(mem, workers, level, rgba, width, height, stride, out, out_size);
  return success ? QW_OK : QW_ERR_OUT_OF_MEMORY;
}

#endif

#ifndef QUICKWEBP_NO_LOSSY
#include "write_mask.h"
#endif
