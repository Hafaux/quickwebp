/* Exercise the Linux and Windows thread pools: every index runs exactly once,
 * nesting, queue order, a busy pool, concurrent callers and use after fork. */
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "dispatch/dispatch.h"

static dispatch_queue_t new_queue(void) {
  dispatch_queue_t q = dispatch_queue_create(
      "test", dispatch_queue_attr_make_with_qos_class(
                  DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
  assert(q);
  return q;
}

static void unreachable(void* context, size_t i) {
  (void)context;
  (void)i;
  abort();
}

/* A plain write, so TSan can check the join. */
static void visit(void* context, size_t i) { ++((int*)context)[i]; }

static void loops(void) {
  dispatch_apply_f(0, NULL, NULL, unreachable);
  for (int round = 0; round < 2000; ++round) {
    const size_t count = 1 + (size_t)round % 40;
    int seen[40] = {0};
    dispatch_apply_f(count,
                     dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                     seen, visit);
    for (size_t i = 0; i < 40; ++i) assert(seen[i] == (i < count));
  }
}

static void add(void* context, size_t i) {
  (void)i;
  atomic_fetch_add((atomic_int*)context, 1);
}
static void middle(void* context, size_t i) {
  (void)i;
  dispatch_apply_f(3, NULL, context, add);
}
static void outer(void* context, size_t i) {
  dispatch_apply_f(i + 1, NULL, context, middle);
}

static void nested(void) {
  atomic_int total;
  atomic_init(&total, 0);
  for (int round = 0; round < 200; ++round)
    dispatch_apply_f(8, NULL, &total, outer);
  assert(atomic_load(&total) == 200 * 36 * 3);
}

typedef struct {
  int* next; /* a plain counter, only touched in queue order */
  int expected;
} step;

static void advance(void* context) {
  step* s = context;
  assert(*s->next == s->expected);
  /* Alpha encoding runs a parallel loop on a queue. */
  if (s->expected % 16 == 0) {
    atomic_int jobs;
    atomic_init(&jobs, 0);
    dispatch_apply_f(4, NULL, &jobs, add);
    assert(atomic_load(&jobs) == 4);
  }
  ++*s->next;
}
static void check(void* context) {
  step* s = context;
  assert(*s->next == s->expected);
}

static void queues(void) {
  for (int round = 0; round < 500; ++round) {
    dispatch_queue_t q = new_queue();
    int next = 0;
    step steps[60];
    const int count = round % 60;
    for (int i = 0; i < count; ++i) {
      steps[i] = (step){&next, i};
      dispatch_async_f(q, steps + i, advance);
      if (i % 23 == 22) dispatch_sync_f(q, &(step){&next, i + 1}, check);
    }
    if (round & 1) dispatch_sync_f(q, &(step){&next, count}, check);
    dispatch_release(q); /* must also complete pending work */
    assert(next == count);
  }
}

/* Every pool thread can wait for a queue which no pool thread is free to run.
 * The waiting threads have to do that work themselves. */
static void owner(void* context, size_t i) {
  (void)i;
  dispatch_queue_t q = new_queue();
  int next = 0;
  step steps[5];
  for (int k = 0; k < 5; ++k) {
    steps[k] = (step){&next, k};
    dispatch_async_f(q, steps + k, advance);
  }
  dispatch_sync_f(q, &(step){&next, 5}, check);
  dispatch_release(q);
  atomic_fetch_add((atomic_int*)context, 1);
}
static void owners(void* context, size_t i) {
  (void)i;
  dispatch_apply_f(16, NULL, context, owner);
}

static void busy(void) {
  atomic_int total;
  atomic_init(&total, 0);
  for (int round = 0; round < 20; ++round)
    dispatch_apply_f(16, NULL, &total, owners);
  assert(atomic_load(&total) == 20 * 256);
}

static void all(void) {
  loops();
  nested();
  queues();
  busy();
}

enum { CALLERS = 6 };

#ifdef _WIN32
static DWORD WINAPI caller(void* unused) {
  (void)unused;
  all();
  return 0;
}

int main(void) {
  quick_yield();
  all();
  HANDLE threads[CALLERS];
  for (int i = 0; i < CALLERS; ++i) {
    threads[i] = CreateThread(NULL, 0, caller, NULL, 0, NULL);
    assert(threads[i]);
  }
  for (int i = 0; i < CALLERS; ++i) {
    const DWORD joined = WaitForSingleObject(threads[i], INFINITE);
    assert(joined == WAIT_OBJECT_0);
    (void)joined;
    CloseHandle(threads[i]);
  }
  puts("Verified loops, nesting, serial queues, a busy pool and concurrent callers.");
  return 0;
}
#else
static void* caller(void* unused) {
  (void)unused;
  all();
  return NULL;
}

#if defined(__SANITIZE_THREAD__)
#define QUICK_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define QUICK_TSAN 1
#endif
#endif

int main(void) {
  all();
  pthread_t threads[CALLERS];
  for (int i = 0; i < CALLERS; ++i) {
    const int failed = pthread_create(threads + i, NULL, caller, NULL);
    assert(!failed);
    (void)failed;
  }
#ifdef QUICK_TSAN
  const int forks = 0; /* TSan does not support threads after fork */
#else
  const int forks = 20;
#endif
  for (int round = 0; round < forks; ++round) {
    pid_t pid = fork();
    assert(pid >= 0);
    if (!pid) {
      /* A pool which still waits for the parent's threads would hang. */
      alarm(60);
      loops();
      queues();
      busy();
      _exit(0);
    }
    int status = -1;
    const pid_t waited = waitpid(pid, &status, 0);
    assert(waited == pid && !status);
    (void)waited;
  }
  for (int i = 0; i < CALLERS; ++i) pthread_join(threads[i], NULL);
  puts("Verified loops, nesting, serial queues, a busy pool, concurrent callers and fork.");
  return 0;
}
#endif
