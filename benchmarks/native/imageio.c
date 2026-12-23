/* ImageIO adapter for generated, untagged lossless still images.
 * Borrow the compressed bytes and force pixel delivery before stopping
 * the common native timer. Avoid drawing to a premultiplied RGBA context. */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <stdint.h>
#include <string.h>

int imageio_decode(const uint8_t* input, size_t size, int width, int height,
                   uint8_t* out) {
  CFDataRef source_bytes =
      CFDataCreateWithBytesNoCopy(NULL, input, (CFIndex)size, kCFAllocatorNull);
  if (!source_bytes) return 0;
  CGImageSourceRef src = CGImageSourceCreateWithData(source_bytes, NULL);
  CGImageRef image = src ? CGImageSourceCreateImageAtIndex(src, 0, NULL) : NULL;
  int ok = 0;
  if (image && CGImageGetWidth(image) == (size_t)width &&
      CGImageGetHeight(image) == (size_t)height &&
      CGImageGetBitsPerPixel(image) == 32 &&
      CGImageGetBitsPerComponent(image) == 8) {
    CGDataProviderRef data = CGImageGetDataProvider(image);
    CFDataRef bytes = data ? CGDataProviderCopyData(data) : NULL;
    if (bytes) {
      const size_t row = (size_t)width * 4;
      const size_t stride = CGImageGetBytesPerRow(image);
      const uint8_t* p = CFDataGetBytePtr(bytes);
      if (p && stride >= row &&
          (size_t)CFDataGetLength(bytes) >= stride * (height - 1) + row) {
        if (stride == row)
          memcpy(out, p, row * height);
        else
          for (int i = 0; i < height; ++i)
            memcpy(out + i * row, p + i * stride, row);
        ok = 1;
      }
      CFRelease(bytes);
    }
  }
  if (image) CGImageRelease(image);
  if (src) CFRelease(src);
  CFRelease(source_bytes);
  return ok;
}
