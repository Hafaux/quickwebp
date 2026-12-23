/* Copyright 2026 Anlatan Inc.
 * Modified for QuickWebP.
 * SPDX-License-Identifier: Apache-2.0 */

#include "mem.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Blocks at least this large are cached; smaller ones come cheaply from the
 * heap anyway. */
#define CACHE_MIN_SIZE (64 * 1024)
/* Header before each block holding its capacity; keeps 16-byte alignment. */
#define HEADER 16

static size_t* header_of(void* p) { return (size_t*)((uint8_t*)p - HEADER); }

void wll_mem_init(wll_mem* m, size_t limit) {
  m->num_blocks = 0;
  m->cached = 0;
  m->limit = limit;
  m->budget = m->allocated = 0;
  m->exceeded = m->skip_optional = 0;
  m->reserve = NULL;
  m->reserve_context = NULL;
  m->refused = 0;
}

uint8_t* wll_mem_output(wll_mem* m, size_t bytes) {
  if (!m || !m->reserve) return malloc(bytes);
  uint8_t* dst = m->reserve(m->reserve_context, bytes);
  if (!dst) m->refused = 1;
  return dst;
}

static int smallest_block(const wll_mem* m) {
  int smallest = 0;
  for (int i = 1; i < m->num_blocks; ++i) {
    if (m->blocks[i].cap < m->blocks[smallest].cap) smallest = i;
  }
  return smallest;
}

static void drop_block(wll_mem* m, int i) {
  if (m->budget) m->allocated -= m->blocks[i].cap;
  free(m->blocks[i].base);
  m->cached -= m->blocks[i].cap;
  m->blocks[i] = m->blocks[--m->num_blocks];
}

/* Count payload capacity, including reusable blocks. Evict idle blocks
 * before refusing a new allocation. A declined optional accelerator is
 * harmless if the caller completes using the serial implementation. */
static int make_room(wll_mem* m, size_t extra) {
  while (extra > m->budget - m->allocated) {
    if (!m->num_blocks) {
      m->exceeded = 1;
      return 0;
    }
    drop_block(m, smallest_block(m));
  }
  return 1;
}

int wll_mem_claim(wll_mem* m, size_t bytes) {
  if (!m || !m->budget) return 1;
  if (!make_room(m, bytes)) return 0;
  m->allocated += bytes;
  return 1;
}

void wll_mem_unclaim(wll_mem* m, size_t bytes) {
  if (m && m->budget) m->allocated -= bytes;
}

void* wll_mem_resize(wll_mem* m, void* p, size_t size) {
  size_t* old = p ? header_of(p) : NULL;
  const size_t cap = old ? *old : 0;
  if (size > SIZE_MAX - HEADER) return NULL;
  if (m && m->budget && size > cap && !make_room(m, size - cap)) return NULL;
  size_t* base = (size_t*)realloc(old, size + HEADER);
  if (!base) return NULL;
  *base = size;
  if (m && m->budget) m->allocated = m->allocated - cap + size;
  return (uint8_t*)base + HEADER;
}

void wll_mem_discard(wll_mem* m, void* p) {
  if (p) {
    size_t* base = header_of(p);
    if (m && m->budget) m->allocated -= *base;
    free(base);
  }
}

void* wll_mem_alloc(wll_mem* m, size_t size) {
  if (m != NULL && size >= CACHE_MIN_SIZE) {
    /* Smallest cached block that fits. */
    int best = -1;
    for (int i = 0; i < m->num_blocks; ++i) {
      if (m->blocks[i].cap >= size &&
          (best < 0 || m->blocks[i].cap < m->blocks[best].cap)) {
        best = i;
      }
    }
    if (best >= 0) {
      void* base = m->blocks[best].base;
      m->cached -= m->blocks[best].cap;
      m->blocks[best] = m->blocks[--m->num_blocks];
      return (uint8_t*)base + HEADER;
    }
  }
  return wll_mem_resize(m, NULL, size);
}

void* wll_mem_calloc(wll_mem* m, size_t n, size_t size) {
  if (size != 0 && n > SIZE_MAX / size) return NULL;
  void* p = wll_mem_alloc(m, n * size);
  if (p != NULL) memset(p, 0, n * size);
  return p;
}

void wll_mem_free(wll_mem* m, void* p) {
  if (p == NULL) return;
  void* base = header_of(p);
  const size_t cap = *(size_t*)base;
  if (m == NULL || cap < CACHE_MIN_SIZE || cap > m->limit) {
    wll_mem_discard(m, p);
    return;
  }
  while (m->num_blocks == WLL_MEM_CACHED_BLOCKS ||
         cap > m->limit - m->cached) {
    /* Make room by dropping the smallest block, unless this one is smaller. */
    const int smallest = smallest_block(m);
    if (m->blocks[smallest].cap >= cap) {
      wll_mem_discard(m, p);
      return;
    }
    drop_block(m, smallest);
  }
  m->blocks[m->num_blocks].base = base;
  m->blocks[m->num_blocks].cap = cap;
  ++m->num_blocks;
  m->cached += cap;
}

void wll_mem_release(wll_mem* m) {
  while (m->num_blocks) drop_block(m, m->num_blocks - 1);
}

void wll_mem_set_limit(wll_mem* m, size_t limit) {
  m->limit = limit;
  while (m->cached > limit) drop_block(m, smallest_block(m));
}
