/* SPDX-License-Identifier: Apache-2.0 */
/* Included before every source of the library in allocations.c's program. */
#include <stdlib.h>
void *test_malloc(size_t size);
void *test_calloc(size_t count, size_t size);
void *test_realloc(void *p, size_t size);
void test_free(void *p);
#define malloc test_malloc
#define calloc test_calloc
#define realloc test_realloc
#define free test_free
