/* SPDX-License-Identifier: Apache-2.0
 * Bottom-left skyline packing. Preserve input order for equal-size ties. */
#include "raster.h"

typedef struct {
  int w, h;
  size_t index;
} box;
typedef struct {
  int x, y;
} point;

static int longest_first(const void* a, const void* b) {
  const box* p = a;
  const box* q = b;
  int diff = qs_max(q->w, q->h) - qs_max(p->w, p->h);
  if (!diff) diff = qs_min(q->w, q->h) - qs_min(p->w, p->h);
  if (!diff) diff = (p->index > q->index) - (p->index < q->index);
  return diff;
}

static int power(int n) {
  int side = 1;
  while (side < n) side *= 2;
  return side;
}

static int try_width(const box* list, size_t count, int width, int height,
                     int rotate, int pad, point* line, qs_item* out,
                     int* used_w, int* used_h) {
  int nodes = 1, far = 0, bottom = 0;
  line[0] = (point){0, 0};
  line[1] = (point){width, INT_MAX};
  for (size_t k = 0; k < count; k++) {
    int pos = -1, bx = 0, bw = 0, bh = 0, by = height + 1, loss = INT_MAX,
        turn = 0;
    for (int r = 0; r <= rotate; r++) {
      int w = r ? list[k].h : list[k].w, h = r ? list[k].w : list[k].h;
      if (r && w == h) continue;
      for (int i = 0; i < nodes; i++) {
        const int x = line[i].x, end = x + w;
        if (end > width) break;
        int top = 0, area = 0, j = i;
        for (; line[j].x < end; ++j) {
          top = qs_max(top, line[j].y);
          if (top + h > by) break;
          area += (qs_min(end, line[j + 1].x) - line[j].x) * line[j].y;
        }
        int waste = top * w - area;
        if (top + h > by) {
          /* Every window starting before this high step also includes it. */
          i = j;
          continue;
        }
        if (top + h > height) continue;
        if (top + h == by && (waste > loss || (waste == loss && x >= bx)))
          continue;
        pos = i;
        bx = x;
        bw = w;
        bh = h;
        by = top + h;
        loss = waste;
        turn = r;
        if (!top) break;
      }
    }
    if (pos < 0) return 0;
    qs_item* item = out + list[k].index;
    *item = (qs_item){list[k].w - 2 * pad, list[k].h - 2 * pad, bx + pad,
                      by - bh + pad, turn};
    const int end = bx + bw;
    int i = pos + 1;
    while (line[i].x < end) ++i;
    /* Save the height to the right before overwriting a partial step. */
    int keep = line[i].x > end;
    int rest = keep ? line[i - 1].y : 0;
    int next = pos;
    if (!pos || line[pos - 1].y != by) line[next++] = (point){bx, by};
    if (!keep && i < nodes && line[i].y == by) ++i;
    memmove(line + next + keep, line + i,
            (size_t)(nodes - i + 1) * sizeof(*line));
    nodes += next + keep - i;
    if (keep) line[next] = (point){end, rest};
    far = qs_max(far, end);
    bottom = qs_max(bottom, by);
  }
  *used_w = far;
  *used_h = bottom;
  return 1;
}

/* Stable counting sort by height. Assign each input to the first row with
 * enough horizontal space. Earlier rows are always tall enough. Once the
 * remaining gap is smaller than the narrowest item, skip the row forever. */
typedef struct {
  int x, y;
} shelf;
typedef struct {
  int w, h, rotated;
  unsigned index;
} oriented;

static int fill_shelves(const oriented* boxes, size_t count, int w, int h,
                        int gap, int min_w, shelf* rows, qs_item* out,
                        int* used_w, int* used_h) {
  int n = 0, first = 0, bottom = 0, right = 0, last = 0, prev = w + 1;
  for (size_t i = 0; i < count; i++) {
    const oriented p = boxes[i];
    /* A wider rectangle cannot fit any row rejected by its predecessor. */
    int j = p.w >= prev ? qs_max(first, last) : first;
    while (j < n && rows[j].x > w - p.w) j++;
    if (j == n) {
      if (bottom > h - p.h || p.w > w) return 0;
      rows[n++] = (shelf){0, bottom};
      bottom += p.h;
    }
    qs_item* item = out + p.index;
    *item = (qs_item){(p.rotated ? p.h : p.w) - gap * 2,
                      (p.rotated ? p.w : p.h) - gap * 2, rows[j].x + gap,
                      rows[j].y + gap, p.rotated};
    rows[j].x += p.w;
    right = qs_max(right, rows[j].x);
    if (j == first)
      while (first < n && rows[first].x > w - min_w) ++first;
    last = j;
    prev = p.w;
  }
  *used_w = right;
  *used_h = bottom;
  return 1;
}

