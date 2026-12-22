/* Win32 thread-pool implementation of QuickWebP's two scheduling patterns.
 * All work is joined before returning control to the caller of the codec. */
#include <Block.h>
#include <limits.h>
#include <stdlib.h>
#include <windows.h>

#include "dispatch/dispatch.h"

void quick_yield(void) { SwitchToThread(); }

typedef struct {
  quick_index_job job;
  LONG count;
  volatile LONG next;
} parallel_loop;

static void claim_work(parallel_loop* loop) {
  for (;;) {
    LONG i = InterlockedIncrement(&loop->next);
    if (i >= loop->count) return;
    loop->job((size_t)i);
  }
}

static void CALLBACK parallel_work(PTP_CALLBACK_INSTANCE instance,
                                   void* context, PTP_WORK work) {
  (void)instance;
  (void)work;
  claim_work(context);
}

void dispatch_apply(size_t count, dispatch_queue_t queue, quick_index_job job) {
  (void)queue;
  /* The codec has at most 16 jobs. Keep the stack block and its captures
   * alive until all callbacks have completed. The caller also runs jobs. */
  if (count > 1 && count <= 16) {
    parallel_loop loop = {job, (LONG)count, -1};
    PTP_WORK work = CreateThreadpoolWork(parallel_work, &loop, NULL);
    if (work) {
      for (size_t i = 1; i < count; ++i) SubmitThreadpoolWork(work);
      claim_work(&loop);
      /* All indices have owners. A callback which has not started yet
       * would find nothing to do. Wait for every running callback. */
      WaitForThreadpoolWorkCallbacks(work, TRUE);
      CloseThreadpoolWork(work);
      return;
    }
  }
  for (size_t i = 0; i < count; ++i) job(i);
}

typedef struct row_job {
  struct row_job* next;
  quick_job run;
} row_job;

struct quick_queue {
  SRWLOCK lock;
  PTP_WORK work;
  row_job *head, *tail;
  int running;
};

static void CALLBACK drain_queue(PTP_CALLBACK_INSTANCE instance, void* context,
                                 PTP_WORK work) {
  (void)instance;
  (void)work;
  dispatch_queue_t q = context;
  for (;;) {
    AcquireSRWLockExclusive(&q->lock);
    row_job* item = q->head;
    if (!item) {
      q->running = 0;
      ReleaseSRWLockExclusive(&q->lock);
      return;
    }
    q->head = item->next;
    if (!q->head) q->tail = NULL;
    ReleaseSRWLockExclusive(&q->lock);
    item->run();
    Block_release(item->run);
    free(item);
  }
}

dispatch_queue_t dispatch_queue_create(const char* label, int attr) {
  (void)label;
  (void)attr;
  dispatch_queue_t q = calloc(1, sizeof(*q));
  if (!q) return NULL;
  InitializeSRWLock(&q->lock);
  q->work = CreateThreadpoolWork(drain_queue, q, NULL);
  if (!q->work) {
    free(q);
    return NULL;
  }
  return q;
}

void dispatch_sync(dispatch_queue_t q, quick_job job) {
  /* Only the decoder owner ever submits jobs. No concurrent producers
   * can put a job ahead of this barrier while the owner waits. */
  WaitForThreadpoolWorkCallbacks(q->work, FALSE);
  job();
}

void dispatch_async(dispatch_queue_t q, quick_job job) {
  row_job* item = malloc(sizeof(*item));
  if (!item || !(item->run = Block_copy(job))) {
    free(item);
    dispatch_sync(q, job);
    return;
  }
  item->next = NULL;
  AcquireSRWLockExclusive(&q->lock);
  if (q->tail)
    q->tail->next = item;
  else
    q->head = item;
  q->tail = item;
  const int start = !q->running;
  q->running = 1;
  ReleaseSRWLockExclusive(&q->lock);
  if (start) SubmitThreadpoolWork(q->work);
}

void dispatch_release(dispatch_queue_t q) {
  WaitForThreadpoolWorkCallbacks(q->work, FALSE);
  CloseThreadpoolWork(q->work);
  free(q);
}
