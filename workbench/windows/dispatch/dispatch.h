/* QuickWebP Windows build. The codec uses a bounded parallel loop and
 * one serial queue per decoder, with exactly one producer per queue.
 * This is the subset of the dispatch API used by this project. */
#ifndef QUICKWEBP_WIN_DISPATCH_H
#define QUICKWEBP_WIN_DISPATCH_H

#include <stddef.h>

typedef struct quick_queue* dispatch_queue_t;
typedef void (^quick_job)(void);
typedef void (^quick_index_job)(size_t);

enum { QOS_CLASS_USER_INITIATED, DISPATCH_QUEUE_SERIAL };

static inline dispatch_queue_t dispatch_get_global_queue(int qos, int flags) {
  (void)qos;
  (void)flags;
  /* A null queue is the Windows default pool for dispatch_apply. */
  return NULL;
}
static inline int dispatch_queue_attr_make_with_qos_class(int attr, int qos, int priority) {
  (void)qos;
  (void)priority;
  return attr;
}

void dispatch_apply(size_t count, dispatch_queue_t queue, quick_index_job job);
dispatch_queue_t dispatch_queue_create(const char* label, int attr);
void dispatch_async(dispatch_queue_t queue, quick_job job);
void dispatch_sync(dispatch_queue_t queue, quick_job job);
void dispatch_release(dispatch_queue_t queue);
void quick_yield(void);

#endif
