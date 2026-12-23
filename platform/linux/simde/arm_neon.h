/* Translate the NEON spellings to x86. Only the x86-64 builds put this
 * folder on the include path. Arm builds use the compiler's own header.
 * Native x86 intrinsic names stay available to the SSE2 and AVX2 code. */
#include "../../x86/neon.h"
