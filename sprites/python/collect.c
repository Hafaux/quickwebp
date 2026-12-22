/* SPDX-License-Identifier: Apache-2.0
 * Optional CPython accelerator. Binds and packs draw commands. Rendering
 * and bitstream inspection remain in the independently usable C library. */
#define PY_SSIZE_T_CLEAN
#define Py_LIMITED_API 0x030a0000
#include <Python.h>
#include <limits.h>
#include <math.h>
#include <string.h>

#include "raster.h"

static int coordinate(PyObject* value, int* out) {
  if (!PyLong_CheckExact(value)) {
    PyErr_SetString(PyExc_TypeError, "Coordinates must be integers");
    return -1;
  }
  int overflow = 0;
  long n = PyLong_AsLongAndOverflow(value, &overflow);
  if (overflow || n < INT_MIN || n > INT_MAX) {
    PyErr_SetString(PyExc_ValueError, "Coordinates must fit in signed 32 bits");
    return -1;
  }
  *out = (int)n;
  return 0;
}

/* Return a new reference that keeps the borrowed input address valid. */
static PyObject* source(PyObject* src, PyObject* raw, PyObject* encoded,
                        PyObject* base, PyObject* key, qs_command* op);

static PyObject* decode_row(PyObject* row, PyObject* raw, PyObject* encoded,
                            PyObject* base, PyObject* key, qs_command* op) {
  Py_ssize_t n = PyTuple_Size(row);
  if (n < 3 || n > 4) {
    PyErr_SetString(PyExc_ValueError,
                    "Expected (source, x, y[, clockwise_degrees])");
    return NULL;
  }
  if (coordinate(PyTuple_GetItem(row, 1), &op->x) ||
      coordinate(PyTuple_GetItem(row, 2), &op->y))
    return NULL;
  if (n == 4) {
    PyObject* angle = PyTuple_GetItem(row, 3);
    if (!PyFloat_CheckExact(angle) && !PyLong_CheckExact(angle)) {
      PyErr_SetString(PyExc_ValueError, "Use finite clockwise degrees");
      return NULL;
    }
    op->angle = PyFloat_AsDouble(angle);
    if (op->angle == -1. && PyErr_Occurred()) return NULL;
    if (!isfinite(op->angle)) {
      PyErr_SetString(PyExc_ValueError, "Use finite clockwise degrees");
      return NULL;
    }
  }
  return source(PyTuple_GetItem(row, 0), raw, encoded, base, key, op);
}
static PyObject* source(PyObject* src, PyObject* raw, PyObject* encoded,
                        PyObject* base, PyObject* key, qs_command* op) {
  if (PyBytes_CheckExact(src)) {
    op->src.data = (uint8_t*)PyBytes_AsString(src);
    op->src.length = (size_t)PyBytes_Size(src);
    op->flags |= QS_WEBP;
    Py_INCREF(src);
    return src;
  }
  if ((PyObject*)Py_TYPE(src) != raw && (PyObject*)Py_TYPE(src) != encoded) {
    int valid = PyObject_IsInstance(src, base);
    if (valid <= 0) {
      if (!valid)
        PyErr_SetString(PyExc_TypeError,
                        "Expected a Surface, WebP or lossless WebP bytes");
      return NULL;
    }
  }
  PyObject* stamp = PyObject_GetAttr(src, key);
  if (!stamp) return NULL;
  if (!PyTuple_CheckExact(stamp) || PyTuple_Size(stamp) != 4) goto bad;
  PyObject* view = PyTuple_GetItem(stamp, 0);
  if (!PyBytes_CheckExact(view) ||
      PyBytes_Size(view) != (Py_ssize_t)sizeof(qs_view))
    goto bad;
  memcpy(&op->src, PyBytes_AsString(view), sizeof(qs_view));
  op->sw = op->width = op->src.width;
  op->sh = op->height = op->src.height;
  if (!op->src.stride) op->flags |= QS_WEBP;
  return stamp;
bad:
  Py_DECREF(stamp);
  PyErr_SetString(PyExc_ValueError, "Invalid source descriptor");
  return NULL;
}

