// SPDX-License-Identifier: Apache-2.0
#include "core/workspace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                              \
    if (!(condition)) {                                                   \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);    \
        exit(EXIT_FAILURE);                                               \
    }                                                                     \
} while (0)

static void check_zero(const unsigned char *p, size_t bytes)
{
    CHECK(p && (uintptr_t)p % _Alignof(max_align_t) == 0);
    for (size_t i = 0; i < bytes; ++i)
        CHECK(p[i] == 0);
}

static void test_uncached(void)
{
    qw_workspace space = {0};
    for (int i = 0; i < 2; ++i) {
        qw_workspace *s = i ? &space : NULL;
        void *ptr = qw_scratch(s, 7);
        CHECK(ptr && (uintptr_t)ptr % _Alignof(max_align_t) == 0);
        qw_drop(s, ptr);
        ptr = qw_scratch_zero(s, 9, 3);
        check_zero(ptr, 27);
        qw_drop(s, ptr);
        qw_drop(s, NULL);
        CHECK(!qw_scratch(s, (size_t)PTRDIFF_MAX + 1));
        CHECK(!qw_scratch_zero(s, SIZE_MAX / 4 + 1, 4));
        CHECK(!qw_scratch_zero(s, 1, SIZE_MAX));
        CHECK(!space.allocated && !space.cached && !space.exceeded);
    }
}

static void test_reuse(void)
{
    qw_workspace s;
    qw_workspace_init(&s, 256);
    CHECK(!s.budget && !s.allocated && !s.cached && !s.exceeded);
    CHECK(!s.skip_optional && !s.refused && !s.reserve && !s.reserve_context);
    void *small = qw_scratch(&s, 96);
    void *large = qw_scratch(&s, 112);
    CHECK(small && large && small != large && s.allocated == 208);
    memset(small, 0xa5, 96);
    qw_drop(&s, small);
    qw_drop(&s, large);
    CHECK(s.cached == 208 && s.allocated == 208);
    void *reused = qw_scratch_zero(&s, 12, 8);
    CHECK(reused == small && s.cached == 112 && s.allocated == 208);
    check_zero(reused, 96);
    CHECK(qw_scratch(&s, 100) == large);
    CHECK(!s.cached && s.allocated == 208);
    qw_drop(&s, large);
    qw_drop(&s, reused);

    qw_workspace_trim(&s, 100);
    CHECK(s.cached == 96 && s.allocated == 96);
    CHECK(qw_scratch(&s, 96) == small);
    qw_drop(&s, small);
    qw_workspace_trim(&s, 0);
    CHECK(!s.cached && !s.allocated);
    small = qw_scratch(&s, 8);
    CHECK(small && s.allocated == 8);
    qw_drop(&s, small);
    CHECK(!s.cached && !s.allocated);
}

static void test_budget(void)
{
    qw_workspace s;
    qw_workspace_init(&s, 4096);
    s.budget = 4096;
    void *image = qw_scratch(&s, 4095);
    CHECK(image && !qw_scratch(&s, 2) && s.exceeded);
    void *tail = qw_scratch(&s, 1);
    CHECK(tail && s.exceeded && s.allocated == s.budget);
    qw_drop(&s, image);
    qw_drop(&s, tail);
    CHECK(s.cached == s.budget);

    s.exceeded = 0;
    s.budget = 64;
    CHECK(qw_scratch(&s, 1) == tail);
    CHECK(s.cached == 0 && s.allocated == 1);
    image = qw_scratch(&s, 63);
    CHECK(image && s.allocated == 64 && !s.exceeded);
    qw_drop(&s, image);
    qw_drop(&s, tail);

    /* A larger cached buffer must not consume the last byte of a new job. */
    image = qw_scratch(&s, 64);
    CHECK(image && s.allocated == 64 && !s.cached);
    qw_drop(&s, image);
    image = qw_scratch(&s, 63);
    tail = qw_scratch_zero(&s, 1, 1);
    CHECK(image && tail && !s.exceeded && s.allocated == 64);
    CHECK(!qw_scratch(&s, 1) && s.exceeded);
    qw_drop(&s, tail);
    qw_drop(&s, image);
    s.exceeded = 0;
    s.budget = 8;
    CHECK(!qw_scratch(&s, 9) && s.exceeded && s.allocated <= 8);
    qw_workspace_clear(&s);
    CHECK(!s.cached && !s.allocated && s.budget == 8 && s.exceeded);
}

static void test_many_buffers(void)
{
    qw_workspace s;
    qw_workspace_init(&s, 512);
    void *p[QW_WORKSPACE_SLOTS + 9];
    const size_t count = sizeof(p) / sizeof(*p);
    s.budget = QW_WORKSPACE_SLOTS + 1;
    for (size_t i = 0; i < QW_WORKSPACE_SLOTS; ++i) {
        p[i] = qw_scratch_zero(&s, 1, 1);
        check_zero(p[i], 1);
    }
    CHECK(!qw_scratch(&s, 1) && s.exceeded);
    s.budget = 4096;
    for (size_t i = QW_WORKSPACE_SLOTS; i < count; ++i) {
        p[i] = qw_scratch_zero(&s, 7, 3);
        check_zero(p[i], 21);
    }
    CHECK(s.allocated > QW_WORKSPACE_SLOTS + 9 * 21 && s.allocated <= s.budget);
    for (size_t i = 0; i < count; i += 2)
        qw_drop(&s, p[i]);
    void *extra = qw_scratch(&s, 37);
    CHECK(extra && s.allocated <= s.budget);
    for (size_t i = 1; i < count; i += 2)
        qw_drop(&s, p[i]);
    qw_drop(&s, extra);
    CHECK(s.allocated == s.cached && s.cached <= 512);
    qw_workspace_clear(&s);
    CHECK(!s.allocated && !s.cached);
}

typedef struct {
    uint8_t bytes[32];
    int calls;
} output_buffer;

static uint8_t *reserve_buffer(void *context, size_t bytes)
{
    output_buffer *out = context;
    ++out->calls;
    return bytes <= sizeof(out->bytes) ? out->bytes : NULL;
}

static void test_output(void)
{
    qw_workspace s = {0};
    s.budget = 1;
    uint8_t *file = qw_output(NULL, 33);
    CHECK(file);
    free(file);
    file = qw_output(&s, 33);
    CHECK(file && !s.allocated && !s.cached && !s.exceeded);
    free(file);
    output_buffer buffer = {0};
    s.skip_optional = 1;
    s.reserve = reserve_buffer;
    s.reserve_context = &buffer;
    CHECK(qw_output(&s, 32) == buffer.bytes && !s.refused && buffer.calls == 1);
    CHECK(!qw_output(&s, 33) && s.refused && buffer.calls == 2);
    qw_workspace_clear(&s);
    CHECK(s.reserve == reserve_buffer && s.reserve_context == &buffer);
    CHECK(s.skip_optional && !s.allocated && !s.cached && s.refused);
}

int main(void)
{
    qw_encode_options options = QW_ENCODE_OPTIONS_INIT;
    CHECK(!options.lossless && options.quality == 75 && options.effort == 1);
    test_uncached();
    test_reuse();
    test_budget();
    test_many_buffers();
    test_output();
    puts("Workspace tests passed");
    return 0;
}
