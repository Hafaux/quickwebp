// SPDX-License-Identifier: Apache-2.0
#ifndef QUICKWEBP_WORKSPACE_H
#define QUICKWEBP_WORKSPACE_H

#include "webp/quickwebp.h"

#define QW_WORKSPACE_SLOTS 64

typedef struct qw_workspace_slot {
    void *data;
    size_t bytes;
} qw_workspace_slot;

typedef struct qw_workspace {
    size_t budget;
    size_t allocated;
    size_t cached;
    int exceeded;
    int skip_optional;
    int refused;
    qw_reserve_fn reserve;
    void *reserve_context;

    size_t idle_limit;
    size_t active_count;
    size_t idle_count;
    /* Active entries grow from the front, idle entries from the back. */
    qw_workspace_slot slots[QW_WORKSPACE_SLOTS];
} qw_workspace;

void qw_workspace_init(qw_workspace *space, size_t idle_bytes);
void qw_workspace_clear(qw_workspace *space);
void qw_workspace_trim(qw_workspace *space, size_t idle_bytes);
void *qw_scratch(qw_workspace *space, size_t bytes);
void *qw_scratch_zero(qw_workspace *space, size_t count, size_t item_size);
void qw_drop(qw_workspace *space, void *ptr);
uint8_t *qw_output(qw_workspace *space, size_t bytes);

#endif