static PyObject* collect(PyObject* self, PyObject* args) {
  (void)self;
  PyObject *rows, *raw, *encoded, *base, *key;
  int flags, opacity, extrude, views = 0;
  if (!PyArg_ParseTuple(args, "O!OOOOiii|p", &PyTuple_Type, &rows, &raw,
                        &encoded, &base, &key, &flags, &opacity, &extrude,
                        &views))
    return NULL;
  Py_ssize_t count = PyTuple_Size(rows);
  if (count > PY_SSIZE_T_MAX / (Py_ssize_t)sizeof(qs_command))
    return PyErr_NoMemory();
  PyObject* pins = PyTuple_New(count);
  if (!pins) return NULL;
  const size_t size = views ? sizeof(qs_view) : sizeof(qs_command);
  PyObject* data = PyBytes_FromStringAndSize(NULL, count * (Py_ssize_t)size);
  if (!data) {
    Py_DECREF(pins);
    return NULL;
  }
  char* dest = PyBytes_AsString(data);
  for (Py_ssize_t i = 0; i < count; i++) {
    PyObject* row = PyTuple_GetItem(rows, i);
    PyObject* temp = NULL;
    if (!views && !PyTuple_CheckExact(row)) {
      temp = PySequence_Tuple(row);
      if (!temp) goto failed;
      row = temp;
    }
    qs_command op;
    memset(&op, 0, sizeof(op));
    op.flags = flags;
    op.opacity = opacity;
    op.extrude = extrude;
    PyObject* owner = views ? source(row, raw, encoded, base, key, &op)
                            : decode_row(row, raw, encoded, base, key, &op);
    Py_XDECREF(temp);
    if (!owner || PyTuple_SetItem(pins, i, owner)) goto failed;
    memcpy(dest, &op, size);
    dest += size;
  }
  PyObject* result = PyTuple_Pack(2, pins, data);
  Py_DECREF(pins);
  Py_DECREF(data);
  return result;
failed:
  Py_DECREF(pins);
  Py_DECREF(data);
  return NULL;
}
/* Collect many draws from a single atlas. Only the atlas needs to be pinned,
 * independent of the number of placements. Coordinates refer to the original
 * untrimmed sprite, even if its stored rectangle was rotated to save space. */
