/* SPDX-License-Identifier: Apache-2.0
 * POSIX thread pool behind platform/linux/dispatch/dispatch.h.
 *
 * Every wait is for work that a running thread already owns. A caller first
 * claims whatever has not started, so a busy pool, a single CPU or a failed
 * pthread_create cannot stall it. One mutex guards all lists. It is never
 * held while a job runs. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

#include "dispatch/dispatch.h"

enum { MAX_WORKERS = 128, STACK_BYTES = 2 << 20 };

/* A parallel loop on its caller's stack. It is listed while it still wants
 * helpers, and stays alive until `active` drops to zero. */
typedef struct loop {
  struct loop *next, *prev;
  void (*fn)(void*, size_t);
  void* context;
  size_t count;
  atomic_size_t claimed;
  size_t wanted; /* helpers which may still join */
  int listed, active;
  pthread_cond_t done;
} loop;

typedef struct job {
  struct job* next;
  dispatch_function_t fn;
  void* context;
} job;

enum { QUEUE_IDLE, QUEUE_READY, QUEUE_RUNNING };

struct quick_queue {
  struct quick_queue *next, *prev; /* in the ready list */
  job *head, *tail;
  int state;
  pthread_cond_t idle;
};

static struct {
  pthread_mutex_t lock;
  pthread_cond_t work;
  loop *loops, *last_loop;
  dispatch_queue_t ready, last_ready;
  int limit, workers;
  int sleeping, wakeups; /* idle threads, and signals not yet received */
} pool = {.lock = PTHREAD_MUTEX_INITIALIZER, .work = PTHREAD_COND_INITIALIZER};
static pthread_once_t pool_once = PTHREAD_ONCE_INIT;

/* Both lists append at the tail and remove from anywhere. */
#define APPEND(head, tail, item)       \
  do {                                 \
    (item)->next = NULL;               \
    (item)->prev = (tail);             \
    if (tail)                          \
      (tail)->next = (item);           \
    else                               \
      (head) = (item);                 \
    (tail) = (item);                   \
  } while (0)
#define REMOVE(head, tail, item)             \
  do {                                       \
    if ((item)->prev)                        \
      (item)->prev->next = (item)->next;     \
    else                                     \
      (head) = (item)->next;                 \
    if ((item)->next)                        \
      (item)->next->prev = (item)->prev;     \
    else                                     \
      (tail) = (item)->prev;                 \
  } while (0)

static void unlist(loop* l) {
  if (!l->listed) return;
  REMOVE(pool.loops, pool.last_loop, l);
  l->listed = 0;
}

static void claim(loop* l) {
  for (;;) {
    size_t i = atomic_fetch_add_explicit(&l->claimed, 1, memory_order_relaxed);
    if (i >= l->count) return;
    l->fn(l->context, i);
  }
}

/* Called and returns with the lock held. The caller owns a RUNNING queue. */
static void drain(dispatch_queue_t q) {
  while (q->head) {
    job* item = q->head;
    q->head = item->next;
    if (!q->head) q->tail = NULL;
    pthread_mutex_unlock(&pool.lock);
    item->fn(item->context);
    free(item);
    pthread_mutex_lock(&pool.lock);
  }
  q->state = QUEUE_IDLE;
}

static void* worker(void* unused) {
  (void)unused;
  pthread_mutex_lock(&pool.lock);
  for (;;) {
    dispatch_queue_t q = pool.ready;
    loop* l = pool.loops;
    if (q) {
      REMOVE(pool.ready, pool.last_ready, q);
      q->state = QUEUE_RUNNING;
      drain(q);
      /* The owner may free the queue as soon as the lock is released. */
      pthread_cond_signal(&q->idle);
    } else if (l) {
      ++l->active;
      if (--l->wanted == 0) unlist(l);
      pthread_mutex_unlock(&pool.lock);
      claim(l);
      pthread_mutex_lock(&pool.lock);
      unlist(l);
      if (--l->active == 0) pthread_cond_signal(&l->done);
    } else {
      ++pool.sleeping;
      do pthread_cond_wait(&pool.work, &pool.lock);
      while (!pool.wakeups);
      --pool.wakeups;
    }
  }
  return NULL;
}

/* fork() keeps only the calling thread. Start over with an empty pool so
 * that codecs also work in child processes, such as Python's. */
static void before_fork(void) { pthread_mutex_lock(&pool.lock); }
static void after_fork(void) { pthread_mutex_unlock(&pool.lock); }
static void in_child(void) {
  pthread_mutex_init(&pool.lock, NULL);
  pthread_cond_init(&pool.work, NULL);
  pool.loops = pool.last_loop = NULL;
  pool.ready = pool.last_ready = NULL;
  pool.workers = pool.sleeping = pool.wakeups = 0;
}

