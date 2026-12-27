/* SPDX-License-Identifier: Apache-2.0
 * Synchronous Node-API binding. Borrowed byte spans are live only for a call.
 * The codec calls reserve on the calling thread, never on a worker. */
#include <node_api.h>
#include <webp/quickwebp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct {
  qw_encoder *enc;
  qw_decoder *dec;
  size_t max_pixels, max_input, workspace;
  int threads;
} Codec;

typedef struct {
  uint8_t *data;
  size_t size;
} Span;

static const napi_type_tag codec_tag = {UINT64_C(0xb32e4661eea64198),
                                        UINT64_C(0x9b6cc9d38c401ee5)};

static napi_value failure(napi_env env) {
  bool pending = false;
  if (napi_is_exception_pending(env, &pending) == napi_ok && !pending)
    napi_throw_error(env, "ERR_QUICKWEBP_RUNTIME", "Native binding failed");
  return NULL;
}

#define CHECK(expr) do { if ((expr) != napi_ok) return failure(env); } while (0)

static napi_value invalid(napi_env env, const char *why) {
  napi_throw_type_error(env, "ERR_INVALID_ARG_TYPE", why);
  return NULL;
}

static napi_value range(napi_env env, const char *why) {
  napi_throw_range_error(env, "ERR_OUT_OF_RANGE", why);
  return NULL;
}

static napi_value codec_error(napi_env env, qw_status status) {
  const char *code;
  switch (status) {
    case QW_ERR_INVALID_ARG: code = "ERR_QUICKWEBP_ARGUMENT"; break;
    case QW_ERR_OUT_OF_MEMORY: code = "ERR_QUICKWEBP_MEMORY"; break;
    case QW_ERR_INVALID_DATA: code = "ERR_QUICKWEBP_DATA"; break;
    case QW_ERR_UNSUPPORTED: code = "ERR_QUICKWEBP_UNSUPPORTED"; break;
    case QW_ERR_LIMIT: code = "ERR_QUICKWEBP_LIMIT"; break;
    case QW_ERR_DIMENSIONS: code = "ERR_QUICKWEBP_DIMENSIONS"; break;
    case QW_ERR_PARTITION: code = "ERR_QUICKWEBP_PARTITION"; break;
    default: code = "ERR_QUICKWEBP"; break;
  }
  napi_throw_error(env, code, qw_status_str(status));
  return NULL;
}

static napi_value too_small(napi_env env, size_t required) {
  napi_value code, message, error, size;
  CHECK(napi_create_string_utf8(env, "ERR_QUICKWEBP_OUTPUT", NAPI_AUTO_LENGTH, &code));
  CHECK(napi_create_string_utf8(env, "Output buffer too small", NAPI_AUTO_LENGTH, &message));
  CHECK(napi_create_range_error(env, code, message, &error));
  CHECK(napi_create_double(env, (double)required, &size));
  const napi_property_descriptor property = {
    .utf8name = "required", .value = size, .attributes = napi_enumerable
  };
  CHECK(napi_define_properties(env, error, 1, &property));
  CHECK(napi_throw(env, error));
  return NULL;
}

/* Validate before converting. Node-API's uint32 conversion wraps large values. */
static bool number(napi_env env, napi_value value, size_t min, size_t max,
                   size_t *out) {
  double n;
  if (napi_get_value_double(env, value, &n) != napi_ok ||
      !(n >= (double)min && n <= (double)max) || (double)(size_t)n != n)
    return false;
  *out = (size_t)n;
  return true;
}

static bool bytes(napi_env env, napi_value value, Span *span) {
  bool is_view, is_buffer;
  void *data;
  if (napi_is_typedarray(env, value, &is_view) != napi_ok) return false;
  napi_value backing = value;
  if (is_view) {
    napi_typedarray_type type;
    if (napi_get_typedarray_info(env, value, &type, &span->size, &data,
                                 &backing, NULL) != napi_ok ||
        (type != napi_uint8_array && type != napi_uint8_clamped_array))
      return false;
  }
  /* Reject shared memory. Another thread must not change input mid-decode. */
  if (napi_is_arraybuffer(env, backing, &is_buffer) != napi_ok || !is_buffer)
    return false;
  if (!is_view &&
      napi_get_arraybuffer_info(env, value, &data, &span->size) != napi_ok)
    return false;
  span->data = data;
  return data || !span->size;
}