static int frame_row(PyObject* row, PyObject* slots, const char* data,
                     Py_ssize_t count, qs_command* op) {
  Py_ssize_t n = PyTuple_Size(row);
  if (n != 3 && n != 4) {
    PyErr_SetString(PyExc_ValueError,
                    "Expected (name, x, y[, clockwise_degrees])");
    return -1;
  }
  PyObject* name = PyTuple_GetItem(row, 0);
  if (!PyUnicode_CheckExact(name)) {
    PyErr_SetString(PyExc_TypeError, "Use a string frame name");
    return -1;
  }
  PyObject* value = PyDict_GetItemWithError(slots, name);
  if (!value) {
    if (!PyErr_Occurred()) PyErr_SetObject(PyExc_KeyError, name);
    return -1;
  }
  Py_ssize_t index = PyLong_AsSsize_t(value);
  if (index < 0 || index >= count) {
    PyErr_SetString(PyExc_ValueError, "Bad frame index");
    return -1;
  }
  qs_frame f;
  memcpy(&f, data + (size_t)index * sizeof(f), sizeof(f));
  int x, y;
  double angle = 0;
  if (coordinate(PyTuple_GetItem(row, 1), &x) ||
      coordinate(PyTuple_GetItem(row, 2), &y))
    return -1;
  if (n == 4) {
    PyObject* a = PyTuple_GetItem(row, 3);
    if (!PyLong_CheckExact(a) && !PyFloat_CheckExact(a)) {
      PyErr_SetString(PyExc_ValueError, "Use finite clockwise degrees");
      return -1;
    }
    angle = PyFloat_AsDouble(a);
    if (angle == -1. && PyErr_Occurred()) return -1;
    if (!isfinite(angle)) {
      PyErr_SetString(PyExc_ValueError, "Use finite clockwise degrees");
      return -1;
    }
    if (angle >= 360. || angle <= -360.) angle = fmod(angle, 360.);
    if (angle < 0.) angle += 360.;
    if (angle == 360.) angle = 0.;
  }
  if (!f.sw || !f.sh) return 0;
  const int turn = (int)(angle / 90.);
  if (angle != turn * 90.) {
    if (f.x < 0 || f.y < 0 || !qs_valid_dimension(f.w) ||
        !qs_valid_dimension(f.h) || f.x > op->src.width - f.w ||
        f.y > op->src.height - f.h) {
      PyErr_SetString(PyExc_ValueError, "Frame outside sheet");
      return -1;
    }
    op->x = x;
    op->y = y;
    op->angle = angle;
    op->width = f.original_w;
    op->height = f.original_h;
    if (!f.rotated && f.sw == f.original_w && f.sh == f.original_h) {
      op->sx = f.x;
      op->sy = f.y;
      op->sw = f.sw;
      op->sh = f.sh;
    } else {
      op->src.data += f.y * op->src.stride + 4 * f.x;
      op->src.width = f.w;
      op->src.height = f.h;
      op->src.length = (f.h - 1) * op->src.stride + 4 * f.w;
      op->flags |= QS_FRAME | (f.rotated ? QS_STORED_90 : 0);
      op->sx = f.sx;
      op->sy = f.sy;
      op->sw = f.original_w;
      op->sh = f.original_h;
    }
    return 1;
  }
  int64_t u = (int64_t)f.original_w - f.sx - f.sw;
  int64_t v = (int64_t)f.original_h - f.sy - f.sh;
  int64_t dx[] = {f.sx, v, u, f.sy};
  int64_t dy[] = {f.sy, f.sx, v, u};
  int64_t tx = dx[turn] + x, ty = dy[turn] + y;
  if (tx < INT_MIN || tx > INT_MAX || ty < INT_MIN || ty > INT_MAX) {
    PyErr_SetString(PyExc_ValueError,
                    "Frame coordinates exceed signed 32 bits");
    return -1;
  }
  op->x = (int)tx;
  op->y = (int)ty;
  op->sx = f.x;
  op->sy = f.y;
  op->sw = op->width = f.w;
  op->sh = op->height = f.h;
  op->angle = (turn - (f.rotated != 0)) * 90;
  return 1;
}

static PyObject* collect_frames(PyObject* self, PyObject* args) {
  (void)self;
  PyObject *rows, *slots, *frames, *view;
  qs_command op;
  memset(&op, 0, sizeof(op));
  if (!PyArg_ParseTuple(args, "O!O!O!O!ii", &PyTuple_Type, &rows, &PyDict_Type,
                        &slots, &PyBytes_Type, &frames, &PyBytes_Type, &view,
                        &op.flags, &op.opacity))
    return NULL;
  Py_ssize_t n = PyTuple_Size(rows), length = PyBytes_Size(frames);
  if (n > PY_SSIZE_T_MAX / (Py_ssize_t)sizeof(qs_command))
    return PyErr_NoMemory();
  if (length % sizeof(qs_frame) ||
      PyBytes_Size(view) != (Py_ssize_t)sizeof(qs_view)) {
    PyErr_SetString(PyExc_ValueError, "Invalid atlas descriptor");
    return NULL;
  }
  memcpy(&op.src, PyBytes_AsString(view), sizeof(qs_view));
  if (!qs_valid_view(&op.src)) {
    PyErr_SetString(PyExc_ValueError, "Invalid sheet view");
    return NULL;
  }
  const int flags = op.flags;
  const qs_view sheet = op.src;
  const char* data = PyBytes_AsString(frames);
  PyObject* output =
      PyBytes_FromStringAndSize(NULL, n * (Py_ssize_t)sizeof(op));
  if (!output) return NULL;
  char* dest = PyBytes_AsString(output);
  Py_ssize_t used = 0;
  for (Py_ssize_t i = 0; i < n; ++i) {
    PyObject* row = PyTuple_GetItem(rows, i);
    PyObject* temp = NULL;
    if (!PyTuple_CheckExact(row)) {
      temp = PySequence_Tuple(row);
      if (!temp) goto failed;
      row = temp;
    }
    op.src = sheet;
    op.flags = flags;
    int keep = frame_row(row, slots, data, length / sizeof(qs_frame), &op);
    Py_XDECREF(temp);
    if (keep < 0) goto failed;
    if (!keep) continue;
    memcpy(dest + used, &op, sizeof(op));
    used += sizeof(op);
  }
  if (used == PyBytes_Size(output)) return output;
  PyObject* short_list = PyBytes_FromStringAndSize(dest, used);
  Py_DECREF(output);
  return short_list;
failed:
  Py_DECREF(output);
  return NULL;
}

