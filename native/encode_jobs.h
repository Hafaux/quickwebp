/* Copyright 2026 Anlatan Inc.
 * Parts derived from libwebp, Copyright (c) 2010, Google Inc. (see NOTICE).
 * Modified for QuickWebP on Apple Silicon.
 * SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause */

#ifndef QUICKWEBP_ENCODE_JOBS_H
#define QUICKWEBP_ENCODE_JOBS_H

#include <dispatch/dispatch.h>
#include <stdint.h>
#include <string.h>

/* Bit writing with the state in local variables. The caller makes sure 8
 * bytes past the current position are writable. */

typedef struct {
  uint8_t* p;
  uint64_t acc;
  int nbits; /* < 8 between calls */
} fast_bw;

/* Appends the low n bits of `bits` (n <= 56). */
static inline void fbw_put(fast_bw* w, uint64_t bits, int n) {
  w->acc |= bits << w->nbits;
  w->nbits += n;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  memcpy(w->p, &w->acc, 8);
#else
  for (int i = 0; i < 8; ++i) w->p[i] = (uint8_t)(w->acc >> (8 * i));
#endif
  w->p += w->nbits >> 3;
  w->acc >>= w->nbits & ~7;
  w->nbits &= 7;
}

/* Appends n <= 64 bits. */
static inline void fbw_put_long(fast_bw* w, uint64_t bits, int n) {
  if (n <= 56) {
    fbw_put(w, bits, n);
  } else {
    fbw_put(w, bits & 0xffffffffu, 32);
    fbw_put(w, bits >> 32, n - 32);
  }
}

/* A fixed number of logical strips makes compact mode deterministic.
 * The caller's limit still caps the number of tasks submitted to GCD. */
static inline void run_jobs(int count, int workers, void (^run)(size_t)) {
  if (count == 1 || workers == 1) {
    for (int i = 0; i < count; ++i) run(i);
    return;
  }
  dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
  if (count <= workers)
    dispatch_apply(count, q, run);
  else
    dispatch_apply(workers, q, ^(size_t i) {
      for (size_t k = i; k < (size_t)count; k += (size_t)workers) run(k);
    });
}

#endif
