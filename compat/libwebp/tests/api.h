/* SPDX-License-Identifier: Apache-2.0 */
/* Every public function as a member of a table, to use two libraries at once. */
#ifndef COMPAT_TEST_API_H
#define COMPAT_TEST_API_H
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "webp/decode.h"
#include "webp/encode.h"

#define API(F) \
  F(WebPBlendAlpha) F(WebPCleanupTransparentArea) F(WebPConfigInitInternal) \
  F(WebPConfigLosslessPreset) F(WebPDecode) F(WebPDecodeARGB) F(WebPDecodeARGBInto) \
  F(WebPDecodeBGR) F(WebPDecodeBGRA) F(WebPDecodeBGRAInto) F(WebPDecodeBGRInto) \
  F(WebPDecodeRGB) F(WebPDecodeRGBA) F(WebPDecodeRGBAInto) F(WebPDecodeRGBInto) \
  F(WebPDecodeYUV) F(WebPDecodeYUVInto) F(WebPEncode) F(WebPEncodeBGR) \
  F(WebPEncodeBGRA) F(WebPEncodeLosslessBGR) F(WebPEncodeLosslessBGRA) \
  F(WebPEncodeLosslessRGB) F(WebPEncodeLosslessRGBA) F(WebPEncodeRGB) \
  F(WebPEncodeRGBA) F(WebPFree) F(WebPFreeDecBuffer) F(WebPGetDecoderVersion) \
  F(WebPGetEncoderVersion) F(WebPGetFeaturesInternal) F(WebPGetInfo) F(WebPIAppend) \
  F(WebPIDecGetRGB) F(WebPIDecGetYUVA) F(WebPIDecode) F(WebPIDecodedArea) \
  F(WebPIDelete) F(WebPINewDecoder) F(WebPINewRGB) F(WebPINewYUV) F(WebPINewYUVA) \
  F(WebPIUpdate) F(WebPInitDecBufferInternal) F(WebPInitDecoderConfigInternal) \
  F(WebPMalloc) F(WebPMemoryWrite) F(WebPMemoryWriterClear) F(WebPMemoryWriterInit) \
  F(WebPPictureARGBToYUVA) F(WebPPictureARGBToYUVADithered) F(WebPPictureAlloc) \
  F(WebPPictureCopy) F(WebPPictureCrop) F(WebPPictureDistortion) F(WebPPictureFree) \
  F(WebPPictureHasTransparency) F(WebPPictureImportBGR) F(WebPPictureImportBGRA) \
  F(WebPPictureImportBGRX) F(WebPPictureImportRGB) F(WebPPictureImportRGBA) \
  F(WebPPictureImportRGBX) F(WebPPictureInitInternal) F(WebPPictureIsView) \
  F(WebPPictureRescale) F(WebPPictureSharpARGBToYUVA) F(WebPPictureSmartARGBToYUVA) \
  F(WebPPictureView) F(WebPPictureYUVAToARGB) F(WebPPlaneDistortion) \
  F(WebPValidateConfig) F(WebPValidateDecoderConfig)

typedef struct {
#define FIELD(name) __typeof__(&name) name;
  API(FIELD)
#undef FIELD
} Api;

static void load_api(const char *path, Api *api) {
  void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!lib) {
    fprintf(stderr, "%s\n", dlerror());
    exit(2);
  }
  int missing = 0;
#define LOAD(name)                                                           \
  *(void **)&api->name = dlsym(lib, #name);                                  \
  if (!api->name) missing += printf("%s has no %s\n", path, #name) > 0;
  API(LOAD)
#undef LOAD
  if (missing) exit(1);
}
#endif
