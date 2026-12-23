/* Translate the NEON spellings to x86. Only the x86-64 builds put this
 * folder on the include path. Arm builds use the compiler's own header.
 * Native x86 intrinsic names stay available to the SSE2 and AVX2 code. */
#define SIMDE_ARM_NEON_A32V7_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A32V8_ENABLE_NATIVE_ALIASES
#define SIMDE_ARM_NEON_A64V8_ENABLE_NATIVE_ALIASES
#include <simde/arm/neon.h>
