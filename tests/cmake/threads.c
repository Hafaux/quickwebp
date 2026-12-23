/* Exercise the Linux thread pool: every index runs exactly once, nesting,
 * queue order, concurrent callers and use after fork. */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dispatch/dispatch.h"

static dispatch_queue_t new_queue(void) {
  dispatch_queue_t q = dispatch_queue_create(
      "test", dispatch_queue_attr_make_with_qos_class(
                  DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
  assert(q);
  return q;
}

static void loops(void) {
  dispatch_apply(0, NULL, ^(size_t i) {
    (void)i;
    abort();
  });
  for (int round = 0; round < 2000; ++round) {
    const size_t count = 1 + (size_t)round % 40;
    int seen[40] = {0};
    int* slots = seen; /* a plain write, so TSan can check the join */
    dispatch_apply(count, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                   ^(size_t i) {
                     ++slots[i];
                   });
    for (size_t i = 0; i < 40; ++i) assert(seen[i] == (i < count));
  }
}

static void nested(void) {
  __block atomic_int total;
  atomic_init(&total, 0);
  for (int round = 0; round < 200; ++round) {
    dispatch_apply(8, NULL, ^(size_t i) {
      dispatch_apply(i + 1, NULL, ^(size_t j) {
        dispatch_apply(3, NULL, ^(size_t k) {
          (void)j;
          (void)k;
          atomic_fetch_add(&total, 1);
        });
      });
    });
  }
  assert(atomic_load(&total) == 200 * 36 * 3);
}

static void queues(void) {
  for (int round = 0; round < 500; ++round) {
    dispatch_queue_t q = new_queue();
    __block int next = 0;
    const int count = round % 60;
    for (int i = 0; i < count; ++i) {
      dispatch_async(q, ^{
        assert(next == i);
        /* Alpha encoding runs a parallel loop on a queue. */
        if (i % 16 == 0) {
          __block atomic_int jobs;
          atomic_init(&jobs, 0);
          dispatch_apply(4, NULL, ^(size_t k) {
            (void)k;
            atomic_fetch_add(&jobs, 1);
          });
          assert(atomic_load(&jobs) == 4);
        }
        ++next;
      });
      if (i % 23 == 22) {
        dispatch_sync(q, ^{
          assert(next == i + 1);
        });
      }
    }
    if (round & 1) {
      dispatch_sync(q, ^{
        assert(next == count);
      });
    }
    dispatch_release(q); /* must also complete pending work */
    assert(next == count);
  }
}

static void* caller(void* unused) {
  (void)unused;
  loops();
  nested();
  queues();
  return NULL;
}

int main(void) {
  caller(NULL);
  pthread_t threads[6];
  for (int i = 0; i < 6; ++i) assert(!pthread_create(threads + i, NULL, caller, NULL));
#if defined(__has_feature) && __has_feature(thread_sanitizer)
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
      _exit(0);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && !status);
  }
  for (int i = 0; i < 6; ++i) pthread_join(threads[i], NULL);
  puts("Verified loops, nesting, serial queues, concurrent callers and fork.");
  return 0;
}
