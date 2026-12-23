/* SPDX-License-Identifier: Apache-2.0 */
/* Use both public APIs before and after the parent has started GCD workers. */
#include <assert.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <webp/decode.h>
#include <webp/encode.h>
#include <webp/quickwebp.h>

enum { W = 768, H = 512, STRIDE = 4 * W };
static uint8_t input[STRIDE * H], output[STRIDE * H];

static void roundtrip(qw_encoder *encoder, qw_decoder *decoder) {
  for (int lossless = 0; lossless <= 1; ++lossless) {
    const qw_encode_options options = {lossless, 75, 0};
    uint8_t *file;
    size_t size;
    assert(!qw_encoder_encode(encoder, input, W, H, STRIDE, &options, &file, &size));
    assert(!qw_decoder_decode(decoder, file, size, output, W, H, STRIDE));
    if (lossless) {
      assert(!memcmp(input, output, sizeof(input)));
    } else {
      for (size_t i = 3; i < sizeof(input); i += 4) assert(input[i] == output[i]);
    }
    qw_free(file);
  }

  WebPPicture picture;
  WebPMemoryWriter out;
  WebPConfig config;
  WebPDecoderConfig decode;
  assert(WebPConfigInit(&config) && WebPPictureInit(&picture) && WebPInitDecoderConfig(&decode));
  WebPMemoryWriterInit(&out);
  config.thread_level = decode.options.use_threads = 1;
  picture.width = W;
  picture.height = H;
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &out;
  assert(WebPPictureImportRGBA(&picture, input, STRIDE));
  assert(WebPEncode(&config, &picture));
  assert(WebPDecode(out.mem, out.size, &decode) == VP8_STATUS_OK);
  WebPFreeDecBuffer(&decode.output);
  WebPMemoryWriterClear(&out);
  WebPPictureFree(&picture);
}

int main(void) {
  for (size_t i = 0; i < sizeof(input); ++i) input[i] = (uint8_t)(i * 13 + i / STRIDE);
  qw_encoder *encoder = qw_encoder_new();
  qw_decoder *decoder = qw_decoder_new();
  assert(encoder && decoder);
  roundtrip(encoder, decoder);
  pid_t child = fork();
  assert(child >= 0);
  if (!child) {
    alarm(10);
    roundtrip(encoder, decoder);
    _exit(0);
  }
  int status;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  roundtrip(encoder, decoder);
  qw_decoder_free(decoder);
  qw_encoder_free(encoder);
  return 0;
}