static void configure(void) {
  long cpus = 0;
  cpu_set_t set;
  /* Respect taskset and container CPU sets. */
  if (!sched_getaffinity(0, sizeof(set), &set)) cpus = CPU_COUNT(&set);
  if (cpus < 1) cpus = sysconf(_SC_NPROCESSORS_ONLN);
  /* The calling thread always works too. */
  pool.limit = cpus > MAX_WORKERS ? MAX_WORKERS : cpus > 1 ? (int)cpus - 1 : 0;
#ifdef QUICK_POOL_WORKERS
  pool.limit = QUICK_POOL_WORKERS; /* for tests on machines with few CPUs */
#endif
  pthread_atfork(before_fork, after_fork, in_child);
}

static int start_worker(void) {
  pthread_t thread;
  pthread_attr_t attr;
  sigset_t all, old;
  if (pthread_attr_init(&attr)) return 0;
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&attr, STACK_BYTES);
  /* Leave signal handling to the application's own threads. */
  sigfillset(&all);
  pthread_sigmask(SIG_SETMASK, &all, &old);
  const int failed = pthread_create(&thread, &attr, worker, NULL);
  pthread_sigmask(SIG_SETMASK, &old, NULL);
  pthread_attr_destroy(&attr);
  if (failed) return 0;
  pthread_setname_np(thread, "quickwebp");
  ++pool.workers;
  return 1;
}

/* Wake or start up to n threads. Called with the lock held. */
static void wake(size_t n) {
  for (; n && pool.sleeping; --n) {
    --pool.sleeping; /* so that the next caller picks another thread */
    ++pool.wakeups;
    pthread_cond_signal(&pool.work);
  }
  for (; n && pool.workers < pool.limit; --n)
    if (!start_worker()) return;
}

void dispatch_apply_f(size_t count, dispatch_queue_t queue, void* context,
                      void (*fn)(void*, size_t)) {
  (void)queue;
  pthread_once(&pool_once, configure);
  if (count < 2 || !pool.limit) {
    for (size_t i = 0; i < count; ++i) fn(context, i);
    return;
  }
  loop l = {.fn = fn,
            .context = context,
            .count = count,
            .wanted = count - 1,
            .listed = 1,
            .done = PTHREAD_COND_INITIALIZER};
  pthread_mutex_lock(&pool.lock);
  APPEND(pool.loops, pool.last_loop, &l);
  wake(count - 1);
  pthread_mutex_unlock(&pool.lock);
  claim(&l);
  /* All indices have owners. Wait only for the helpers still running. */
  pthread_mutex_lock(&pool.lock);
  unlist(&l);
  while (l.active) pthread_cond_wait(&l.done, &pool.lock);
  pthread_mutex_unlock(&pool.lock);
  pthread_cond_destroy(&l.done);
}

dispatch_queue_t dispatch_queue_create(const char* label, int attr) {
  (void)label;
  (void)attr;
  pthread_once(&pool_once, configure);
  dispatch_queue_t q = calloc(1, sizeof(*q));
  if (q && pthread_cond_init(&q->idle, NULL)) {
    free(q);
    q = NULL;
  }
  return q;
}

void dispatch_async_f(dispatch_queue_t q, void* context,
                      dispatch_function_t fn) {
  job* item = pool.limit ? malloc(sizeof(*item)) : NULL;
  if (!item) {
    dispatch_sync_f(q, context, fn);
    return;
  }
  *item = (job){.fn = fn, .context = context};
  pthread_mutex_lock(&pool.lock);
  if (q->tail)
    q->tail->next = item;
  else
    q->head = item;
  q->tail = item;
  if (q->state == QUEUE_IDLE) {
    q->state = QUEUE_READY;
    APPEND(pool.ready, pool.last_ready, q);
    wake(1);
  }
  pthread_mutex_unlock(&pool.lock);
}

/* Finish everything submitted so far. Take over work nobody has started. */
static void settle(dispatch_queue_t q) {
  pthread_mutex_lock(&pool.lock);
  if (q->state == QUEUE_READY) {
    REMOVE(pool.ready, pool.last_ready, q);
    q->state = QUEUE_RUNNING;
    drain(q);
  }
  while (q->state != QUEUE_IDLE) pthread_cond_wait(&q->idle, &pool.lock);
  pthread_mutex_unlock(&pool.lock);
}

void dispatch_sync_f(dispatch_queue_t q, void* context,
                     dispatch_function_t fn) {
  settle(q);
  fn(context);
}

void dispatch_release(dispatch_queue_t q) {
  settle(q);
  pthread_cond_destroy(&q->idle);
  free(q);
}
