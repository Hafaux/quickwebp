/* libwebp 1.6 compatible interface for QuickWebP: common types.
 * The names, values and layouts are those of the public libwebp interface,
 * Copyright 2010 Google Inc., BSD-3-Clause. See NOTICE. */
#ifndef WEBP_WEBP_TYPES_H_
#define WEBP_WEBP_TYPES_H_

#include <stddef.h>
#include <stdint.h>
#ifndef _MSC_VER
#include <inttypes.h>
#endif

#if defined(_MSC_VER)
#define WEBP_INLINE __forceinline
#elif defined(__cplusplus) || !defined(__STRICT_ANSI__) || \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L)
#define WEBP_INLINE inline
#else
#define WEBP_INLINE
#endif

/* Define WEBP_ENABLE_NODISCARD to 1 to be warned about ignored results. */
#ifndef WEBP_NODISCARD
#define WEBP_NODISCARD
#if defined(WEBP_ENABLE_NODISCARD) && WEBP_ENABLE_NODISCARD
#if (defined(__cplusplus) && __cplusplus >= 201703L) || \
    (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#undef WEBP_NODISCARD
#define WEBP_NODISCARD [[nodiscard]]
#elif defined(__clang__) && defined(__has_attribute)
#if __has_attribute(warn_unused_result)
#undef WEBP_NODISCARD
#define WEBP_NODISCARD __attribute__((warn_unused_result))
#endif
#endif
#endif
#endif

#ifndef WEBP_EXTERN
#if defined(_WIN32) && defined(WEBP_DLL)
#define WEBP_EXTERN __declspec(dllexport)
#elif defined(__GNUC__) && __GNUC__ >= 4
#define WEBP_EXTERN extern __attribute__((visibility("default")))
#else
#define WEBP_EXTERN extern
#endif
#endif

/* Versions are compatible if their major parts agree. */
#define WEBP_ABI_IS_INCOMPATIBLE(a, b) (((a) >> 8) != ((b) >> 8))

#ifdef __cplusplus
extern "C" {
#endif

/* Returns NULL on failure. Release with WebPFree(). */
WEBP_NODISCARD WEBP_EXTERN void* WebPMalloc(size_t size);

/* Releases memory returned by WebPMalloc(), WebPDecode*() and WebPEncode*().
 * NULL is allowed. */
WEBP_EXTERN void WebPFree(void* ptr);

#ifdef __cplusplus
}
#endif

#endif /* WEBP_WEBP_TYPES_H_ */
