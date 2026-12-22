/* Internal interfaces between the lossless and lossy parts of QuickWebP. */
#ifndef QUICKWEBP_VP8_CODEC_H
#define QUICKWEBP_VP8_CODEC_H

#include "native/mem.h"
#include "native/wll.h"

wll_status qw_vp8_encode(wll_mem* mem, int workers, const uint8_t* rgba,
                         int width, int height, size_t stride, int quality,
                         uint8_t** out, size_t* out_size);
wll_status qw_vp8_encode_mode(wll_mem* mem, int workers, const uint8_t* rgba,
                              int width, int height, size_t stride, int quality,
                              int dense, uint8_t** out, size_t* out_size);
wll_status qw_vp8_info(const uint8_t* data, size_t size, int* width,
                       int* height);
wll_status qw_vp8_decode(wll_decoder* dec, wll_mem* mem, int workers,
                         const uint8_t* data, size_t size, uint8_t* rgba,
                         int width, int height, size_t stride);
typedef enum { QW_MASK_DICT, QW_MASK_LOCAL, QW_MASK_NEAR } qw_mask_search;
uint8_t* qw_encode_mask(uint8_t* alpha, int w, int h, int workers,
                        qw_mask_search search, uint32_t* bytes);

/* A compressed ALPH chunk omits the usual five-byte VP8L header.
 * The output holds exactly one alpha byte per pixel, before unfiltering. */
wll_status qw_decode_mask(wll_decoder* dec, int workers, const uint8_t* data,
                          size_t size, uint8_t* mask, int width, int height);

#endif