/* A process can load more than one renderer, e.g. two builds with
 * different private plan layouts. Only use the direct call when its
 * linked symbol is the exact function that owns this Python wrapper. */
static PyObject* renderer_address(PyObject* module, PyObject* unused) {
  (void)module;
  (void)unused;
  return PyLong_FromVoidPtr((void*)qs_render);
}

/* Keep the immutable drawing parameters and their Python owners together.
 * The native plan still performs overlap and geometry checks on every use. */
typedef struct {
  qs_context* context;
  const qs_plan* plan;
  qs_view target;
  int clear;
  uint32_t color;
  uint64_t thread;
} replay_args;

static const char replay_tag[] = "quicksprites.replay";

static void drop_replay(PyObject* capsule) {
  PyMem_Free(PyCapsule_GetPointer(capsule, replay_tag));
}

static PyObject* repaint(PyObject* self, PyObject* ignored) {
  (void)ignored;
  const replay_args* args =
      PyCapsule_GetPointer(PyTuple_GetItem(self, 0), replay_tag);
  if (!args) return NULL;
  if (args->thread != PyThreadState_GetID(PyThreadState_Get())) {
    PyErr_SetString(PyExc_RuntimeError,
                    "Use a bound draw on its original thread");
    return NULL;
  }
  PyObject* pins = PyTuple_GetItem(self, 1);
  PyObject* target = PyTuple_GetItem(pins, 2);
  PyObject* stamp = PyObject_GetAttr(target, PyTuple_GetItem(self, 2));
  if (!stamp) return NULL;
  int current = stamp == PyTuple_GetItem(pins, 3);
  Py_DECREF(stamp);
  if (!current) {
    PyErr_SetString(PyExc_RuntimeError, "The bound target was reinitialized");
    return NULL;
  }

  int status;
  Py_BEGIN_ALLOW_THREADS status = qs_render(
      args->context, args->plan, &args->target, args->clear, args->color);
  Py_END_ALLOW_THREADS if (status) {
    PyObject* result =
        PyObject_CallFunction(PyTuple_GetItem(self, 3), "i", status);
    if (!result) return NULL;
    Py_DECREF(result);
    PyErr_SetString(PyExc_RuntimeError,
                    "The renderer reported an unknown error");
    return NULL;
  }
  return Py_NewRef(target);
}

static PyMethodDef paint_method = {
    "repaint", repaint, METH_NOARGS,
    "Draw the pinned command list into its target, returning that surface."};

static void* pointer_attr(PyObject* owner, const char* key) {
  PyObject* address = PyObject_GetAttrString(owner, key);
  if (!address) return NULL;
  void* ptr = PyLong_CheckExact(address) ? PyLong_AsVoidPtr(address) : NULL;
  Py_DECREF(address);
  if (!ptr && !PyErr_Occurred())
    PyErr_SetString(PyExc_ValueError, "Missing native renderer handle");
  return ptr;
}