static bool overlaps(Span a, Span b) {
  uintptr_t x = (uintptr_t)a.data, y = (uintptr_t)b.data;
  if (!a.size || !b.size) return false;
  return x <= y ? y - x < a.size : x - y < b.size;
}

static void release(Codec *codec) {
  qw_encoder_free(codec->enc);
  qw_decoder_free(codec->dec);
  codec->enc = NULL;
  codec->dec = NULL;
}

static void finalize(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  release(data);
  free(data);
}

static napi_value create(napi_env env, napi_callback_info info) {
  napi_value args[5], handle;
  size_t count = 5, threads, pixels, input, workspace, cache;
  const size_t max = 9007199254740991ULL;
  CHECK(napi_get_cb_info(env, info, &count, args, NULL, NULL));
  if (count != 5 || !number(env, args[0], 0, QW_MAX_WORKERS, &threads))
    return range(env, "threads must be an integer from 0 to 16");
  if (!number(env, args[1], 1, max, &pixels) ||
      !number(env, args[2], 1, max, &input) ||
      !number(env, args[3], 1, max, &workspace) ||
      !number(env, args[4], 0, max, &cache))
    return range(env, "Limits must be positive safe integers, or zero for cacheLimit");
  CHECK(napi_create_object(env, &handle));
  CHECK(napi_type_tag_object(env, handle, &codec_tag));
  Codec *c = malloc(sizeof(*c));
  if (!c) return codec_error(env, QW_ERR_OUT_OF_MEMORY);
  *c = (Codec){qw_encoder_new(), qw_decoder_new(), pixels, input, workspace, (int)threads};
  if (!c->enc || !c->dec) {
    finalize(env, c, NULL);
    return codec_error(env, QW_ERR_OUT_OF_MEMORY);
  }
  qw_encoder_set_threads(c->enc, (int)threads);
  qw_decoder_set_threads(c->dec, (int)threads);
  qw_decoder_set_limits(c->dec, pixels, input, workspace);
  qw_encoder_set_cache_limit(c->enc, cache);
  qw_decoder_set_cache_limit(c->dec, cache);
  if (napi_wrap(env, handle, c, finalize, NULL, NULL) != napi_ok) {
    finalize(env, c, NULL);
    return failure(env);
  }
  return handle;
}

static Codec *arguments(napi_env env, napi_callback_info info, size_t expected,
                        napi_value *args) {
  size_t count = expected;
  bool matches = false;
  void *data = NULL;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != expected ||
      napi_check_object_type_tag(env, args[0], &codec_tag, &matches) != napi_ok ||
      !matches || napi_unwrap(env, args[0], &data) != napi_ok || !data) {
    invalid(env, "Invalid codec handle or argument count");
    return NULL;
  }
  Codec *c = data;
  if (!c->enc && expected != 1) {
    napi_throw_error(env, "ERR_QUICKWEBP_CLOSED", "Codec is closed");
    return NULL;
  }
  return c;
}

static napi_value close_codec(napi_env env, napi_callback_info info) {
  napi_value handle, result;
  Codec *c = arguments(env, info, 1, &handle);
  if (!c) return NULL;
  release(c);
  CHECK(napi_get_undefined(env, &result));
  return result;
}

typedef struct {
  napi_env env;
  napi_value buffer;
  Span dest;
  size_t required;
  bool into;
} Output;

/* Keep the runtime's uninitialized allocation for full overwrites. Expose a
 * plain Uint8Array over the same bytes so slice() makes a copy in both runtimes. */
static napi_status allocate_bytes(napi_env env, size_t size, void **data, napi_value *result) {
  napi_value buffer, backing;
  size_t offset;
  napi_status status = napi_create_buffer(env, size, data, &buffer);
  if (status != napi_ok) return status;
  status = napi_get_typedarray_info(env, buffer, NULL, NULL, NULL, &backing, &offset);
  if (status != napi_ok) return status;
  return napi_create_typedarray(env, napi_uint8_array, size, backing, offset, result);
}

