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

TEST_CASE("AndroidRenderCachePlannerComputesSubtreeBoundsAcrossNegativeShadowsAndNestedTransforms") {
  RenderNode shadowed_leaf;
  shadowed_leaf.id = 101;
  shadowed_leaf.offset = {10.0F, 5.0F};
  shadowed_leaf.transform = Transform2D{2.0F, 0.0F, 0.0F, 1.5F, 3.0F, -2.0F};
  {
    PaintContext paint(shadowed_leaf.content, {0.0F, 0.0F, 40.0F, 20.0F});
    // Shadow extends into negative local coordinates: caster [2..42, -1..19] expanded by blur 12 => [-10..54, -13..31].
    paint.DrawShadow({4.0F, 4.0F, 36.0F, 16.0F}, Color::Rgb(0, 0, 0, 0.3F), {-2.0F, -3.0F}, 12.0F, 2.0F);
    paint.DrawRect({4.0F, 4.0F, 36.0F, 16.0F}, Color::White());
    paint.Finish();
  }

  RenderNode container;
  container.id = 100;
  container.children_transform = Transform2D{1.0F, 0.0F, 0.0F, 1.0F, -4.0F, 6.0F};
  container.children = {&shadowed_leaf};
  {
    PaintContext paint(container.foreground, {0.0F, 0.0F, 200.0F, 100.0F});
    paint.DrawRect({150.25F, 80.5F, 20.5F, 10.25F}, Color::Rgb(20, 120, 220));
    paint.Finish();
  }

  std::vector<detail::AndroidRenderSubtreePlan> plans;
  detail::PrepareAndroidSubtreePlans(container, plans);
  REQUIRE(plans.size() == 2U);

  const Rect leaf_bounds = plans[1].bounds;
  REQUIRE(leaf_bounds.x < 0.0F);
  REQUIRE(leaf_bounds.y < 0.0F);
  CHECK(leaf_bounds.x == Catch::Approx(-12.0F));
  CHECK(leaf_bounds.y == Catch::Approx(-13.0F));
  CHECK(leaf_bounds.x + leaf_bounds.width == Catch::Approx(52.0F));
  CHECK(leaf_bounds.y + leaf_bounds.height == Catch::Approx(31.0F));

  // Combined transform for shadowed_leaf inside container:
  // x' = (2.0 * x + 13.0) - 4.0 = 2.0 * x + 9.0 => [-15.0 .. 113.0]
  // y' = (1.5 * y + 3.0) + 6.0 = 1.5 * y + 9.0 => [-10.5 .. 55.5]
  // Unioned with foreground [150.25 .. 170.75, 80.5 .. 90.75] => [-15.0 .. 170.75, -10.5 .. 90.75].
  const Rect root_bounds = plans[0].bounds;
  CHECK(root_bounds.x == Catch::Approx(-15.0F));
  CHECK(root_bounds.y == Catch::Approx(-10.5F));
  CHECK(root_bounds.x + root_bounds.width == Catch::Approx(170.75F));
  CHECK(root_bounds.y + root_bounds.height == Catch::Approx(90.75F));

  const auto quantized = detail::QuantizeAndroidRenderNodeBounds(root_bounds);
  REQUIRE_FALSE(quantized.Empty());
  CHECK(quantized.left == -16);
  CHECK(quantized.top == -12);
  CHECK(quantized.right == 172);
  CHECK(quantized.bottom == 92);

  CHECK(detail::QuantizeAndroidRenderNodeBounds(Rect{}).Empty());
  CHECK(detail::QuantizeAndroidRenderNodeBounds(Rect{0.0F, 0.0F, 0.0F, 10.0F}).Empty());
}

TEST_CASE("AndroidRenderCacheIndexProtectsActiveRecordingHandlesFromLruEviction") {
  detail::AndroidRenderCacheIndex cache(/*max_drawings=*/2, /*max_subtrees=*/2);
  REQUIRE(cache.SyncGeneration(1));

  std::vector<std::int64_t> evicted;
  const auto parent = cache.AcquireSubtreeSlot(1, 0x10ULL, 0x20ULL, 2U, evicted);
  cache.BeginRecording(parent);
  const auto child_a = cache.AcquireSubtreeSlot(2, 0x30ULL, 0x40ULL, 1U, evicted);
  cache.BeginRecording(child_a);
  // Both existing slots are actively recording, so acquiring a third nested slot must not evict them.
  const auto child_b = cache.AcquireSubtreeSlot(3, 0x50ULL, 0x60ULL, 1U, evicted);
  CHECK(evicted.empty());
  CHECK(cache.SubtreeCount() == 3U);
  CHECK(cache.LookupSubtree(1, 0x10ULL, 0x20ULL, 2U) == parent);
  CHECK(cache.LookupSubtree(2, 0x30ULL, 0x40ULL, 1U) == child_a);
  CHECK(cache.LookupSubtree(3, 0x50ULL, 0x60ULL, 1U) == child_b);

  // Finishing child_a makes it eligible for eviction while parent remains protected.
  cache.EndRecording(child_a);
  const auto child_c = cache.AcquireSubtreeSlot(4, 0x70ULL, 0x80ULL, 1U, evicted);
  CHECK(child_c != parent);
  REQUIRE(evicted.size() == 2U);
  CHECK(std::ranges::find(evicted, parent) == evicted.end());
  CHECK(cache.LookupSubtree(1, 0x10ULL, 0x20ULL, 2U) == parent);

  cache.EndRecording(parent);

  // Mixed active/inactive drawing slots skip the active victim and evict the inactive one.
  evicted.clear();
  const Rect bounds{0.0F, 0.0F, 80.0F, 30.0F};
  const auto active_draw = cache.AcquireDrawingSlot(10, false, 1, 1, bounds, evicted);
  cache.BeginRecording(active_draw);
  const auto inactive_draw = cache.AcquireDrawingSlot(11, false, 1, 1, bounds, evicted);
  CHECK(evicted.empty());
  const auto next_draw = cache.AcquireDrawingSlot(12, false, 1, 1, bounds, evicted);
  CHECK(next_draw != active_draw);
  REQUIRE(evicted.size() == 1U);
  CHECK(evicted.front() == inactive_draw);
  CHECK(cache.LookupDrawing(10, false, 1, 1, bounds) == active_draw);
  cache.EndRecording(active_draw);
}

} // namespace huxerui::test