static PyObject* bind_draw(PyObject* module, PyObject* params) {
  (void)module;
  PyObject *pins, *check;
  int clear;
  unsigned color;
  if (!PyArg_ParseTuple(params, "OiIO:bind", &pins, &clear, &color, &check))
    return NULL;
  if (!PyTuple_CheckExact(pins) || PyTuple_Size(pins) != 5 ||
      (unsigned)clear > QS_CLEAR || !PyCallable_Check(check)) {
    PyErr_SetString(PyExc_TypeError,
                    "Expected the pinned renderer, plan, target and inputs");
    return NULL;
  }
  PyObject* stamp = PyTuple_GetItem(pins, 3);
  if (!PyTuple_CheckExact(stamp) || PyTuple_Size(stamp) != 4) {
    PyErr_SetString(PyExc_TypeError, "Expected a pinned target");
    return NULL;
  }
  PyObject* view = PyTuple_GetItem(stamp, 0);
  if (!PyBytes_CheckExact(view) ||
      PyBytes_Size(view) != (Py_ssize_t)sizeof(qs_view)) {
    PyErr_SetString(PyExc_ValueError, "Wrong target descriptor");
    return NULL;
  }
  replay_args args = {.clear = clear,
                      .color = color,
                      .thread = PyThreadState_GetID(PyThreadState_Get())};
  args.context = pointer_attr(PyTuple_GetItem(pins, 0), "ptr");
  if (!args.context) return NULL;
  args.plan = pointer_attr(PyTuple_GetItem(pins, 1), "value");
  if (!args.plan) return NULL;
  memcpy(&args.target, PyBytes_AsString(view), sizeof(args.target));
  replay_args* copy = PyMem_Malloc(sizeof(args));
  if (!copy) return PyErr_NoMemory();
  *copy = args;
  PyObject* cap = PyCapsule_New(copy, replay_tag, drop_replay);
  if (!cap) {
    PyMem_Free(copy);
    return NULL;
  }
  PyObject* key = PyUnicode_InternFromString("_stamp");
  PyObject* self = key ? PyTuple_Pack(4, cap, pins, key, check) : NULL;
  Py_XDECREF(key);
  Py_DECREF(cap);
  if (!self) return NULL;
  PyObject* fn = PyCFunction_New(&paint_method, self);
  Py_DECREF(self);
  return fn;
}

/* All sheet coordinates and dimensions are in [0, 16384]. */
static inline char* write_coord(char* p, unsigned n) {
  if (n >= 10000) *p++ = '0' + n / 10000;
  if (n >= 1000) *p++ = '0' + (n / 1000) % 10;
  if (n >= 100) *p++ = '0' + (n / 100) % 10;
  if (n >= 10) *p++ = '0' + (n / 10) % 10;
  *p++ = '0' + n % 10;
  return p;
}

/* The caller quotes names using the standard JSON encoder. Reading the
 * native rectangles in place avoids a dict and three lists per sprite. */
