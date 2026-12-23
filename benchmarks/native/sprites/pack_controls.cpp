/* Native controls for layout alone. Both libraries receive the same padded
 * dimensions. Convert results back to input order before returning. */
#include <algorithm>
#include <cmath>
#include <vector>

#include "quicksprites.h"
#define STB_RECT_PACK_IMPLEMENTATION
#include "rectpack2D/finders_interface.h"
#include "stb_rect_pack.h"

namespace {
using namespace rectpack2D;
using spaces = empty_spaces<true>;
using result = output_rect_t<spaces>;

int stb(qs_item* items, int n, int w, int h, int pad, int* width, int* height) {
  std::vector<stbrp_rect> list(n);
  std::vector<stbrp_node> nodes(w);
  for (int i = 0; i < n; ++i) {
    list[i].id = i;
    list[i].w = items[i].width + 2 * pad;
    list[i].h = items[i].height + 2 * pad;
  }
  stbrp_context ctx;
  stbrp_init_target(&ctx, w, h, nodes.data(), w);
  if (!stbrp_pack_rects(&ctx, list.data(), n)) return QS_NO_FIT;
  int a = 0, b = 0;
  for (const auto& r : list) {
    auto& p = items[r.id];
    p.x = r.x + pad;
    p.y = r.y + pad;
    p.rotated = 0;
    a = std::max(a, r.x + r.w);
    b = std::max(b, r.y + r.h);
  }
  *width = a;
  *height = b;
  return QS_OK;
}

void emit(qs_item& item, const result& r, int pad) {
  item.x = r.x + pad;
  item.y = r.y + pad;
  item.rotated = r.flipped;
}
int greedy(qs_item* items, int n, int w, int h, int pad, bool rotate,
           int* width, int* height) {
  spaces free({w, h});
  free.flipping_mode =
      rotate ? flipping_option::ENABLED : flipping_option::DISABLED;
  std::vector<qs_item*> order;
  order.reserve(n);
  for (int i = 0; i < n; i++) order.push_back(items + i);
  std::sort(order.begin(), order.end(), [](const auto* a, const auto* b) {
    return std::max(a->width, a->height) > std::max(b->width, b->height);
  });
  for (qs_item* item : order) {
    const auto r = free.insert({item->width + 2 * pad, item->height + 2 * pad});
    if (!r) return QS_NO_FIT;
    emit(*item, *r, pad);
  }
  *width = free.get_rects_aabb().w;
  *height = free.get_rects_aabb().h;
  return QS_OK;
}

int search(qs_item* items, int n, int limit, int pad, bool rotate, int discard,
           int* width, int* height) {
  std::vector<result> list;
  list.reserve(n);
  for (int i = 0; i < n; i++)
    list.emplace_back(0, 0, items[i].width + 2 * pad, items[i].height + 2 * pad,
                      false);
  int done = 0;
  auto it = find_best_packing<spaces>(
      list, make_finder_input(
                limit, discard,
                [&](result&) {
                  ++done;
                  return callback_result::CONTINUE_PACKING;
                },
                [](result&) { return callback_result::ABORT_PACKING; },
                rotate ? flipping_option::ENABLED : flipping_option::DISABLED));
  if (done != n) return QS_NO_FIT;
  *width = it.w;
  *height = it.h;
  for (int i = 0; i < n; i++) emit(items[i], list[i], pad);
  return QS_OK;
}
}  // namespace

extern "C" int measure_pack(int method, qs_item* items, int n, int limit,
                            int rotate, int pad, int* width, int* height) {
  int area = 0, lo = 1;
  for (int i = 0; i < n; i++) {
    int w = items[i].width + 2 * pad, h = items[i].height + 2 * pad;
    lo = std::max(lo, w);
    area += w * h;
  }
  const int w = std::min(
      limit, std::max(lo, static_cast<int>(std::ceil(std::sqrt(area)))));
  if (method == 0) return stb(items, n, w, limit, pad, width, height);
  if (method == 1)
    return greedy(items, n, w, limit, pad, rotate, width, height);
  return search(items, n, limit, pad, rotate, method == 2 ? 128 : 1, width,
                height);
}