static int shelves(qs_item* items, size_t count, int max_w, int max_h,
                   int rotate, int pad, int pot, int* w, int* h, int lower,
                   int upper, size_t area) {
  const int root = (int)ceil(sqrt((double)area));
  oriented* boxes = malloc(count * sizeof(*boxes));
  qs_item* candidate = malloc(count * sizeof(*candidate));
  int* bucket = calloc((size_t)upper + 1, sizeof(*bucket));
  shelf* rows = malloc((size_t)qs_min((int)count, max_h) * sizeof(*rows));
  int status = QS_NOMEM;
  if (!boxes || !candidate || !bucket || !rows) goto done;
  int min_w = max_w, bound = lower;
  for (size_t k = 0; k < count; k++) {
    int a = items[k].width + 2 * pad, b = items[k].height + 2 * pad;
    const int turn = rotate && (a > max_w || b > max_h ||
                                (a > b && a <= max_h && b <= max_w));
    if (turn) {
      int t = a;
      a = b;
      b = t;
    }
    candidate[k] = (qs_item){a, b, 0, 0, turn};
    min_w = qs_min(min_w, a);
    bound = qs_max(bound, a);
    bucket[b]++;
  }
  int offset = 0;
  for (int i = upper; i >= 1; i--) {
    int n = bucket[i];
    bucket[i] = offset;
    offset += n;
  }
  for (size_t i = 0; i < count; i++) {
    const qs_item t = candidate[i];
    boxes[bucket[t.height]++] =
        (oriented){t.width, t.height, t.rotated, (unsigned)i};
  }
  const int widths[] = {root, root * 5 / 4, max_w};
  int tried[sizeof(widths) / sizeof(widths[0])], nt = 0;
  int best = INT_MAX, shorter = INT_MAX;
  status = QS_NO_FIT;
  for (size_t k = 0; k < sizeof(widths) / sizeof(widths[0]); k++) {
    int page = qs_max(bound, qs_min(widths[k], max_w));
    if (pot) page = power(page);
    if (nt && tried[nt - 1] == page) continue;
    tried[nt++] = page;
    int a, b;
    if (!fill_shelves(boxes, count, page, max_h, pad, min_w, rows, candidate,
                      &a, &b))
      continue;
    if (pot) {
      a = power(a);
      b = power(b);
    }
    if (a * b < best || (a * b == best && qs_max(a, b) < shorter)) {
      best = a * b;
      shorter = qs_max(a, b);
      *w = a;
      *h = b;
      memcpy(items, candidate, count * sizeof(*items));
      status = QS_OK;
      if ((size_t)best == area && shorter == root) break;
    }
  }
done:
  free(rows);
  free(candidate);
  free(bucket);
  free(boxes);
  return status;
}

/* Uniform square frames need neither sorting nor skyline updates. Enumerate
 * the first column count at each distinct row count. Extra columns in a
 * range with the same height can only increase the enclosing rectangle. */
static int square_grid(qs_item* items, int count, int limit_x, int limit_y,
                       int pad, int pot, int* width, int* height) {
  const int side = items[0].width + 2 * pad;
  const int max_x = qs_min(limit_x / side, count), max_y = limit_y / side;
  if (!max_x || !max_y || max_x * max_y < count) return QS_NO_FIT;
  int cols = 0, best = INT_MAX, shorter = INT_MAX;
  const int root = (int)sqrt((double)count);
  if (!pot && root * root == count && root <= max_x && root <= max_y) {
    cols = root;
    *width = *height = root * side;
  } else {
    for (int x = (count + max_y - 1) / max_y; x <= max_x;) {
      const int y = (count + x - 1) / x;
      const int a = pot ? power(x * side) : x * side;
      const int b = pot ? power(y * side) : y * side;
      if (a * b < best || (a * b == best && qs_max(a, b) < shorter)) {
        best = a * b;
        shorter = qs_max(a, b);
        cols = x;
        *width = a;
        *height = b;
      }
      if (y == 1) break;
      x = (count - 1) / (y - 1) + 1;
    }
  }
  int x = 0, y = 0;
  for (int i = 0; i < count; i++) {
    items[i].x = pad + x * side;
    items[i].y = pad + y * side;
    items[i].rotated = 0;
    if (++x == cols) {
      x = 0;
      y++;
    }
  }
  return QS_OK;
}