static uint8_t *reserve(void *context, size_t size) {
  Output *out = context;
  out->required = size;
  if (out->into) return size <= out->dest.size ? out->dest.data : NULL;
  void *ptr = NULL;
  if (allocate_bytes(out->env, size, &ptr, &out->buffer) != napi_ok)
    return NULL;
  return ptr;
}

static napi_value encode(napi_env env, napi_callback_info info) {
  napi_value args[11], result;
  Codec *c = arguments(env, info, 11, args);
  if (!c) return NULL;
  Span src, lut = {0};
  Output output = {.env = env};
  size_t w, h, stride, effort, quality, levels, written;
  bool lossless;
  if (napi_get_value_bool(env, args[5], &lossless) != napi_ok)
    return invalid(env, "lossless must be a boolean");
  if (!number(env, args[6], 0, 100, &quality))
    return range(env, "quality must be an integer from 0 to 100");
  if (!number(env, args[7], 0, lossless ? 2 : 1, &effort))
    return range(env, "effort must be 0 or 1, or 2 for lossless");
  size_t limit = lossless ? QW_MAX_DIMENSION : QW_LOSSY_MAX_DIMENSION;
  if (!number(env, args[2], 1, limit, &w) || !number(env, args[3], 1, limit, &h))
    return range(env, "Invalid WebP dimensions");
  if (!number(env, args[4], 4 * w, UINT32_MAX, &stride))
    return range(env, "stride must hold a row of RGBA pixels");
  if (!bytes(env, args[1], &src)) return invalid(env, "Expected RGBA bytes");
  if (src.size < (h - 1) * stride + 4 * w) return range(env, "RGBA input too small");
  if (!number(env, args[8], 0, 256, &levels) || levels == 1)
    return range(env, "alphaLevels must be an integer from 2 to 256");
  napi_valuetype type;
  CHECK(napi_typeof(env, args[9], &type));
  if (type != napi_undefined &&
      (!bytes(env, args[9], &lut) || lut.size != 256))
    return invalid(env, "alphaLut must contain exactly 256 bytes");
  if ((levels && lut.data) || (lossless && (levels || lut.data)))
    return invalid(env, "Use a single alpha option in a lossy mode");
  CHECK(napi_typeof(env, args[10], &type));
  output.into = type != napi_undefined;
  if (output.into) {
    if (!bytes(env, args[10], &output.dest)) return invalid(env, "Expected output bytes");
    if (overlaps(src, output.dest) || overlaps(lut, output.dest))
      return range(env, "Input and output must not overlap");
  }

  if (levels) qw_encoder_set_alpha_levels(c->enc, (int)levels);
  else qw_encoder_set_alpha_lut(c->enc, lut.data);
  const qw_encode_options options = {lossless, (int)quality, (int)effort};
  qw_status status = qw_encoder_encode_to(c->enc, src.data, (int)w, (int)h,
      stride, &options, reserve, &output, &written);
  if (status == QW_ERR_OUTPUT)
    return output.into ? too_small(env, output.required) : failure(env);
  if (status != QW_OK) return codec_error(env, status);
  if (!output.into) return output.buffer;
  CHECK(napi_create_double(env, (double)written, &result));
  return result;
}

