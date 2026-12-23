/* Translate NEON spellings only. Leave the native x86 intrinsic names
 * available for the SSE2 and AVX2 implementations of equality16. */
#ifdef _MSC_VER
/* SIMDe defines macros such as __crc32b. With clang-cl, the compiler's own
 * functions of that name have to be declared first. */
#include <intrin.h>
#endif
#include "../x86/neon.h"