static int pack(qs_item* items, size_t count, int max_width, int max_height,
                int rotate, int border, int power_of_two, int* width,
                int* height, int fast) {
  if (!items || !count || !width || !height || !qs_valid_dimension(max_width) ||
      !qs_valid_dimension(max_height) || (unsigned)border > QS_SIDE ||
      (unsigned)rotate > 1 || (unsigned)power_of_two > 1)
    return QS_INVALID;
  if (power_of_two) {
    max_width = power(max_width + 1) / 2;
    max_height = power(max_height + 1) / 2;
  }
  size_t area = 0, capacity = (size_t)max_width * max_height;
  if (count > capacity) return QS_NO_FIT;
  int min_width = 1, upper = 1;
  int grid = 1;
  for (size_t k = 0; k < count; k++) {
    if (!qs_valid_dimension(items[k].width) ||
        !qs_valid_dimension(items[k].height))
      return QS_INVALID;
    int w = items[k].width + 2 * border, h = items[k].height + 2 * border;
    grid &= w == h && items[k].width == items[0].width;
    if ((w > max_width || h > max_height) &&
        (!rotate || h > max_width || w > max_height))
      return QS_NO_FIT;
    min_width = qs_max(min_width, rotate && w <= max_height ? qs_min(w, h) : w);
    upper = qs_max(upper, qs_max(w, h));
    area += (size_t)w * h;
    if (area > capacity) return QS_NO_FIT;
  }
  min_width = qs_max(min_width, (int)((area + max_height - 1) / max_height));
  if (fast) {
    if (grid)
      return square_grid(items, (int)count, max_width, max_height, border,
                         power_of_two, width, height);
    int s = shelves(items, count, max_width, max_height, rotate, border,
                    power_of_two, width, height, min_width, upper, area);
    if (s != QS_NO_FIT) return s;
  }
  box* order = malloc(count * sizeof(*order));
  point* skyline = malloc((size_t)(max_width + 2) * sizeof(*skyline));
  qs_item* current = malloc(count * sizeof(*current));
  int status = QS_NOMEM;
  if (!order || !skyline || !current) goto done;
  for (size_t i = 0; i < count; i++)
    order[i] =
        (box){items[i].width + 2 * border, items[i].height + 2 * border, i};
  qsort(order, count, sizeof(*order), longest_first);
  int root = (int)ceil(sqrt((double)area));
  int widths[] = {root,     root * 5 / 4, root * 4 / 5, root * 3 / 2,
                  root * 2, max_width,    min_width};
  int tried[sizeof(widths) / sizeof(widths[0])], nt = 0;
  int best = INT_MAX, shorter = INT_MAX;
  status = QS_NO_FIT;
  for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
    int w = qs_max(min_width, qs_min(widths[i], max_width));
    if (power_of_two) w = power(w);
    int seen = 0;
    for (int k = 0; k < nt; ++k) seen |= tried[k] == w;
    if (seen) continue;
    tried[nt++] = w;
    int a, b;
    if (!try_width(order, count, w, max_height, rotate, border, skyline,
                   current, &a, &b))
      continue;
    if (power_of_two) {
      a = power(a);
      b = power(b);
    }
    if (a * b < best || (a * b == best && qs_max(a, b) < shorter)) {
      best = a * b;
      shorter = qs_max(a, b);
      *width = a;
      *height = b;
      memcpy(items, current, count * sizeof(*items));
      status = QS_OK;
    }
  }
done:
  free(order);
  free(skyline);
  free(current);
  return status;
}

int qs_pack(qs_item* items, size_t count, int max_width, int max_height,
            int rotate, int border, int power_of_two, int* width, int* height) {
  return pack(items, count, max_width, max_height, rotate, border, power_of_two,
              width, height, 0);
}
int qs_pack_fast(qs_item* items, size_t count, int max_width, int max_height,
                 int rotate, int border, int power_of_two, int* width,
                 int* height) {
  return pack(items, count, max_width, max_height, rotate, border, power_of_two,
              width, height, 1);
}