static PyObject* write_json(PyObject* module, PyObject* args) {
  (void)module;
  PyObject *names, *frames;
  int width, height;
  if (!PyArg_ParseTuple(args, "O!O!ii:write_json", &PyTuple_Type, &names,
                        &PyBytes_Type, &frames, &width, &height))
    return NULL;
  const Py_ssize_t n = PyTuple_Size(names);
  const Py_ssize_t length = PyBytes_Size(frames);
  if (width < 1 || height < 1 || width > 16384 || height > 16384 ||
      length % sizeof(qs_frame) || length / (Py_ssize_t)sizeof(qs_frame) != n) {
    PyErr_SetString(PyExc_ValueError,
                    "Invalid sheet dimensions or frame table");
    return NULL;
  }
  /* At most 5 digits per coordinate. Include every separator and use the
   * longer spelling of the boolean, even for the first or a rotated frame. */
  const Py_ssize_t record =
      sizeof(
          ",:{\"rect\":[,,,],\"rotated\":false,\"original_size\":[,],\"source_"
          "rect\":[,,,]}") +
      10 * 5;
  Py_ssize_t capacity =
      sizeof("{\"width\":,\"height\":,\"frames\":{}}") + 2 * 5;
  for (Py_ssize_t i = 0; i < n; ++i) {
    Py_ssize_t size;
    PyObject* name = PyTuple_GetItem(names, i);
    if (!PyUnicode_CheckExact(name)) {
      PyErr_SetString(PyExc_TypeError, "Expected quoted sprite names");
      return NULL;
    }
    if (!PyUnicode_AsUTF8AndSize(name, &size)) return NULL;
    if (size > PY_SSIZE_T_MAX - capacity - record) return PyErr_NoMemory();
    capacity += record + size;
  }
  const char* data = PyBytes_AsString(frames);
  char* buf = PyMem_Malloc((size_t)capacity);
  if (!buf) return PyErr_NoMemory();
  char* p = buf;
#define TEXT(s)                  \
  do {                           \
    memcpy(p, s, sizeof(s) - 1); \
    p += sizeof(s) - 1;          \
  } while (0)
  TEXT("{\"width\":");
  p = write_coord(p, width);
  TEXT(",\"height\":");
  p = write_coord(p, height);
  TEXT(",\"frames\":{");
  for (Py_ssize_t i = 0; i < n; ++i) {
    qs_frame f;
    memcpy(&f, data + (size_t)i * sizeof(f), sizeof(f));
    Py_ssize_t size;
    const char* name =
        PyUnicode_AsUTF8AndSize(PyTuple_GetItem(names, i), &size);
    if (!name) {
      PyMem_Free(buf);
      return NULL;
    }
    if (i) *p++ = ',';
    memcpy(p, name, (size_t)size);
    p += size;
    const int values[] = {f.x,          f.y,  f.w,  f.h,  f.original_w,
                          f.original_h, f.sx, f.sy, f.sw, f.sh};
    for (int j = 0; j < 10; ++j) {
      if ((unsigned)values[j] > 16384) {
        PyMem_Free(buf);
        PyErr_SetString(PyExc_ValueError, "Invalid frame coordinate");
        return NULL;
      }
      if (j == 0) {
        TEXT(":{\"rect\":[");
      } else if (j == 4) {
        TEXT("],\"rotated\":");
        if (f.rotated)
          TEXT("true");
        else
          TEXT("false");
        TEXT(",\"original_size\":[");
      } else if (j == 6) {
        TEXT("],\"source_rect\":[");
      } else {
        *p++ = ',';
      }
      p = write_coord(p, values[j]);
    }
    TEXT("]}");
  }
  TEXT("}}");
#undef TEXT
  PyObject* result = PyBytes_FromStringAndSize(buf, p - buf);
  PyMem_Free(buf);
  return result;
}

static PyMethodDef methods[] = {
    {"write_json", write_json, METH_VARARGS,
     "Serialize the frame table using already quoted names."},
    {"renderer_address", renderer_address, METH_NOARGS,
     "Identify the library linked to this extension."},
    {"bind", bind_draw, METH_VARARGS,
     "Bind a pinned renderer and command list to a fixed target."},
    {"frames", collect_frames, METH_VARARGS,
     "Collect placements from a single sheet and frame table."},
    {"collect", collect, METH_VARARGS,
     "Translate a batch of pinned full-frame draws."},
    {NULL, NULL, 0, NULL}};
static struct PyModuleDef module = {PyModuleDef_HEAD_INIT,
                                    "_qs_collect",
                                    NULL,
                                    0,
                                    methods,
                                    NULL,
                                    NULL,
                                    NULL,
                                    NULL};
PyMODINIT_FUNC PyInit__qs_collect(void) { return PyModule_Create(&module); }
