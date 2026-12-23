/* Time one pass over distinct files in memory. Give each caller its own
 * codec context and each image its own output. No Python calls per image. */
#include <dispatch/dispatch.h>
#include <stdatomic.h>
#include <string.h>
#include "../cpu.h"

typedef struct {
  const uint8_t* src;
  size_t size;  // Expected encode length, or input file length for decode.
  int w, h;
  uint8_t* out;  // NULL on encode.
  const uint8_t* expected;
} picture;

typedef struct {
  const implementation* sessions;
  const picture* items;
  size_t count;
  atomic_size_t next;
  atomic_int failed;
} batch;

static void work(void* opaque, size_t index) {
  batch* const b = opaque;
  const implementation* c = b->sessions + index;
  for (;;) {
    size_t i = atomic_fetch_add_explicit(&b->next, 1, memory_order_relaxed);
    if (i >= b->count) return;
    const picture* p = b->items + i;
    if (p->out) {
      if (c->decode(c->ctx, c->mode, p->src, p->size, p->w, p->h, p->out))
        continue;
    } else {
      uint8_t* encoded = NULL;
      size_t n = c->encode(c->ctx, c->mode, p->src, p->w, p->h, &encoded);
      if (encoded) {
        c->release(c->mode, encoded);
        if (n && n == p->size) continue;
      }
    }
    atomic_store_explicit(&b->failed, 1, memory_order_relaxed);
    return;
  }
}

int sequence(const implementation* sessions, size_t callers,
             const picture* items, size_t count, uint64_t* ns) {
  batch b = {.sessions = sessions, .items = items, .count = count};
  atomic_init(&b.next, 0);
  atomic_init(&b.failed, 0);
  if (!callers || !count) return 0;
  for (size_t i = 0; i < count; ++i) {
    const picture* p = items + i;
    if (p->out) memset(p->out, 0x5a, (size_t)p->w * p->h * 4);
  }
  dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
  uint64_t from = cpu_ns();
  uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  if (callers == 1)
    work(&b, 0);
  else
    dispatch_apply_f(callers, q, &b, work);
  ns[0] = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start;
  uint64_t to = cpu_ns();
  if (to == UINT64_MAX || from > to || atomic_load(&b.failed)) return 0;
  ns[1] = to - from;
  for (size_t i = 0; i < count; ++i) {
    const picture* p = items + i;
    if (p->out && memcmp(p->out, p->expected, (size_t)p->w * p->h * 4))
      return 0;
  }
  return 1;
}
