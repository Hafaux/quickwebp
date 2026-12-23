/* SPDX-License-Identifier: Apache-2.0
 * The subset of the dispatch API used by QuickWebP and QuickSprites, on top
 * of the Windows thread pool in ../threads.c. The codec uses bounded parallel
 * loops and one serial queue per decoder. Each queue has a single producer,
 * which is also the only thread to synchronize with it or release it. */
#ifndef QUICKWEBP_WINDOWS_DISPATCH_H
#define QUICKWEBP_WINDOWS_DISPATCH_H

#include <stddef.h>

/* Private linker names. A static executable can also contain libdispatch or
 * another library's version of these functions. */
#define dispatch_apply_f qw_platform_apply_f
#define dispatch_async_f qw_platform_async_f
#define dispatch_sync_f qw_platform_sync_f
#define dispatch_queue_create qw_platform_queue_create
#define dispatch_release qw_platform_release
#define quick_yield qw_platform_yield

typedef struct quick_queue* dispatch_queue_t;
typedef void (*dispatch_function_t)(void*);

enum { QOS_CLASS_USER_INITIATED, DISPATCH_QUEUE_SERIAL };

/* A null queue stands for the shared pool in dispatch_apply_f. */
static inline dispatch_queue_t dispatch_get_global_queue(int qos, int flags) {
  (void)qos;
  (void)flags;
  return NULL;
}
static inline int dispatch_queue_attr_make_with_qos_class(int attr, int qos,
                                                          int priority) {
  (void)qos;
  (void)priority;
  return attr;
}

/* Runs fn(context, i) for every i < count and returns once all are done.
 * Indices are claimed in ascending order. The caller takes part, so this
 * finishes even if no other thread is available, and it can be nested. */
void dispatch_apply_f(size_t count, dispatch_queue_t queue, void* context,
                      void (*fn)(void*, size_t));
dispatch_queue_t dispatch_queue_create(const char* label, int attr);
void dispatch_async_f(dispatch_queue_t queue, void* context,
                      dispatch_function_t fn);
/* Completes all submitted work, then runs fn on the calling thread. */
void dispatch_sync_f(dispatch_queue_t queue, void* context,
                     dispatch_function_t fn);
void dispatch_release(dispatch_queue_t queue);
/* Offers the rest of the time slice to another ready thread. */
void quick_yield(void);

#endif
