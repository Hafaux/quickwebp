// SPDX-License-Identifier: Apache-2.0
#include "workspace.h"

#include <stdlib.h>
#include <string.h>

/* Beyond the inline table, store the full charge just before the payload.
 * A union keeps the next byte aligned for any fundamental C type. */
typedef union {
    max_align_t alignment;
    size_t charge;
} spill_header;

void qw_workspace_init(qw_workspace *space, size_t idle_bytes)
{
    *space = (qw_workspace){0};
    space->idle_limit = idle_bytes;
}

/* Evict from the oldest end, compacting the survivors once. */
static void shrink_idle(qw_workspace *space, size_t bytes, size_t count)
{
    size_t kept = space->idle_count;
    qw_workspace_slot *first = space->slots + (QW_WORKSPACE_SLOTS - kept);
    while (space->cached > bytes || kept > count) {
        qw_workspace_slot slot = first[--kept];
        space->allocated -= slot.bytes;
        space->cached -= slot.bytes;
        free(slot.data);
    }
    if (kept && kept != space->idle_count) {
        memmove(space->slots + (QW_WORKSPACE_SLOTS - kept), first,
                kept * sizeof(*first));
    }
    space->idle_count = kept;
}

void qw_workspace_clear(qw_workspace *space)
{
    shrink_idle(space, 0, 0);
}

void qw_workspace_trim(qw_workspace *space, size_t idle_bytes)
{
    space->idle_limit = idle_bytes;
    if (space->budget && space->allocated > space->budget) {
        size_t active = space->allocated - space->cached;
        size_t room = active < space->budget ? space->budget - active : 0;
        if (idle_bytes > room)
            idle_bytes = room;
    }
    shrink_idle(space, idle_bytes, QW_WORKSPACE_SLOTS);
}

static void *deny_request(qw_workspace *space)
{
    if (space && space->budget) {
        space->exceeded = 1;
        /* The caller can lower the budget between operations. */
        if (space->allocated > space->budget)
            qw_workspace_trim(space, space->idle_limit);
    }
    return NULL;
}

static void *new_buffer(size_t bytes, int zero)
{
    if (bytes > (size_t)PTRDIFF_MAX)
        return NULL;
    return zero ? calloc(1, bytes) : malloc(bytes);
}

/* Exact matches keep the full decode budget available for later requests.
 * Without a cap, accept a close fit for varying encoder output sizes. */
static void *reuse(qw_workspace *space, size_t bytes)
{
    size_t first = QW_WORKSPACE_SLOTS - space->idle_count;
    size_t best = QW_WORKSPACE_SLOTS;
    size_t slack = space->budget ? 0 : bytes / 4;
    for (size_t i = first; i < QW_WORKSPACE_SLOTS; ++i) {
        size_t capacity = space->slots[i].bytes;
        if (capacity < bytes || capacity - bytes > slack)
            continue;
        best = i;
        if (capacity == bytes)
            break;
        slack = capacity - bytes - 1;
    }
    if (best == QW_WORKSPACE_SLOTS)
        return NULL;

    qw_workspace_slot slot = space->slots[best];
    space->slots[best] = space->slots[first];
    --space->idle_count;
    space->cached -= slot.bytes;
    space->slots[space->active_count++] = slot;
    return slot.data;
}

static void *acquire(qw_workspace *space, size_t bytes, int zero)
{
    if (!bytes)
        bytes = 1;
    if (!space)
        return new_buffer(bytes, zero);

    size_t active = space->allocated - space->cached;
    size_t cap = space->budget ? space->budget : SIZE_MAX;
    size_t prefix = space->active_count == QW_WORKSPACE_SLOTS
                        ? sizeof(spill_header) : 0;
    if (active > cap || bytes > cap - active || prefix > cap - active - bytes)
        return deny_request(space);
    size_t charge = bytes + prefix;
    if (charge > (size_t)PTRDIFF_MAX)
        return NULL;
    size_t room = cap - active - charge;

    if (space->idle_count) {
        void *ptr = reuse(space, bytes);
        if (ptr) {
            if (space->cached > room)
                shrink_idle(space, room, QW_WORKSPACE_SLOTS);
            return zero ? memset(ptr, 0, bytes) : ptr;
        }
        shrink_idle(space, room, QW_WORKSPACE_SLOTS - space->active_count - 1);
    }

    void *ptr = new_buffer(charge, zero);
    if (!ptr && space->idle_count) {
        qw_workspace_clear(space);
        ptr = new_buffer(charge, zero);
    }
    if (!ptr)
        return NULL;

    space->allocated += charge;
    if (prefix) {
        spill_header *header = ptr;
        header->charge = charge;
        return header + 1;
    }
    space->slots[space->active_count++] = (qw_workspace_slot){ptr, bytes};
    return ptr;
}

void *qw_scratch(qw_workspace *space, size_t bytes)
{
    return acquire(space, bytes, 0);
}

void *qw_scratch_zero(qw_workspace *space, size_t count, size_t item_size)
{
    if (count && item_size > SIZE_MAX / count)
        return deny_request(space);
    return acquire(space, count * item_size, 1);
}

void qw_drop(qw_workspace *space, void *ptr)
{
    if (!ptr)
        return;
    if (!space) {
        free(ptr);
        return;
    }

    size_t i = space->active_count;
    while (i && space->slots[i - 1].data != ptr)
        --i;
    if (!i) {
        spill_header *header = (spill_header *)ptr - 1;
        space->allocated -= header->charge;
        free(header);
        return;
    }

    qw_workspace_slot slot = space->slots[i - 1];
    space->slots[i - 1] = space->slots[--space->active_count];
    if (slot.bytes > space->idle_limit ||
        (space->budget && space->allocated > space->budget)) {
        space->allocated -= slot.bytes;
        free(slot.data);
        return;
    }
    size_t room = space->idle_limit - slot.bytes;
    if (space->cached > room)
        shrink_idle(space, room, QW_WORKSPACE_SLOTS);
    space->slots[QW_WORKSPACE_SLOTS - ++space->idle_count] = slot;
    space->cached += slot.bytes;
}

uint8_t *qw_output(qw_workspace *space, size_t bytes)
{
    if (space && space->reserve) {
        uint8_t *ptr = space->reserve(space->reserve_context, bytes);
        if (!ptr)
            space->refused = 1;
        return ptr;
    }
    return new_buffer(bytes ? bytes : 1, 0);
}
