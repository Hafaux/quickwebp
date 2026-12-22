/* Shared, bounded CPU parallelism. */
#ifndef QUICKWEBP_LOSSY_PARALLEL_H
#define QUICKWEBP_LOSSY_PARALLEL_H
#include <dispatch/dispatch.h>
#include <stddef.h>
#if !defined(_WIN32)
#include <sched.h>
#endif

static inline int qw_min(int a, int b) { return a < b ? a : b; }
static inline int qw_max(int a, int b) { return a > b ? a : b; }

static inline void qw_relax(void) {
#if defined(__aarch64__)
  __builtin_arm_yield();
#elif defined(__x86_64__)
  __builtin_ia32_pause();
#endif
}

static inline void qw_yield(void) {
#if defined(_WIN32)
  quick_yield();
#else
  sched_yield();
#endif
}

static inline dispatch_queue_t qw_queue(const char* label) {
  return dispatch_queue_create(label, dispatch_queue_attr_make_with_qos_class(
                                          DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
}

static inline int qw_workers(int threads, int n, int unit) {
  return qw_max(1, qw_min(threads, n / unit));
}

static inline void qw_apply(int jobs, void (^fn)(size_t)) {
  if (jobs <= 1)
    fn(0);
  else
    dispatch_apply(jobs, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), fn);
}
#endif
