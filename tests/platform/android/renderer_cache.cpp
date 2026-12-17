#include <catch2/catch_amalgamated.hpp>

#include <cstdint>
#include <vector>

#include <huxerui/paint.h>
#include <huxerui/render_scene.h>

#include "android_render_cache_internal.h"

namespace huxerui::test {

TEST_CASE("AndroidRenderCachePlannerTracksSubtreeFingerprintsAcrossOuterTransforms") {
  RenderNode card_a;
  card_a.id = 100;
  {
    PaintContext paint(card_a.content, {0.0F, 0.0F, 320.0F, 64.0F});
    paint.DrawRect({0.0F, 0.0F, 320.0F, 64.0F}, Color::Rgb(245, 247, 250), 12.0F);
    paint.Finish();
  }

  RenderNode page;
  page.id = 10;
  page.children = {&card_a};

  RenderNode root;
  root.id = 1;
  root.children = {&page};

  std::vector<detail::AndroidRenderSubtreePlan> initial;
  detail::PrepareAndroidSubtreePlans(root, initial);
  REQUIRE(initial.size() == 3U);
  REQUIRE(initial[0].cacheable);
  REQUIRE(initial[1].cacheable);
  REQUIRE(initial[2].cacheable);
  CHECK(initial[1].visible_children == 1U);
  CHECK(initial[1].first_command == 0U);
  CHECK(initial[1].end_command == 1U);
  CHECK(initial[1].next_sibling_plan == 3U);

  // Moving and fading the page changes root's fingerprint while preserving page's inner fingerprint.
  page.offset = {-120.0F, 0.0F};
  page.opacity = 0.85F;
  std::vector<detail::AndroidRenderSubtreePlan> animated;
  detail::PrepareAndroidSubtreePlans(root, animated);
  REQUIRE(animated.size() == 3U);
  CHECK(animated[1].hash_hi == initial[1].hash_hi);
  CHECK(animated[1].hash_lo == initial[1].hash_lo);
  CHECK((animated[0].hash_hi != initial[0].hash_hi || animated[0].hash_lo != initial[0].hash_lo));

  // Rerecording the child drawing updates both the child and parent page fingerprints.
  {
    PaintContext paint(card_a.content, {0.0F, 0.0F, 320.0F, 64.0F});
    paint.DrawRect({0.0F, 0.0F, 320.0F, 64.0F}, Color::Rgb(230, 240, 255), 12.0F);
    paint.Finish();
  }
  std::vector<detail::AndroidRenderSubtreePlan> repainted;
  detail::PrepareAndroidSubtreePlans(root, repainted);
  REQUIRE(repainted.size() == 3U);
  CHECK((repainted[1].hash_hi != initial[1].hash_hi || repainted[1].hash_lo != initial[1].hash_lo));

  // Dynamic backdrop commands or unkeyed id == 0 nodes disable subtree caching cleanly.
  card_a.id = 0;
  std::vector<detail::AndroidRenderSubtreePlan> unkeyed;
  detail::PrepareAndroidSubtreePlans(root, unkeyed);
  REQUIRE(unkeyed.size() == 3U);
  CHECK_FALSE(unkeyed[2].cacheable);
  CHECK_FALSE(unkeyed[1].cacheable);
  CHECK_FALSE(unkeyed[0].cacheable);

  card_a.id = 100;
  {
    PaintContext paint(card_a.content, {0.0F, 0.0F, 320.0F, 64.0F});
    paint.DrawBackdrop({0.0F, 0.0F, 320.0F, 64.0F}, BackdropFilter::GaussianBlur(12.0F));
    paint.Finish();
  }
  std::vector<detail::AndroidRenderSubtreePlan> with_backdrop;
  detail::PrepareAndroidSubtreePlans(root, with_backdrop);
  REQUIRE(with_backdrop.size() == 3U);
  CHECK_FALSE(with_backdrop[2].cacheable);
  CHECK_FALSE(with_backdrop[1].cacheable);
}

TEST_CASE("AndroidRenderCacheIndexReusesInPlaceSlotsEvictsLruAndClearsOnGenerationChange") {
  detail::AndroidRenderCacheIndex cache(/*max_drawings=*/2, /*max_subtrees=*/2);
  REQUIRE(cache.SyncGeneration(1));
  REQUIRE_FALSE(cache.SyncGeneration(1));

  std::vector<std::int64_t> evicted;
  const Rect bounds{0.0F, 0.0F, 100.0F, 40.0F};
  const auto draw_1 = cache.AcquireDrawingSlot(10, false, 1, 3, bounds, evicted);
  const auto draw_2 = cache.AcquireDrawingSlot(20, false, 1, 3, bounds, evicted);
  CHECK(evicted.empty());
  CHECK(draw_1 != draw_2);

  // Lookup hit moves slot 10 to MRU so slot 20 becomes LRU victim.
  const auto hit_1 = cache.LookupDrawing(10, false, 1, 3, bounds);
  REQUIRE(hit_1.has_value());
  CHECK(*hit_1 == draw_1);

  // Updating slot 10 to revision 2 reuses the same RenderNode handle in place without evicting slot 20.
  CHECK_FALSE(cache.LookupDrawing(10, false, 2, 3, bounds).has_value());
  const auto updated_1 = cache.AcquireDrawingSlot(10, false, 2, 3, bounds, evicted);
  CHECK(updated_1 == draw_1);
  CHECK(evicted.empty());

  // Inserting a third drawing evicts LRU slot 20 and reports its handle to Java for discardDisplayList().
  const auto draw_3 = cache.AcquireDrawingSlot(30, false, 1, 3, bounds, evicted);
  CHECK(draw_3 != draw_1);
  REQUIRE(evicted.size() == 1U);
  CHECK(evicted.front() == draw_2);

  // Subtree handles stay distinct from drawing handles and clear on generation change.
  evicted.clear();
  const auto sub_1 = cache.AcquireSubtreeSlot(10, 0x1111ULL, 0x2222ULL, 4U, evicted);
  CHECK(sub_1 != draw_1);
  REQUIRE(cache.LookupSubtree(10, 0x1111ULL, 0x2222ULL, 4U) == sub_1);

  REQUIRE(cache.SyncGeneration(2));
  CHECK(cache.DrawingCount() == 0U);
  CHECK(cache.SubtreeCount() == 0U);
  CHECK_FALSE(cache.LookupDrawing(10, false, 2, 3, bounds).has_value());
  CHECK_FALSE(cache.LookupSubtree(10, 0x1111ULL, 0x2222ULL, 4U).has_value());
}

TEST_CASE("AndroidBackdropCaptureRectComputesTightClampedSampleBounds") {
  RenderNode root;
  {
    PaintContext paint(root.content, {0.0F, 0.0F, 400.0F, 800.0F});
    paint.DrawRect({0.0F, 0.0F, 400.0F, 800.0F}, Color::White());
    paint.DrawBackdrop({100.0F, 700.0F, 200.0F, 60.0F}, BackdropFilter::GaussianBlur(10.0F), CornerRadii{30.0F});
    paint.Finish();
  }
  const auto batches = detail::PlanBackdropBatches(root, 0, 10, 1.0F / 3.0F);
  REQUIRE(batches.size() == 1U);

  // At 3x density (1200x2400), sample bounds expand by 3*10 = 30dp = 90px + 1px pad, clamped to viewport bottom.
  const auto capture = detail::ComputeAndroidBackdropCaptureRect(batches.front(), 1200, 2400, 3.0F);
  CHECK(capture.left == 209);
  CHECK(capture.top == 2009);
  CHECK(capture.left + capture.width == 991);
  CHECK(capture.top + capture.height == 2371);
  CHECK(capture.width < 1200);
  CHECK(capture.height < 2400);
}

} // namespace huxerui::test
