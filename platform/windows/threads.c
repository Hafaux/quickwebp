/* SPDX-License-Identifier: Apache-2.0
 * Windows thread pool behind platform/windows/dispatch/dispatch.h.
 *
 * Every wait is for work that a running thread already owns. Callbacks which
 * have not started are cancelled and the caller does their work, so a busy
 * pool cannot stall it. All work is joined before control returns to the
 * caller of the codec, which may then unload the library. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <limits.h>
#include <stdlib.h>
#include <windows.h>

#include "dispatch/dispatch.h"

enum { MAX_HELPERS = 15 };

void quick_yield(void) { SwitchToThread(); }

/* A parallel loop on its caller's stack. */
typedef struct {
  void (*fn)(void*, size_t);
  void* context;
  LONG count;
  volatile LONG claimed;
} loop;

static void claim(loop* l) {
  for (;;) {
    const LONG i = InterlockedIncrement(&l->claimed) - 1;
    if (i >= l->count) return;
    l->fn(l->context, (size_t)i);
  }
}

static void CALLBACK help(PTP_CALLBACK_INSTANCE instance, void* context,
                          PTP_WORK work) {
  (void)instance;
  (void)work;
  claim(context);
}

void dispatch_apply_f(size_t count, dispatch_queue_t queue, void* context,
                      void (*fn)(void*, size_t)) {
  (void)queue;
  /* Each thread increments the counter once more after the last index. */
  if (count > 1 && count < (size_t)LONG_MAX - MAX_HELPERS) {
    loop l = {fn, context, (LONG)count, 0};
    PTP_WORK work = CreateThreadpoolWork(help, &l, NULL);
    if (work) {
      const size_t helpers = count - 1 < MAX_HELPERS ? count - 1 : MAX_HELPERS;
      for (size_t i = 0; i < helpers; ++i) SubmitThreadpoolWork(work);
      claim(&l);
      /* All indices have owners. Wait only for the helpers still running. */
      WaitForThreadpoolWorkCallbacks(work, TRUE);
      CloseThreadpoolWork(work);
      return;
    }
  }
  for (size_t i = 0; i < count; ++i) fn(context, i);
}

typedef struct job {
  struct job* next;
  dispatch_function_t fn;
  void* context;
} job;

struct quick_queue {
  SRWLOCK lock;
  PTP_WORK work;
  job *head, *tail;
  int scheduled; /* a callback is submitted or running */
};

static void drain(dispatch_queue_t q) {
  for (;;) {
    AcquireSRWLockExclusive(&q->lock);
    job* item = q->head;
    if (item) {
      q->head = item->next;
      if (!q->head) q->tail = NULL;
    } else {
      q->scheduled = 0;
    }
    ReleaseSRWLockExclusive(&q->lock);
    if (!item) return;
    item->fn(item->context);
    free(item);
  }
}

static void CALLBACK drain_work(PTP_CALLBACK_INSTANCE instance, void* context,
                                PTP_WORK work) {
  (void)instance;
  (void)work;
  drain(context);
}

dispatch_queue_t dispatch_queue_create(const char* label, int attr) {
  (void)label;
  (void)attr;
  dispatch_queue_t q = calloc(1, sizeof(*q));
  if (!q) return NULL;
  InitializeSRWLock(&q->lock);
  q->work = CreateThreadpoolWork(drain_work, q, NULL);
  if (!q->work) {
    free(q);
    return NULL;
  }
  return q;
}

void dispatch_async_f(dispatch_queue_t q, void* context,
                      dispatch_function_t fn) {
  job* item = malloc(sizeof(*item));
  if (!item) {
    dispatch_sync_f(q, context, fn);
    return;
  }
  *item = (job){NULL, fn, context};
  AcquireSRWLockExclusive(&q->lock);
  if (q->tail)
    q->tail->next = item;
  else
    q->head = item;
  q->tail = item;
  const int start = !q->scheduled;
  q->scheduled = 1;
  ReleaseSRWLockExclusive(&q->lock);
  if (start) SubmitThreadpoolWork(q->work);
}

/* Finish everything submitted so far. A running callback empties the queue
 * before it returns. If it was cancelled instead, the jobs are still here.
 * The queue has one producer, so nothing can be added in the meantime. */
static void settle(dispatch_queue_t q) {
  WaitForThreadpoolWorkCallbacks(q->work, TRUE);
  drain(q);
}

void dispatch_sync_f(dispatch_queue_t q, void* context,
                     dispatch_function_t fn) {
  settle(q);
  fn(context);
}

void dispatch_release(dispatch_queue_t q) {
  settle(q);
  CloseThreadpoolWork(q->work);
  free(q);
}
