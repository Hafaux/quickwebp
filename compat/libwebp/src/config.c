/* SPDX-License-Identifier: Apache-2.0 */
/* WebPConfig. The preset values are part of the observable interface. */
#include <string.h>

#include "compat.h"

int WebPConfigInitInternal(WebPConfig *c, WebPPreset preset, float quality, int version) {
  if (WEBP_ABI_IS_INCOMPATIBLE(version, WEBP_ENCODER_ABI_VERSION) || !c) return 0;
  *c = (WebPConfig){.quality = quality,
                    .method = 4,
                    .segments = 4,
                    .sns_strength = 50,
                    .filter_strength = 60,
                    .filter_type = 1,
                    .alpha_compression = 1,
                    .alpha_filtering = 1,
                    .alpha_quality = 100,
                    .pass = 1,
                    .near_lossless = 100,
                    .qmax = 100};
  switch (preset) {
    case WEBP_PRESET_PICTURE:
      c->sns_strength = 80;
      c->filter_strength = 35;
      c->filter_sharpness = 4;
      break;
    case WEBP_PRESET_PHOTO:
      c->sns_strength = 80;
      c->filter_strength = 30;
      c->filter_sharpness = 3;
      c->preprocessing = 2;
      break;
    case WEBP_PRESET_DRAWING:
      c->sns_strength = 25;
      c->filter_strength = 10;
      c->filter_sharpness = 6;
      break;
    case WEBP_PRESET_ICON:
      c->sns_strength = 0;
      c->filter_strength = 0;
      break;
    case WEBP_PRESET_TEXT:
      c->sns_strength = 0;
      c->filter_strength = 0;
      c->segments = 2;
      break;
    default: break;
  }
  return WebPValidateConfig(c);
}

int WebPConfigLosslessPreset(WebPConfig *c, int level) {
  static const uint8_t presets[10][2] = {{0, 0},  {1, 20}, {2, 25}, {3, 30}, {3, 50},
                                         {4, 50}, {4, 75}, {4, 90}, {5, 90}, {6, 100}};
  if (!c || level < 0 || level > 9) return 0;
  c->lossless = 1;
  c->method = presets[level][0];
  c->quality = presets[level][1];
  return 1;
}

static int within(int v, int low, int high) { return v >= low && v <= high; }

int WebPValidateConfig(const WebPConfig *c) {
  if (!c) return 0;
  return !(c->quality < 0) && !(c->quality > 100) && c->target_size >= 0 && !(c->target_PSNR < 0) &&
         within(c->method, 0, 6) && within(c->segments, 1, 4) && within(c->sns_strength, 0, 100) &&
         within(c->filter_strength, 0, 100) && within(c->filter_sharpness, 0, 7) &&
         within(c->filter_type, 0, 1) && within(c->autofilter, 0, 1) &&
         within(c->pass, 1, 10) && within(c->qmin, 0, c->qmax) && within(c->qmax, c->qmin, 100) &&
         within(c->show_compressed, 0, 1) && within(c->preprocessing, 0, 7) &&
         within(c->partitions, 0, 3) && within(c->partition_limit, 0, 100) &&
         c->alpha_compression >= 0 && c->alpha_filtering >= 0 &&
         within(c->alpha_quality, 0, 100) && within(c->lossless, 0, 1) &&
         within(c->near_lossless, 0, 100) && (unsigned)c->image_hint < WEBP_HINT_LAST &&
         within(c->emulate_jpeg_size, 0, 1) && within(c->thread_level, 0, 1) &&
         within(c->low_memory, 0, 1) && within(c->exact, 0, 1) &&
         within(c->use_sharp_yuv, 0, 1);
}
