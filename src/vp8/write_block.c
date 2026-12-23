/* SPDX-License-Identifier: Apache-2.0 */
/* The baseline transform lives with the writer. CMake compiles this unit
 * only for the additional x86-64 instruction sets. All variants borrow the
 * same read-only frame tables, without duplicating the entropy writer. */
#ifdef QW_BLOCK_KERNEL
#include <stdlib.h>
#include "vp8/write_blocks.h"
#endif
