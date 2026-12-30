/* SPDX-License-Identifier: Apache-2.0 */
/* A bounded, synchronous loop. The caller owns the context through return. */
#ifndef QUICKWEBP_PARALLEL_H
#define QUICKWEBP_PARALLEL_H

#include <stddef.h>
#include <stdint.h>
#ifndef QUICKWEBP_NO_THREADS
#include <dispatch/dispatch.h>
#ifndef _WIN32
#include <sched.h>
#endif
#endif

static inline int qw_min(int a, int b) { return a < b ? a : b; }
static inline int qw_max(int a, int b) { return a > b ? a : b; }

static inline void qw_relax(void) {
#ifndef QUICKWEBP_NO_THREADS
#if defined(__aarch64__)
  __asm__ volatile("yield");
#elif defined(__x86_64__)
  __builtin_ia32_pause();
#endif
#endif
}

static inline void qw_yield(void) {
#ifndef QUICKWEBP_NO_THREADS
#if defined(_WIN32)
  qw_platform_yield();
#else
  sched_yield();
#endif
#endif
}

/* A cheap clock of constant but unspecified rate, or 0. It only guides scheduling. */
static inline uint64_t qw_ticks(void) {
#if defined(__aarch64__)
  uint64_t t;
  __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
  return t;
#elif defined(__x86_64__)
  return __builtin_ia32_rdtsc();
#else
  return 0;
#endif
}

static inline int qw_workers(int threads, int n, int unit) {
#ifdef QUICKWEBP_NO_THREADS
  (void)threads;
  (void)n;
  (void)unit;
  return 1;
#else
  return qw_max(1, qw_min(threads, n / unit));
#endif
}

static inline void qw_parallel(int jobs, void *ctx, void (*fn)(void *, size_t)) {
#ifdef QUICKWEBP_NO_THREADS
  for (int i = 0; i < jobs; ++i) fn(ctx, (size_t)i);
#else
  if (jobs == 1) fn(ctx, 0);
  else if (jobs > 1)
    dispatch_apply_f((size_t)jobs, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ctx,
                     fn);
#endif
}
#endif
