/* Included inside the aligned, complete 64-pixel loop. The head and tail
 * use identical code in all builds. Width is the full image stride. */
const uint32_t* p = res + k;
#if TEST_MASK == 1
eql[k >> 6] = quickwebp_zero_equal64(p - 1, 260);
if (width <= 960) {
  equ[k >> 6] = quickwebp_zero_equal64(p - width, (width + 64) * 4);
} else {
  /* equal64's verified contract only permits spans up to 4096 bytes. */
  equ[k >> 6] = baseline64(p, p - width);
}
#elif TEST_MASK == 2
const NeighborMasks result = quickwebp_zero_neighbors(p - 1, p - width);
eql[k >> 6] = result.left;
equ[k >> 6] = result.top;
#elif TEST_MASK == 3
eql[k >> 6] = flags64(p, p - 1);
equ[k >> 6] = flags64(p, p - width);
#elif TEST_MASK == 4
eql[k >> 6] = pair64(p, p - 1);
equ[k >> 6] = pair64(p, p - width);
#elif TEST_MASK == 5
eql[k >> 6] = baseline64(p, p - 1);
equ[k >> 6] = baseline64(p, p - width);
#else
#error Unknown comparison
#endif
