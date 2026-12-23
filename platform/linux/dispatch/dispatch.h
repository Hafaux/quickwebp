/* SPDX-License-Identifier: Apache-2.0
 * The subset of the dispatch API used by QuickWebP and QuickSprites, on top
 * of the POSIX thread pool in ../threads.c. The codec uses bounded parallel
 * loops and one serial queue per decoder. Each queue has a single producer,
 * which is also the only thread to synchronize with it or release it. */
#ifndef QUICKWEBP_LINUX_DISPATCH_H
#define QUICKWEBP_LINUX_DISPATCH_H

#include <stddef.h>

typedef struct quick_queue* dispatch_queue_t;
typedef void (*dispatch_function_t)(void*);

enum { QOS_CLASS_USER_INITIATED, DISPATCH_QUEUE_SERIAL };

/* A null queue stands for the shared pool in dispatch_apply. */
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

#ifdef __BLOCKS__
#include <Block.h>

typedef void (^dispatch_block_t)(void);
typedef void (^quick_index_job)(size_t);

static inline void quick_call_index(void* block, size_t i) {
  ((quick_index_job)block)(i);
}
static inline void quick_call(void* block) { ((dispatch_block_t)block)(); }
static inline void quick_call_once(void* block) {
  ((dispatch_block_t)block)();
  Block_release((dispatch_block_t)block);
}

static inline void dispatch_apply(size_t count, dispatch_queue_t queue,
                                  quick_index_job job) {
  /* The block and its captures outlive the loop on the caller's stack. */
  dispatch_apply_f(count, queue, (void*)job, quick_call_index);
}
static inline void dispatch_sync(dispatch_queue_t queue, dispatch_block_t job) {
  dispatch_sync_f(queue, (void*)job, quick_call);
}
static inline void dispatch_async(dispatch_queue_t queue,
                                  dispatch_block_t job) {
  dispatch_block_t copy = Block_copy(job);
  if (copy)
    dispatch_async_f(queue, (void*)copy, quick_call_once);
  else
    dispatch_sync(queue, job);
}
#endif

#endif