static napi_value decode(napi_env env, napi_callback_info info) {
  napi_value args[5], result, width, height, rgba = NULL;
  Codec *c = arguments(env, info, 5, args);
  if (!c) return NULL;
  Span input, output;
  size_t operation, stride;
  if (!number(env, args[2], 0, 2, &operation)) return invalid(env, "Unknown operation");
  if (!bytes(env, args[1], &input)) return invalid(env, "Expected WebP bytes");
  if (!input.size) return codec_error(env, QW_ERR_INVALID_DATA);
  if (input.size > c->max_input) return codec_error(env, QW_ERR_LIMIT);
  int w, h;
  qw_status status = qw_get_info(input.data, input.size, &w, &h);
  if (status != QW_OK) return codec_error(env, status);
  if ((size_t)w * h > c->max_pixels) return codec_error(env, QW_ERR_LIMIT);
  stride = 4u * w;
  if (operation == 2) {
    napi_valuetype type;
    CHECK(napi_typeof(env, args[4], &type));
    if (type != napi_undefined && !number(env, args[4], 4u * w, UINT32_MAX, &stride))
      return range(env, "stride must hold a row of RGBA pixels");
    if (!bytes(env, args[3], &output)) return invalid(env, "Expected output bytes");
    if (overlaps(input, output)) return range(env, "Input and output must not overlap");
    size_t required = (h - 1) * stride + 4u * w;
    if (output.size < required) return too_small(env, required);
  } else if (operation == 1) {
    void *ptr;
    status = qw_decoder_check(c->dec, input.data, input.size, NULL, NULL);
    if (status != QW_OK) return codec_error(env, status);
    CHECK(allocate_bytes(env, h * stride, &ptr, &rgba));
    output.data = ptr;
  }
  if (operation) {
    status = qw_decoder_decode(c->dec, input.data, input.size, output.data, w, h, stride);
    if (status != QW_OK) return codec_error(env, status);
  }
  CHECK(napi_create_object(env, &result));
  CHECK(napi_create_int32(env, w, &width));
  CHECK(napi_create_int32(env, h, &height));
  const napi_property_descriptor fields[] = {
    {.utf8name = "width", .value = width, .attributes = napi_default_jsproperty},
    {.utf8name = "height", .value = height, .attributes = napi_default_jsproperty},
    {.utf8name = "rgba", .value = rgba, .attributes = napi_default_jsproperty},
  };
  CHECK(napi_define_properties(env, result, rgba ? 3 : 2, fields));
  return result;
}

static bool animation_limits(napi_env env, Codec *c, napi_value frames, napi_value pixels,
                             qw_anim_limits *limits) {
  *limits = (qw_anim_limits){
      .pixels = c->max_pixels, .input_bytes = c->max_input, .workspace_bytes = c->workspace};
  return number(env, frames, 1, UINT32_MAX, &limits->frames) &&
         number(env, pixels, 1, 9007199254740991ULL, &limits->total_pixels);
}

/* Read duration before borrowing the byte view. Getting an array element can
 * run JS that changes or detaches an earlier ArrayBuffer. */
static napi_value encode_animation(napi_env env, napi_callback_info info) {
  napi_value args[12], result = NULL;
  Codec *c = arguments(env, info, 12, args);
  if (!c) return NULL;
  qw_anim_limits limits;
  size_t w, h, loops, bg, quality, effort, interval;
  uint32_t count;
  bool lossless;
  if (napi_get_array_length(env, args[1], &count) != napi_ok || !count)
    return invalid(env, "Expected a non-empty frame array");
  if (!number(env, args[2], 1, QW_MAX_DIMENSION, &w) ||
      !number(env, args[3], 1, QW_MAX_DIMENSION, &h) ||
      !number(env, args[4], 0, 65535, &loops) || !number(env, args[5], 0, UINT32_MAX, &bg) ||
      napi_get_value_bool(env, args[6], &lossless) != napi_ok ||
      !number(env, args[7], 0, 100, &quality) ||
      !number(env, args[8], 0, lossless ? 2 : 1, &effort) ||
      !number(env, args[9], 0, UINT32_MAX, &interval) ||
      !animation_limits(env, c, args[10], args[11], &limits))
    return range(env, "Invalid animation options");
  if (count > limits.frames || w * h > limits.total_pixels / count)
    return codec_error(env, QW_ERR_LIMIT);
  qw_anim_encoder *encoder = NULL;
  qw_status s =
      qw_anim_encoder_new((int)w, (int)h, (int)loops, (uint32_t)bg, &limits, &encoder);
  if (s) return codec_error(env, s);
  qw_anim_encoder_set_threads(encoder, c->threads);
  qw_anim_encoder_set_key_interval(encoder, interval);
  const qw_encode_options options = {lossless, (int)quality, (int)effort};
  for (uint32_t i = 0; i < count; i++) {
    napi_value frame, duration, rgba;
    size_t ms;
    Span src;
    if (napi_get_element(env, args[1], i, &frame) != napi_ok ||
        napi_get_named_property(env, frame, "duration", &duration) != napi_ok ||
        !number(env, duration, 0, 0xffffff, &ms) ||
        napi_get_named_property(env, frame, "rgba", &rgba) != napi_ok ||
        !bytes(env, rgba, &src) || src.size != 4 * w * h) {
      qw_anim_encoder_free(encoder);
      return invalid(env, "Expected packed RGBA and a 24-bit duration in milliseconds");
    }
    s = qw_anim_encoder_add(encoder, src.data, 4 * w, (int)ms, &options);
    if (s) break;
  }
  uint8_t *out = NULL;
  size_t size;
  if (!s) s = qw_anim_encoder_assemble(encoder, &out, &size);
  qw_anim_encoder_free(encoder);
  if (s) return codec_error(env, s);
  void *dest;
  napi_status status = allocate_bytes(env, size, &dest, &result);
  if (status == napi_ok) memcpy(dest, out, size);
  qw_free(out);
  return status == napi_ok ? result : failure(env);
}

static napi_status field(napi_env env, napi_value object, const char *name,
                         napi_value value) {
  const napi_property_descriptor property = {
      .utf8name = name, .value = value, .attributes = napi_default_jsproperty};
  return napi_define_properties(env, object, 1, &property);
}
static napi_value animation_result(napi_env env, qw_animation *a) {
  const qw_anim_info *info = qw_animation_info(a);
  napi_value result, frames, value;
  CHECK(napi_create_object(env, &result));
  CHECK(napi_create_uint32(env, info->width, &value));
  CHECK(field(env, result, "width", value));
  CHECK(napi_create_uint32(env, info->height, &value));
  CHECK(field(env, result, "height", value));
  CHECK(napi_create_uint32(env, info->loop_count, &value));
  CHECK(field(env, result, "loopCount", value));
  CHECK(napi_create_uint32(env, info->bgcolor, &value));
  CHECK(field(env, result, "bgcolor", value));
  CHECK(napi_create_array_with_length(env, info->frame_count, &frames));
  size_t size = 4 * (size_t)info->width * info->height;
  for (size_t i = 0; i < info->frame_count; i++) {
    const uint8_t *pixels;
    qw_status s = qw_animation_next(a, &pixels, NULL);
    if (s) return codec_error(env, s);
    napi_value frame, rgba;
    void *ptr;
    CHECK(allocate_bytes(env, size, &ptr, &rgba));
    memcpy(ptr, pixels, size);
    CHECK(napi_create_object(env, &frame));
    CHECK(field(env, frame, "rgba", rgba));
    CHECK(napi_create_uint32(env, qw_animation_frame(a, i)->duration_ms, &value));
    CHECK(field(env, frame, "duration", value));
    char index[24];
    snprintf(index, sizeof(index), "%zu", i);
    CHECK(field(env, frames, index, frame));
  }
  CHECK(field(env, result, "frames", frames));
  return result;
}
static napi_value decode_animation(napi_env env, napi_callback_info info) {
  napi_value args[4];
  Codec *c = arguments(env, info, 4, args);
  if (!c) return NULL;
  qw_anim_limits limits;
  if (!animation_limits(env, c, args[2], args[3], &limits))
    return range(env, "Invalid animation limits");
  Span input;
  if (!bytes(env, args[1], &input)) return invalid(env, "Expected WebP bytes");
  if (!input.size) return codec_error(env, QW_ERR_INVALID_DATA);
  qw_animation *a = NULL;
  qw_status s = qw_animation_open(input.data, input.size, &limits, &a);
  if (s) return codec_error(env, s);
  qw_animation_set_threads(a, c->threads);
  napi_value result = animation_result(env, a);
  qw_animation_free(a);
  return result;
}

NAPI_MODULE_INIT() {
  const napi_property_descriptor methods[] = {
    {.utf8name = "encodeAnimation", .method = encode_animation},
    {.utf8name = "decodeAnimation", .method = decode_animation},
    {.utf8name = "create", .method = create},
    {.utf8name = "close", .method = close_codec},
    {.utf8name = "encode", .method = encode},
    {.utf8name = "decode", .method = decode},
  };
  CHECK(napi_define_properties(env, exports, sizeof(methods) / sizeof(methods[0]), methods));
  return exports;
}
