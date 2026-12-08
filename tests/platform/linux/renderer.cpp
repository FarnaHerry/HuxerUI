#include "linux_internal.h"

#include <catch2/catch_amalgamated.hpp>

#include <gtk/gtk.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

#include <huxerui/linux/external_texture.h>
#include <huxerui/paint.h>
#include <huxerui/text.h>

#include "linux_renderer.h"

#include "text/text_internal.h"
#include "font_test_support.h"

namespace huxerui::test {
namespace {

GskRenderNode* Snapshot(detail::LinuxRenderer& renderer, const RenderFrame& frame) {
  GtkSnapshot* snapshot = gtk_snapshot_new();
  renderer.Snapshot(snapshot, frame);
  GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
  REQUIRE(node != nullptr);
  return node;
}

void RenderSnapshot(detail::LinuxRenderer& renderer, const RenderFrame& frame, cairo_surface_t* surface) {
  GskRenderNode* node = Snapshot(renderer, frame);
  cairo_t* context = cairo_create(surface);
  REQUIRE(cairo_status(context) == CAIRO_STATUS_SUCCESS);
  gsk_render_node_draw(node, context);
  cairo_destroy(context);
  gsk_render_node_unref(node);
  cairo_surface_flush(surface);
}

} // namespace

TEST_CASE("LinuxRendererSnapshotsPaintCommandsIntoGskNodes") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 8.0F, 8.0F});
  paint.DrawRect({1.0F, 1.0F, 6.0F, 6.0F}, Color::Rgb(255, 0, 0));
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE(pixels[4 * 8 + 4] == 0xFFFF0000U);
  REQUIRE(pixels[0] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererTransformsLinearAndRadialGradientSamplingWithoutTransformingGeometry") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const Transform2D quarter_turn{0.0F, 1.0F, -1.0F, 0.0F, 1.0F, 0.0F};
  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 44.0F, 20.0F});
  paint.DrawRect(
      {0.0F, 0.0F, 20.0F, 20.0F},
      LinearGradient{
          .start = {0.0F, 0.0F},
          .end = {1.0F, 0.0F},
          .stops = {{0.0F, Color::Rgb(255, 0, 0)}, {1.0F, Color::Rgb(0, 0, 255)}},
          .transform = quarter_turn,
      }
  );
  paint.DrawRect(
      {24.0F, 0.0F, 20.0F, 20.0F},
      RadialGradient{
          .radius = {0.4F, 0.15F},
          .stops = {{0.0F, Color::White()}, {1.0F, Color::Black()}},
          .transform = quarter_turn,
      }
  );
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 44, 20);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  const std::uint32_t linear_top = pixels[2 * 44 + 10];
  const std::uint32_t linear_bottom = pixels[17 * 44 + 10];
  REQUIRE(((linear_top >> 16U) & 0xFFU) > (linear_top & 0xFFU));
  REQUIRE((linear_bottom & 0xFFU) > ((linear_bottom >> 16U) & 0xFFU));
  const std::uint32_t radial_horizontal = pixels[10 * 44 + 39];
  const std::uint32_t radial_vertical = pixels[15 * 44 + 34];
  REQUIRE((radial_vertical & 0xFFU) > (radial_horizontal & 0xFFU));
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererStrokesPathsWithLinearAndRadialGradients") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 48.0F, 24.0F});
  paint.StrokePath(Path::RoundedRect({2.0F, 2.0F, 18.0F, 18.0F}, CornerRadii{2.0F}),
                   LinearGradient{
                       .start = {0.0F, 0.0F},
                       .end = {0.0F, 1.0F},
                       .stops = {{0.0F, Color::Rgb(255, 0, 0)}, {1.0F, Color::Rgb(0, 0, 255)}},
                   },
                   StrokeStyle{.width = 3.0F, .join = StrokeJoin::Round});
  paint.StrokePath(Path{}.MoveTo({34.0F, 12.0F}).LineTo({44.0F, 12.0F}),
                   RadialGradient{
                       .stops = {{0.0F, Color::White()}, {1.0F, Color::Black()}},
                   },
                   {24.0F, 2.0F, 20.0F, 20.0F}, StrokeStyle{.width = 3.0F, .cap = StrokeCap::Round});
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 48, 24);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  const std::uint32_t linear_top = pixels[2 * 48 + 11];
  const std::uint32_t linear_bottom = pixels[19 * 48 + 11];
  REQUIRE(((linear_top >> 16U) & 0xFFU) > (linear_top & 0xFFU));
  REQUIRE((linear_bottom & 0xFFU) > ((linear_bottom >> 16U) & 0xFFU));
  const std::uint32_t radial_center = pixels[12 * 48 + 34];
  const std::uint32_t radial_edge = pixels[12 * 48 + 43];
  REQUIRE((radial_center & 0xFFU) > (radial_edge & 0xFFU));
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererDrawsDirectedDashedLines") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 40.0F, 16.0F});
  paint.DrawLine({4.0F, 8.0F}, {36.0F, 8.0F}, Color::White(),
                 StrokeStyle{.width = 2.0F, .dash_pattern = {4.0F, 4.0F}});
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 40, 16);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE((pixels[8 * 40 + 5] >> 24U) > 0U);
  REQUIRE(pixels[8 * 40 + 10] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererArcStartsANewCairoPath") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 32.0F, 32.0F});
  paint.DrawArc({24.0F, 24.0F}, 4.0F, 0.0F, 1.5707963F, Color::White(), StrokeStyle{.width = 2.0F});
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 32, 32);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE(pixels[12 * 32 + 14] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererBorderStartsANewCairoPath") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 32.0F, 32.0F});
  paint.DrawBorder({20.0F, 20.0F, 10.0F, 10.0F}, Color::White(), StrokeStyle{.width = 2.0F});
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 32, 32);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE(pixels[7 * 32 + 7] == 0U);
  REQUIRE((pixels[20 * 32 + 24] >> 24U) > 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererDrawsNegativeArcSweepCounterclockwise") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 32.0F, 32.0F});
  paint.DrawArc({16.0F, 16.0F}, 8.0F, 0.0F, -1.5707963F, Color::White(), StrokeStyle{.width = 3.0F});
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 32, 32);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE((pixels[10 * 32 + 22] >> 24U) > 0U);
  REQUIRE(pixels[22 * 32 + 22] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererBlurredRectShadowExcludesTheCasterInterior") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 40.0F, 40.0F});
  paint.DrawShadow({12.0F, 12.0F, 16.0F, 16.0F}, Color::Black(), {}, 6.0F);
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 40, 40);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE((pixels[20 * 40 + 10] >> 24U) > 0U);
  REQUIRE(pixels[20 * 40 + 20] == 0U);
  REQUIRE(pixels[0] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererBlurredPathShadowExcludesTheShiftedCasterInterior") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  Path path;
  path.MoveTo({12.0F, 12.0F})
      .LineTo({28.0F, 12.0F})
      .LineTo({28.0F, 28.0F})
      .LineTo({12.0F, 28.0F})
      .Close();
  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 48.0F, 40.0F});
  paint.DrawPathShadow(path, Color::Black(), {4.0F, 0.0F}, 6.0F);
  paint.Finish();
  RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 48, 40);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);

  const auto* pixels = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE((pixels[20 * 48 + 14] >> 24U) > 0U);
  REQUIRE(pixels[20 * 48 + 20] == 0U);
  REQUIRE(pixels[0] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxRendererBatchesAdjacentCairoCommandsIntoOneGskNode") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  RenderNode root;
  const Transform2D forty_five_deg{0.70710677F, 0.70710677F, -0.70710677F, 0.70710677F, 0.5F, -0.20710677F};
  PaintContext paint(root.content, {0.0F, 0.0F, 40.0F, 24.0F});
  paint.DrawRect(
      {0.0F, 0.0F, 16.0F, 16.0F},
      RadialGradient{
          .radius = {0.45F, 0.2F},
          .stops = {{0.0F, Color::Rgb(255, 0, 0)}, {1.0F, Color::Rgb(0, 0, 255)}},
          .transform = forty_five_deg,
      }
  );
  paint.DrawRect(
      {20.0F, 0.0F, 16.0F, 16.0F},
      RadialGradient{
          .radius = {0.45F, 0.2F},
          .stops = {{0.0F, Color::Rgb(0, 255, 0)}, {1.0F, Color::Black()}},
          .transform = forty_five_deg,
      }
  );
  paint.Finish();
  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};

  GskRenderNode* node = Snapshot(renderer, frame);
  REQUIRE(gsk_render_node_get_node_type(node) == GSK_CAIRO_NODE);
  gsk_render_node_unref(node);
  renderer.Discard();
}

TEST_CASE("LinuxUnboundedTextMeasurementIgnoresParagraphAlignment") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const float unbounded = std::numeric_limits<float>::infinity();
  const TextLayoutMetrics leading =
      renderer.MeasureText("Button", style, unbounded, {.align = TextAlign::Leading, .wrap = TextWrap::NoWrap});
  const TextLayoutMetrics centered =
      renderer.MeasureText("Button", style, unbounded, {.align = TextAlign::Center, .wrap = TextWrap::NoWrap});
  const TextLayoutMetrics trailing =
      renderer.MeasureText("Button", style, unbounded, {.align = TextAlign::Trailing, .wrap = TextWrap::NoWrap});

  REQUIRE(leading.size.width > 0.0F);
  REQUIRE(centered.size == leading.size);
  REQUIRE(trailing.size == leading.size);
  renderer.Discard();
}

TEST_CASE("LinuxFontMetricsArePositiveAndFinite") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const FontMetrics metrics = renderer.Metrics(Font::System(14.0F));
  REQUIRE(metrics.ascent > 0.0F);
  REQUIRE(metrics.descent > 0.0F);
  REQUIRE(metrics.leading >= 0.0F);
  REQUIRE(std::isfinite(metrics.ascent));
  REQUIRE(std::isfinite(metrics.descent));
  renderer.Discard();
}

TEST_CASE("LinuxMeasureRunProducesPositiveAdvance") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextRunMetrics run = renderer.MeasureRun("Hello", style, {});
  REQUIRE(run.advance > 0.0F);
  REQUIRE(run.visual_bounds.width > 0.0F);
  REQUIRE(run.font_metrics.ascent > 0.0F);
  renderer.Discard();
}

TEST_CASE("LinuxTextLayoutHonorsExplicitDirection") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const std::unique_ptr<detail::TextLayoutBackend> left_to_right = renderer.CreatePlatformTextLayout(
      "abc",
      style,
      200.0F,
      {.shaping = {.direction = TextDirection::LeftToRight}, .wrap = TextWrap::NoWrap}
  );
  const std::unique_ptr<detail::TextLayoutBackend> right_to_left = renderer.CreatePlatformTextLayout(
      "abc",
      style,
      200.0F,
      {.shaping = {.direction = TextDirection::RightToLeft}, .wrap = TextWrap::NoWrap}
  );
  const Rect left_to_right_start = left_to_right->CaretRect(0, TextAffinity::Downstream);
  const Rect left_to_right_end = left_to_right->CaretRect(3, TextAffinity::Downstream);
  const Rect right_to_left_start = right_to_left->CaretRect(0, TextAffinity::Downstream);
  const Rect right_to_left_end = right_to_left->CaretRect(3, TextAffinity::Downstream);
  REQUIRE(left_to_right_end.x > left_to_right_start.x);
  REQUIRE(right_to_left_start.x > right_to_left_end.x);
  renderer.Discard();
}

TEST_CASE("LinuxTextLayoutReturnsDisjointRangesForMixedDirectionText") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("abc \u05D0\u05D1\u05D2 def", style, 300.0F, {.wrap = TextWrap::NoWrap});
  const std::vector<Rect> rects = layout->RangeRects({1, 6});

  REQUIRE(rects.size() == 2);
  REQUIRE(rects[0].width > 0.0F);
  REQUIRE(rects[1].width > 0.0F);
  REQUIRE_FALSE(rects[0].Intersects(rects[1]));
  renderer.Discard();
}

TEST_CASE("LinuxWordWrappingPreservesUtf8ScalarBoundaries") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const float character_width = renderer.MeasureRun("\u4E16", style, {}).advance;
  const TextLayoutMetrics metrics =
      renderer.MeasureText("\u4E16\u754C", style, character_width + 0.1F, {.wrap = TextWrap::Word});
  REQUIRE(metrics.line_count == 2);
  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("\u4E16\u754C", style, character_width + 0.1F, {.wrap = TextWrap::Word});
  REQUIRE(layout->NextCaretOffset(0) == 1);
  REQUIRE(layout->NextCaretOffset(1) == 2);
  renderer.Discard();
}

TEST_CASE("LinuxTextMeasurementPreservesTrailingEmptyLine") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextLayoutMetrics metrics = renderer.MeasureText("one\n", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(metrics.line_count == 2);
  REQUIRE(metrics.last_baseline > metrics.first_baseline);
  renderer.Discard();
}

TEST_CASE("LinuxTextDecorationContributesToRunBounds") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle plain{Font::System(14.0F), Color::Black()};
  const TextStyle decorated{
      Font::System(14.0F),
      Color::Black(),
      TextDecoration::Underline | TextDecoration::StrikeThrough,
  };
  const TextRunMetrics plain_metrics = renderer.MeasureRun("Decorated", plain, {});
  const TextRunMetrics decorated_metrics = renderer.MeasureRun("Decorated", decorated, {});
  REQUIRE(decorated_metrics.advance == plain_metrics.advance);
  REQUIRE(decorated_metrics.visual_bounds.y <= plain_metrics.visual_bounds.y);
  REQUIRE(decorated_metrics.visual_bounds.height >= plain_metrics.visual_bounds.height);
  renderer.Discard();
}

TEST_CASE("LinuxMeasureTextReportsLineCountForNewlines") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextLayoutMetrics metrics = renderer.MeasureText("one\ntwo\nthree", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(metrics.line_count == 3);
  REQUIRE(metrics.size.height > 0.0F);
  REQUIRE(metrics.first_baseline > 0.0F);
  REQUIRE(metrics.last_baseline > metrics.first_baseline);
  renderer.Discard();
}

TEST_CASE("LinuxMeasureTextWrapsAtWordBoundaries") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const float width = renderer.MeasureText("Hello World", style, 100000.0F, {.wrap = TextWrap::NoWrap}).size.width;
  REQUIRE(width > 0.0F);
  // A width that fits "Hello" but not "Hello World" must break at the space,
  // producing two lines instead of splitting a word mid-glyph.
  const float narrow = width * 0.6F;
  const TextLayoutMetrics wrapped = renderer.MeasureText("Hello World", style, narrow, {.wrap = TextWrap::Word});
  REQUIRE(wrapped.line_count == 2);
  REQUIRE(wrapped.size.width <= narrow);
  renderer.Discard();
}

TEST_CASE("LinuxMeasureTextKeepsSingleLongWordOnOneLineWhenUnbounded") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextLayoutMetrics metrics =
      renderer
          .MeasureText("Supercalifragilistic", style, std::numeric_limits<float>::infinity(), {.wrap = TextWrap::Word});
  REQUIRE(metrics.line_count == 1);
  REQUIRE(metrics.size.width > 0.0F);
  renderer.Discard();
}

TEST_CASE("LinuxTextLayoutCaretOffsetsSkipSurrogatePairs") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  // "A" (1 UTF-16 unit), emoji (2 units), "B" (1 unit); offsets are UTF-16 units.
  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("A\U0001F600B", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout != nullptr);
  REQUIRE(layout->Measure().width > 0.0F);

  REQUIRE(layout->NextCaretOffset(0) == 1);
  REQUIRE(layout->NextCaretOffset(1) == 3);
  REQUIRE(layout->NextCaretOffset(3) == 4);
  REQUIRE(layout->NextCaretOffset(4) == 4);
  REQUIRE(layout->PreviousCaretOffset(4) == 3);
  REQUIRE(layout->PreviousCaretOffset(3) == 1);
  REQUIRE(layout->PreviousCaretOffset(1) == 0);
  REQUIRE(layout->PreviousCaretOffset(0) == 0);

  const std::vector<Rect> rects = layout->RangeRects({0, 4});
  REQUIRE(rects.size() == 1);
  REQUIRE(rects[0].width >= 0.0F);
  renderer.Discard();
}

TEST_CASE("LinuxTextLayoutCaretOffsetsCrossMultibyteCjk") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  // Each CJK character occupies 3 UTF-8 bytes but 1 UTF-16 unit.
  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("A\u4E16B", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout != nullptr);
  REQUIRE(layout->Measure().width > 0.0F);

  REQUIRE(layout->NextCaretOffset(0) == 1);
  REQUIRE(layout->NextCaretOffset(1) == 2);
  REQUIRE(layout->NextCaretOffset(2) == 3);
  REQUIRE(layout->PreviousCaretOffset(3) == 2);
  REQUIRE(layout->PreviousCaretOffset(2) == 1);
  REQUIRE(layout->PreviousCaretOffset(1) == 0);

  // A caret inside the surrogate-adjacent or multibyte region never splits a character.
  const Rect caret = layout->CaretRect(1, TextAffinity::Downstream);
  REQUIRE(caret.width == 1.0F);
  REQUIRE(caret.height > 0.0F);
  renderer.Discard();
}

TEST_CASE("LinuxTextLayoutHitTestStaysWithinUtf16Length") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("hello \U0001F600 world", style, 400.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout != nullptr);

  const float width = layout->Measure().width;
  REQUIRE(width > 0.0F);
  // A click far past the end must clamp to the final UTF-16 offset (14 units for
  // "hello \U0001F600 world"), never beyond it.
  const TextPosition position = layout->HitTest({width * 2.0F, 0.0F});
  REQUIRE(position.offset == 14);
  renderer.Discard();
}

TEST_CASE("LinuxRendererDiscardOnFreshInstanceIsNoOp") {
  detail::LinuxRenderer renderer;
  renderer.Discard();
  // Repeated teardown without any presentation setup must stay a no-op.
  renderer.Discard();
}

TEST_CASE("LinuxShapeRunCacheReturnsIdenticalResults") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextRunMetrics first = renderer.MeasureRun("Hello", style, {});
  const TextRunMetrics second = renderer.MeasureRun("Hello", style, {});
  REQUIRE(second.advance == first.advance);

  const std::unique_ptr<detail::TextLayoutBackend> layout =
      renderer.CreatePlatformTextLayout("Hello World", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout != nullptr);
  const std::unique_ptr<detail::TextLayoutBackend> repeated =
      renderer.CreatePlatformTextLayout("Hello World", style, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(repeated != nullptr);
  REQUIRE(repeated->Measure() == layout->Measure());
  renderer.Discard();
}

TEST_CASE("LinuxShapeRunCacheSurvivesEvictionChurn") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const float original_run0 = renderer.MeasureRun("Run0", style, {}).advance;
  const float original_run1 = renderer.MeasureRun("Run1", style, {}).advance;
  const float original_run2 = renderer.MeasureRun("Run2", style, {}).advance;
  for (int index = 0; index < 1050; ++index) {
    const TextRunMetrics run = renderer.MeasureRun("Run" + std::to_string(index), style, {});
    REQUIRE(run.advance > 0.0F);
  }
  // 1050 distinct runs overflow kMaxShapedRuns (1024), evicting the earliest
  // entries; re-shaping the evicted runs must reproduce their exact advances.
  REQUIRE(renderer.MeasureRun("Run0", style, {}).advance == original_run0);
  REQUIRE(renderer.MeasureRun("Run1", style, {}).advance == original_run1);
  REQUIRE(renderer.MeasureRun("Run2", style, {}).advance == original_run2);
  renderer.Discard();
}

TEST_CASE("LinuxParagraphCacheRepeatedWrapsAreStable") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  const float unbounded = renderer.MeasureText("Hello World", style, 100000.0F, {.wrap = TextWrap::NoWrap}).size.width;
  const float narrow = unbounded * 0.6F;
  const TextLayoutMetrics first = renderer.MeasureText("Hello World", style, narrow, {.wrap = TextWrap::Word});
  const TextLayoutMetrics second = renderer.MeasureText("Hello World", style, narrow, {.wrap = TextWrap::Word});
  const TextLayoutMetrics third = renderer.MeasureText("Hello World", style, narrow, {.wrap = TextWrap::Word});
  REQUIRE(first.line_count == 2);
  REQUIRE(second.size.width == first.size.width);
  REQUIRE(second.line_count == first.line_count);
  REQUIRE(third.size.width == first.size.width);
  REQUIRE(third.line_count == first.line_count);
  renderer.Discard();
}

TEST_CASE("LinuxParagraphMeasurementIsStableAfterDrawingAnAlignedNoWrapParagraph") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const AttributedText text("Ag · 👩‍💻 العربية");
  const TextStyle style{Font::System(14.0F), Color::Black()};
  const TextLayoutOptions options{.align = TextAlign::Center, .wrap = TextWrap::NoWrap};
  const Rect bounds{0.0F, 0.0F, 240.0F, 32.0F};
  const auto before = renderer.MeasureText(text, style, bounds.width, options);

  RenderNode root;
  PaintContext paint(root.content, bounds);
  paint.DrawText(bounds, text, style, options);
  paint.Finish();
  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 240, 32);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);
  cairo_surface_destroy(surface);

  REQUIRE(renderer.MeasureText(text, style, bounds.width, options) == before);
  renderer.Discard();
}

TEST_CASE("LinuxParagraphCacheSurvivesEviction") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  TextLayoutMetrics original;
  for (int index = 0; index < 300; ++index) {
    const TextLayoutMetrics metrics = renderer.MeasureText(
        "Paragraph number " + std::to_string(index) + " with some words to wrap",
        style,
        200.0F,
        {.wrap = TextWrap::Word}
    );
    REQUIRE(metrics.line_count > 0);
    if (index == 0) {
      original = metrics;
    }
  }
  // 300 paragraphs overflow kMaxParagraphs (256), evicting the earliest
  // entries; re-wrapping the first must reproduce its exact metrics.
  const TextLayoutMetrics repeated =
      renderer.MeasureText("Paragraph number 0 with some words to wrap", style, 200.0F, {.wrap = TextWrap::Word});
  REQUIRE(repeated.size.width == original.size.width);
  REQUIRE(repeated.line_count == original.line_count);
  renderer.Discard();
}

TEST_CASE("LinuxRendererRepeatedLifecycleIsStable") {
  // Repeated Pango/Cairo state creation and teardown must remain independent.
  detail::LinuxRenderer first;
  first.Initialize();
  REQUIRE(first.Metrics(Font::System(14.0F)).ascent > 0.0F);
  first.Discard();

  detail::LinuxRenderer second;
  second.Initialize();
  REQUIRE(second.Metrics(Font::System(14.0F)).ascent > 0.0F);
  second.Discard();

  detail::LinuxRenderer third;
  third.Initialize();
  REQUIRE(third.Metrics(Font::System(14.0F)).ascent > 0.0F);
  third.Discard();

  // A fresh renderer torn down without Initialize() must stay a no-op.
  detail::LinuxRenderer fresh;
  fresh.Discard();
}

TEST_CASE("LinuxAttributedParagraphKeepsMixedFontAndRangeGeometryAligned") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const TextStyle style{Font::System(14.0F), Color::Black()};
  const AttributedText text{
    TextSpan("small "),
    TextSpan("LARGE").Style({.font_size = 36.0F, .font_weight = FontWeight::Bold}),
    TextSpan(" small"),
  };
  const auto metrics = renderer.MeasureText(text, style, 300.0F, {});
  const auto plain = renderer.MeasureText(text.PlainText(), style, 300.0F, {});
  const auto layout = renderer.CreatePlatformTextLayout(text, style, 300.0F, {.align = TextAlign::Center});
  REQUIRE(metrics.size.height > plain.size.height);
  REQUIRE(layout->Measure().height == metrics.size.height);
  const auto rects = layout->RangeRects({0, text.Length()});
  REQUIRE_FALSE(rects.empty());
  const auto caret = layout->CaretRect(0, TextAffinity::Downstream);
  REQUIRE(std::abs(rects.front().x - caret.x) < 1.0F);
  const auto combining = renderer.CreatePlatformTextLayout(
      AttributedText::FromRanges("a\u0301b", {{{1, 2}, {.font_size = 24.0F}}}), style, 200.0F, {});
  REQUIRE(combining->NextCaretOffset(0) == 2);
  REQUIRE(combining->PreviousCaretOffset(2) == 0);
  const auto bidi = renderer.CreatePlatformTextLayout(AttributedText("abc \u05D0\u05D1\u05D2 xyz"), style, 300.0F, {});
  REQUIRE(bidi->RangeRects({2, 5}).size() >= 2);
}

TEST_CASE("LinuxTextLayoutPreservesAffinityAtSoftWraps") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const TextStyle style{Font::Monospace(20.0F), Color::Black()};
  for (const TextDirection direction : {TextDirection::LeftToRight, TextDirection::RightToLeft}) {
    const std::string text = direction == TextDirection::LeftToRight ? "abcdefghijklm" : "אבגדהוזחטיכלמ";
    for (const TextAlign align : {TextAlign::Leading, TextAlign::Center, TextAlign::Trailing}) {
      const auto layout = renderer.CreatePlatformTextLayout(text, style, 62.0F,
          {.shaping = {.direction = direction}, .align = align});
      TextOffset boundary = 1;
      while (boundary < 13 &&
             layout->CaretRect(boundary, TextAffinity::Downstream).y ==
                 layout->CaretRect(boundary - 1, TextAffinity::Downstream).y) {
        ++boundary;
      }
      REQUIRE(boundary < 13);
      const Rect before = layout->CaretRect(boundary, TextAffinity::Upstream);
      const Rect after = layout->CaretRect(boundary, TextAffinity::Downstream);
      REQUIRE(before.y < after.y);
      const auto fragments = layout->RangeRects({boundary - 1, boundary});
      REQUIRE(fragments.size() == 1);
      const float edge = direction == TextDirection::LeftToRight
          ? fragments.front().x + fragments.front().width : fragments.front().x;
      REQUIRE(std::abs(before.x - edge) < 0.1F);
      const TextPosition hit = layout->HitTest({before.x, before.y + before.height * 0.5F});
      REQUIRE(hit.offset == boundary);
      REQUIRE(hit.affinity == TextAffinity::Upstream);
      REQUIRE(layout->CaretRect(hit.offset, hit.affinity) == before);
    }
  }
}

TEST_CASE("LinuxTextLayoutDoesNotMoveBackAcrossExplicitLineBreaks") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const TextStyle style{Font::Monospace(20.0F), Color::Black()};
  for (const std::string separator : {"\n", "\r\n", "\r"}) {
    const auto layout = renderer.CreatePlatformTextLayout("abc" + separator + "xyz", style, 200.0F);
    const TextOffset offset = 3 + static_cast<TextOffset>(separator.size());
    const Rect before = layout->CaretRect(offset, TextAffinity::Upstream);
    const Rect after = layout->CaretRect(offset, TextAffinity::Downstream);
    REQUIRE(before == after);
    REQUIRE(after.y > layout->CaretRect(0, TextAffinity::Downstream).y);
  }
}

TEST_CASE("LinuxTextLayoutCaretHitTestingPreservesAlignedBidiGeometry") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const TextStyle style{Font::Monospace(20.0F), Color::Black()};
  const std::string text = "abc אבג xyz";
  for (const TextAlign align : {TextAlign::Leading, TextAlign::Center, TextAlign::Trailing}) {
    const auto layout = renderer.CreatePlatformTextLayout(
        text, style, 300.0F, {.align = align, .wrap = TextWrap::NoWrap});
    for (TextOffset offset = 0; offset <= 11; ++offset) {
      for (const TextAffinity affinity : {TextAffinity::Upstream, TextAffinity::Downstream}) {
        const Rect caret = layout->CaretRect(offset, affinity);
        const TextPosition hit = layout->HitTest({caret.x, caret.y + caret.height * 0.5F});
        const Rect resolved = layout->CaretRect(hit.offset, hit.affinity);
        REQUIRE(std::abs(resolved.x - caret.x) < 0.1F);
        REQUIRE(resolved.y == caret.y);
      }
    }
  }
}

TEST_CASE("LinuxTextMeasurementCacheReturnsIdenticalMetricsAcrossEvictions") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  std::vector<std::string> texts;
  texts.reserve(600);
  for (int index = 0; index < 600; ++index) {
    texts.push_back("message " + std::to_string(index) +
                    " with enough text to wrap a few times inside a narrow viewport");
  }

  // More distinct texts than the cache holds, so later passes measure through
  // forced evictions; every pass must produce identical metrics either way.
  const auto measure = [&renderer, &texts, &style](std::size_t index) {
    const float width = 120.0F + static_cast<float>(index % 7) * 40.0F;
    return renderer.MeasureText(texts[index], style, width, {.wrap = TextWrap::Word}).size;
  };

  std::vector<Size> first;
  first.reserve(texts.size());
  for (std::size_t index = 0; index < texts.size(); ++index) {
    first.push_back(measure(index));
  }
  for (std::size_t pass = 0; pass < 3; ++pass) {
    for (std::size_t index = 0; index < texts.size(); ++index) {
      const Size size = measure(index);
      REQUIRE(size.width == first[index].width);
      REQUIRE(size.height == first[index].height);
    }
  }
  renderer.Discard();
}

TEST_CASE("LinuxOversizedTextSkipsTheLayoutCacheWithoutEvictingCachedEntries") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  // ParagraphCacheCost() marks paragraphs above paragraph_cache_budget / 64
  // plain bytes as oversized; these exceed that threshold, so every request is
  // handed to the caller as an owning handle instead of being retained.
  const std::string oversized(140'000, 'x');
  const TextLayoutMetrics first =
      renderer.MeasureText(oversized, style, std::numeric_limits<float>::infinity(), {.wrap = TextWrap::NoWrap});
  const TextLayoutMetrics repeated =
      renderer.MeasureText(oversized, style, std::numeric_limits<float>::infinity(), {.wrap = TextWrap::NoWrap});
  REQUIRE(first.size.width > 0.0F);
  REQUIRE(first.size.height > 0.0F);
  REQUIRE(repeated.size.width == first.size.width);
  REQUIRE(repeated.size.height == first.size.height);

  const TextLayoutMetrics cached_before =
      renderer.MeasureText("cached sentence", style, 200.0F, {.wrap = TextWrap::Word});
  for (int index = 0; index < 4; ++index) {
    const TextLayoutMetrics churn = renderer.MeasureText(
        "oversized churn " + std::to_string(index) + " " + oversized,
        style,
        std::numeric_limits<float>::infinity(),
        {.wrap = TextWrap::NoWrap}
    );
    REQUIRE(churn.size.width > 0.0F);
  }

  // The paint path must release the oversized layout with its handle scope too.
  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 64.0F, 16.0F});
  paint.DrawText({0.0F, 0.0F, 64.0F, 16.0F}, oversized, style, {.wrap = TextWrap::NoWrap});
  paint.Finish();
  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 16);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);
  cairo_surface_destroy(surface);

  // Oversized requests must not displace reusable entries or corrupt state.
  const TextLayoutMetrics cached_after =
      renderer.MeasureText("cached sentence", style, 200.0F, {.wrap = TextWrap::Word});
  REQUIRE(cached_after.size.width == cached_before.size.width);
  REQUIRE(cached_after.size.height == cached_before.size.height);
  renderer.Discard();
}

TEST_CASE("LinuxTextDpiScalesEveryFontKindAndRefreshesCachedParagraphs") {
  for (const Font& font : {Font::System(20.0F), Font::Monospace(20.0F), Font::Named("DejaVu Sans", 20.0F),
           Font::FromFamily(TestFontFamily(), 20.0F)}) {
    detail::LinuxRenderer renderer;
    detail::LinuxRenderer reference;
    const TextStyle style{font, Color::Black()};
    const TextLayoutOptions options{.wrap = TextWrap::NoWrap};
    const auto initial = renderer.MeasureText("AA", style, 200.0F, options);
    const auto retained = renderer.CreatePlatformTextLayout("AA", style, 200.0F, options);
    const auto original_caret = retained->CaretRect(2, TextAffinity::Upstream);

    for (const double dpi : {144.0, 96.0, 72.0}) {
      CAPTURE(dpi, font.FamilyKind());
      REQUIRE(renderer.UpdateTextDpi(dpi));
      REQUIRE_FALSE(renderer.UpdateTextDpi(dpi));
      const TextStyle expected{font.WithSize(static_cast<float>(20.0 * dpi / 96.0)), Color::Black()};
      REQUIRE(renderer.MeasureText("AA", style, 200.0F, options).size ==
          reference.MeasureText("AA", expected, 200.0F, options).size);
      REQUIRE(renderer.MeasureRun("AA", style, {}).advance ==
          Catch::Approx(reference.MeasureRun("AA", expected, {}).advance));
      REQUIRE(renderer.Metrics(font).ascent == Catch::Approx(reference.Metrics(expected.font).ascent));
      const auto layout = renderer.CreatePlatformTextLayout("AA", style, 200.0F, options);
      const auto expected_layout = reference.CreatePlatformTextLayout("AA", expected, 200.0F, options);
      REQUIRE(layout->Measure() == expected_layout->Measure());
      REQUIRE(layout->CaretRect(2, TextAffinity::Upstream) ==
          expected_layout->CaretRect(2, TextAffinity::Upstream));
      REQUIRE(retained->Measure() == initial.size);
      REQUIRE(retained->CaretRect(2, TextAffinity::Upstream) == original_caret);
      REQUIRE(reference.MeasureText("AA", style, 200.0F, options).size == initial.size);
      REQUIRE(font.Size() == 20.0F);
    }
    for (const double dpi : {-1.0, 0.0, std::numeric_limits<double>::quiet_NaN(),
             std::numeric_limits<double>::infinity()}) {
      REQUIRE(renderer.UpdateTextDpi(144.0));
      REQUIRE(renderer.UpdateTextDpi(dpi));
      REQUIRE_FALSE(renderer.UpdateTextDpi(96.0));
      REQUIRE(renderer.MeasureText("AA", style, 200.0F, options).size == initial.size);
    }
  }
}

TEST_CASE("LinuxTextDpiKeepsAttributedMeasurementCaretAndPaintAlignedAtDeviceScales") {
  detail::LinuxRenderer renderer;
  detail::LinuxRenderer reference;
  const auto font = Font::FromFamily(TestFontFamily(), 20.0F);
  const TextStyle style{font, Color::Black()};
  const TextStyle expected_style{font.WithSize(30.0F), Color::Black()};
  const auto rich = AttributedText::FromRanges("AA", {{{1, 2}, {.font_size = 30.0F, .font_weight = FontWeight::Bold}}});
  const auto expected =
      AttributedText::FromRanges("AA", {{{1, 2}, {.font_size = 45.0F, .font_weight = FontWeight::Bold}}});
  const TextLayoutOptions options{.wrap = TextWrap::NoWrap};
  const auto retained = renderer.CreatePlatformTextLayout(rich, style, 160.0F, options);
  const auto original_size = retained->Measure();
  REQUIRE(renderer.UpdateTextDpi(144.0));
  const auto layout = renderer.CreatePlatformTextLayout(rich, style, 160.0F, options);
  const auto expected_layout = reference.CreatePlatformTextLayout(expected, expected_style, 160.0F, options);
  REQUIRE(renderer.MeasureText(rich, style, 160.0F, options).size == expected_layout->Measure());
  REQUIRE(layout->Measure() == expected_layout->Measure());
  REQUIRE(layout->CaretRect(2, TextAffinity::Upstream).x == Catch::Approx(51.0F));
  REQUIRE(layout->RangeRects({0, 2}) == expected_layout->RangeRects({0, 2}));
  REQUIRE(layout->HitTest({40.0F, 10.0F}).offset == expected_layout->HitTest({40.0F, 10.0F}).offset);
  REQUIRE(retained->Measure() == original_size);

  auto render = [&](detail::LinuxRenderer& target, const AttributedText& text, const TextStyle& text_style,
                    int device_scale) {
    RenderNode root;
    PaintContext paint(root.content, {0.0F, 0.0F, 160.0F, 60.0F});
    paint.DrawText({0.0F, 0.0F, 160.0F, 60.0F}, text, text_style, options);
    paint.Finish();
    RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 160 * device_scale, 60 * device_scale);
    REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
    cairo_surface_set_device_scale(surface, device_scale, device_scale);
    RenderSnapshot(target, frame, surface);
    const auto* data = cairo_image_surface_get_data(surface);
    std::vector<unsigned char> pixels(data, data + cairo_image_surface_get_stride(surface) * 60 * device_scale);
    cairo_surface_destroy(surface);
    return pixels;
  };
  for (const int device_scale : {1, 2}) {
    CAPTURE(device_scale);
    const auto pixels = render(renderer, rich, style, device_scale);
    REQUIRE(pixels == render(reference, expected, expected_style, device_scale));
    bool has_ink = false;
    for (const auto pixel : pixels) has_ink = has_ink || pixel != 0;
    REQUIRE(has_ink);
  }
}

TEST_CASE("LinuxCustomFontsKeepExactFaceAndPrivateMapAcrossRendererDiscard") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  const auto font = Font::FromFamily(TestFontFamily(), 20.0F);
  const TextStyle regular{font, Color::Black()};
  REQUIRE(renderer.MeasureRun("AA", regular, {}).advance == Catch::Approx(20.0F));
  REQUIRE(renderer.MeasureRun("AA", {font.WithWeight(FontWeight::Bold), Color::Black()}, {}).advance == Catch::Approx(32.0F));
  const auto rich = AttributedText::FromRanges("AA", {{{1, 2}, {.font_weight = FontWeight::Bold}}});
  auto layout = renderer.CreatePlatformTextLayout(rich, regular, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout->CaretRect(2, TextAffinity::Upstream).x == Catch::Approx(26.0F));
  renderer.Discard();
  REQUIRE(layout->Measure().width == Catch::Approx(26.0F));
  REQUIRE(layout->HitTest({20.0F, 10.0F}).offset == 2);
}

TEST_CASE("LinuxSnapshotDrawsAtlasSubRectImageViaCachedTexture") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  // Build a 4x4 RGBA atlas with four distinct 2x2 solid quadrants:
  // top-left red, top-right green, bottom-left blue, bottom-right yellow.
  Bytes pixels(4 * 4 * 4);
  const auto write_pixel = [&](int x, int y, unsigned char r, unsigned char g, unsigned char b) {
    const std::size_t idx = static_cast<std::size_t>((y * 4 + x) * 4);
    pixels[idx + 0] = static_cast<std::byte>(r);
    pixels[idx + 1] = static_cast<std::byte>(g);
    pixels[idx + 2] = static_cast<std::byte>(b);
    pixels[idx + 3] = static_cast<std::byte>(255);
  };
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 4; ++x) {
      if (y < 2 && x < 2) write_pixel(x, y, 255, 0, 0);
      else if (y < 2 && x >= 2) write_pixel(x, y, 0, 255, 0);
      else if (y >= 2 && x < 2) write_pixel(x, y, 0, 0, 255);
      else write_pixel(x, y, 255, 255, 0);
    }
  }
  const Bitmap atlas = Bitmap::FromRgba8(4, 4, std::move(pixels));

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 16.0F, 8.0F});
  paint.DrawImageRect(atlas, {2.0F, 0.0F, 2.0F, 2.0F}, {0.0F, 0.0F, 8.0F, 8.0F}, ImageSampling::Nearest, 1.0F);
  paint.DrawImageRect(atlas, {0.0F, 2.0F, 2.0F, 2.0F}, {8.0F, 0.0F, 8.0F, 8.0F}, ImageSampling::Nearest, 1.0F);
  paint.Finish();
  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 16, 8);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  RenderSnapshot(renderer, frame, surface);
  const auto* out = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE(out[4 * 16 + 4] == 0xFF00FF00U);
  REQUIRE(out[4 * 16 + 12] == 0xFF0000FFU);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxSnapshotCullsOffscreenScrollChildrenWithoutClippingVisibleContent") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  RenderNode offscreen_only;
  offscreen_only.offset = {0.0F, 200.0F};
  {
    PaintContext paint(offscreen_only.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawRect({0.0F, 0.0F, 32.0F, 32.0F}, Color::Rgb(255, 0, 0));
    paint.Finish();
  }
  {
    GtkSnapshot* snapshot = gtk_snapshot_new();
    const RenderFrame frame{.scene = {.root = &offscreen_only}, .damage = {.full = true}, .revision = 1};
    renderer.Snapshot(snapshot, frame, nullptr, {64.0F, 64.0F}, 1.0F);
    GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
    REQUIRE(node == nullptr);
  }

  RenderNode visible_child;
  visible_child.offset = {0.0F, 100.0F};
  {
    PaintContext paint(visible_child.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawRect({0.0F, 0.0F, 32.0F, 32.0F}, Color::Rgb(0, 255, 0));
    paint.Finish();
  }
  RenderNode offscreen_above;
  offscreen_above.offset = {0.0F, 0.0F};
  {
    PaintContext paint(offscreen_above.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawRect({0.0F, 0.0F, 32.0F, 32.0F}, Color::Rgb(255, 0, 0));
    paint.Finish();
  }
  RenderNode scroll_root;
  scroll_root.child_clips.push_back(PushClipCommand{.rect = {0.0F, 0.0F, 64.0F, 64.0F}, .corner_radius = 0.0F});
  scroll_root.children_transform = Transform2D{1.0F, 0.0F, 0.0F, 1.0F, 0.0F, -100.0F};
  scroll_root.children = {&offscreen_above, &visible_child};

  GtkSnapshot* snapshot = gtk_snapshot_new();
  const RenderFrame frame{.scene = {.root = &scroll_root}, .damage = {.full = true}, .revision = 2};
  renderer.Snapshot(snapshot, frame, nullptr, {64.0F, 64.0F}, 1.0F);
  GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
  REQUIRE(node != nullptr);

  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 64, 64);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  cairo_t* cr = cairo_create(surface);
  gsk_render_node_draw(node, cr);
  cairo_destroy(cr);
  gsk_render_node_unref(node);
  cairo_surface_flush(surface);

  const auto* out = reinterpret_cast<const std::uint32_t*>(cairo_image_surface_get_data(surface));
  REQUIRE(out[16 * 64 + 16] == 0xFF00FF00U);
  REQUIRE(out[48 * 64 + 48] == 0U);
  cairo_surface_destroy(surface);
  renderer.Discard();
}

TEST_CASE("LinuxTextRunCachePreservesMetricsAcrossEvictionsAndDpiChanges") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  std::vector<std::string> labels;
  labels.reserve(600);
  std::vector<float> first_advances;
  first_advances.reserve(600);
  for (int index = 0; index < 600; ++index) {
    labels.push_back("Proxy Node #" + std::to_string(index));
    first_advances.push_back(renderer.MeasureRun(labels.back(), style, {}).advance);
  }
  for (std::size_t index = 0; index < labels.size(); ++index) {
    REQUIRE(renderer.MeasureRun(labels[index], style, {}).advance == Catch::Approx(first_advances[index]));
  }
  REQUIRE(renderer.UpdateTextDpi(144.0));
  REQUIRE(renderer.MeasureRun(labels[0], style, {}).advance > first_advances[0]);
  REQUIRE(renderer.UpdateTextDpi(96.0));
  REQUIRE(renderer.MeasureRun(labels[0], style, {}).advance == Catch::Approx(first_advances[0]));
  renderer.Discard();
}

TEST_CASE("LinuxSnapshotPreservesScaledVectorIconBoundsAtLargeTranslatedOrigin") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const auto icon = VectorAsset::Create({0.0F, 0.0F, 24.0F, 24.0F}, {24.0F, 24.0F}, [](VectorBuilder& builder) {
    builder.FillPath(Path{}.MoveTo({7.0F, 2.0F}).LineTo({17.0F, 2.0F}).LineTo({17.0F, 22.0F})
                         .LineTo({7.0F, 22.0F}).Close(), Color::Black());
  });
  RenderNode icon_node;
  icon_node.offset = {300.0F, 300.0F};
  {
    PaintContext paint(icon_node.content, {0.0F, 0.0F, 20.0F, 20.0F});
    paint.DrawImageRect(icon, {0.0F, 0.0F, 24.0F, 24.0F}, {0.0F, 0.0F, 20.0F, 20.0F}, Color::Rgb(0, 255, 0), 1.0F);
    paint.Finish();
  }
  GtkSnapshot* snapshot = gtk_snapshot_new();
  const RenderFrame frame{.scene = {.root = &icon_node}, .damage = {.full = true}, .revision = 1};
  renderer.Snapshot(snapshot, frame, nullptr, {600.0F, 600.0F}, 1.0F);
  GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
  REQUIRE(node != nullptr);
  // Scaled vector paths must stay wrapped in a GskTransformNode so GTK4 does not
  // fold a 2D affine scale into gtk_snapshot_append_cairo at large translated origins.
  graphene_rect_t bounds;
  gsk_render_node_get_bounds(node, &bounds);
  REQUIRE(bounds.origin.x == Catch::Approx(300.0F + 7.0F * 20.0F / 24.0F).margin(0.2F));
  REQUIRE(bounds.origin.y == Catch::Approx(300.0F + 2.0F * 20.0F / 24.0F).margin(0.2F));
  REQUIRE(bounds.size.width == Catch::Approx(10.0F * 20.0F / 24.0F).margin(0.2F));
  REQUIRE(bounds.size.height == Catch::Approx(20.0F * 20.0F / 24.0F).margin(0.2F));
  REQUIRE(gsk_render_node_get_node_type(node) == GSK_TRANSFORM_NODE);
  gsk_render_node_unref(node);
  renderer.Discard();
}

namespace {

std::vector<std::uint32_t> RenderBackdropPixels(detail::LinuxRenderer& renderer, const RenderNode& root,
                                                Size viewport, float scale) {
  GtkSnapshot* snapshot = gtk_snapshot_new();
  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};
  renderer.Snapshot(snapshot, frame, nullptr, viewport, scale);
  GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
  REQUIRE(node != nullptr);
  const int pixel_width = static_cast<int>(std::ceil(viewport.width * scale));
  const int pixel_height = static_cast<int>(std::ceil(viewport.height * scale));
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_width, pixel_height);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  cairo_surface_set_device_scale(surface, scale, scale);
  cairo_t* context = cairo_create(surface);
  REQUIRE(cairo_status(context) == CAIRO_STATUS_SUCCESS);
  gsk_render_node_draw(node, context);
  cairo_destroy(context);
  gsk_render_node_unref(node);
  cairo_surface_flush(surface);

  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(pixel_width) * pixel_height);
  const int stride = cairo_image_surface_get_stride(surface);
  const auto* data = cairo_image_surface_get_data(surface);
  for (int y = 0; y < pixel_height; ++y) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(data + y * stride);
    std::copy_n(row, pixel_width, pixels.data() + static_cast<std::size_t>(y) * pixel_width);
  }
  cairo_surface_destroy(surface);
  return pixels;
}

std::vector<double> ReferenceGaussianBlurChannel(const std::vector<std::uint32_t>& argb, int width, int height,
                                                 int shift, double sigma_x, double sigma_y) {
  const auto kernel = [](double sigma) {
    const int radius = std::max(1, static_cast<int>(std::ceil(4.0 * sigma)));
    std::vector<double> weights(static_cast<std::size_t>(2 * radius + 1));
    double total = 0.0;
    for (int i = -radius; i <= radius; ++i) {
      const double w = std::exp(-0.5 * (static_cast<double>(i) / sigma) * (static_cast<double>(i) / sigma));
      weights[static_cast<std::size_t>(i + radius)] = w;
      total += w;
    }
    for (double& w : weights) w /= total;
    return weights;
  };
  const auto kx = kernel(sigma_x);
  const auto ky = kernel(sigma_y);
  const int rx = static_cast<int>(kx.size() / 2);
  const int ry = static_cast<int>(ky.size() / 2);

  std::vector<double> temp(static_cast<std::size_t>(width) * height);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      double acc = 0.0;
      for (int i = -rx; i <= rx; ++i) {
        const int sx = std::clamp(x + i, 0, width - 1);
        acc += kx[static_cast<std::size_t>(i + rx)] *
               static_cast<double>((argb[static_cast<std::size_t>(y) * width + sx] >> shift) & 0xFFU);
      }
      temp[static_cast<std::size_t>(y) * width + x] = acc;
    }
  }
  std::vector<double> out(static_cast<std::size_t>(width) * height);
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      double acc = 0.0;
      for (int i = -ry; i <= ry; ++i) {
        const int sy = std::clamp(y + i, 0, height - 1);
        acc += ky[static_cast<std::size_t>(i + ry)] * temp[static_cast<std::size_t>(sy) * width + x];
      }
      out[static_cast<std::size_t>(y) * width + x] = acc;
    }
  }
  return out;
}

bool HasGtkGlBackdropDisplay() {
  if (gdk_display_get_default() == nullptr) return false;
  GError* error = nullptr;
  GdkGLContext* context = gdk_display_create_gl_context(gdk_display_get_default(), &error);
  if (context != nullptr) {
    gdk_gl_context_set_allowed_apis(context, GDK_GL_API_GL);
    gdk_gl_context_set_required_version(context, 3, 2);
  }
  const bool ok = context != nullptr && gdk_gl_context_realize(context, &error);
  if (context != nullptr) g_object_unref(context);
  if (error != nullptr) g_error_free(error);
  return ok;
}

} // namespace

TEST_CASE("LinuxBackdropGaussianBlurEliminatesLargeRadiusAliasingAt1xAnd2xScale") {
  if (!HasGtkGlBackdropDisplay()) {
    SKIP("The current test host has no GTK OpenGL display");
  }

  detail::LinuxRenderer renderer;
  renderer.Initialize();

  constexpr Size viewport{240.0F, 160.0F};
  constexpr Rect panel{48.0F, 32.0F, 144.0F, 96.0F};

  // High-frequency 1px vertical stripes and 2px checkerboard at 1x and 2x scale.
  for (const float scale : {1.0F, 2.0F}) {
    CAPTURE(scale);
    const int pw = static_cast<int>(viewport.width * scale);
    const int ph = static_cast<int>(viewport.height * scale);
    const int x0 = static_cast<int>((panel.x + 20.0F) * scale);
    const int x1 = static_cast<int>((panel.x + panel.width - 20.0F) * scale);
    const int y0 = static_cast<int>((panel.y + 16.0F) * scale);
    const int y1 = static_cast<int>((panel.y + panel.height - 16.0F) * scale);

    for (const bool checkerboard : {false, true}) {
      CAPTURE(checkerboard);
      RenderNode root;
      {
        PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
        paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Black());
        if (!checkerboard) {
          for (int x = 0; x < static_cast<int>(viewport.width); x += 2) {
            paint.DrawRect({static_cast<float>(x), 0.0F, 1.0F, viewport.height}, Color::White());
          }
        } else {
          for (int y = 0; y < static_cast<int>(viewport.height); y += 2) {
            for (int x = 0; x < static_cast<int>(viewport.width); x += 2) {
              if (((x / 2) + (y / 2)) % 2 == 0) {
                paint.DrawRect({static_cast<float>(x), static_cast<float>(y), 2.0F, 2.0F}, Color::White());
              }
            }
          }
        }
        paint.DrawBackdrop(panel, BackdropFilter::GaussianBlur(16.0F));
        paint.Finish();
      }
      const auto blurred = RenderBackdropPixels(renderer, root, viewport, scale);

      double sum = 0.0;
      double sum_sq = 0.0;
      double max_grad = 0.0;
      int count = 0;
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          const double v = static_cast<double>((blurred[static_cast<std::size_t>(y) * pw + x] >> 16U) & 0xFFU);
          sum += v;
          sum_sq += v * v;
          ++count;
          if (x + 1 < x1) {
            const double right =
                static_cast<double>((blurred[static_cast<std::size_t>(y) * pw + (x + 1)] >> 16U) & 0xFFU);
            max_grad = std::max(max_grad, std::abs(right - v));
          }
          if (y + 1 < y1) {
            const double down =
                static_cast<double>((blurred[static_cast<std::size_t>(y + 1) * pw + x] >> 16U) & 0xFFU);
            max_grad = std::max(max_grad, std::abs(down - v));
          }
        }
      }
      const double mean = sum / count;
      const double variance = std::max(0.0, sum_sq / count - mean * mean);
      const double stddev = std::sqrt(variance);
      // Old 17-tap sparse sampling produced alternating 0/255 grid aliasing (stddev > 100, max_grad = 255).
      CHECK(mean == Catch::Approx(127.5).margin(4.0));
      CHECK(stddev <= 2.5);
      CHECK(max_grad <= 2.0);
    }

    // High-contrast thin text + step edge compared against high-density reference Gaussian convolution.
    for (const float sigma : {1.5F, 16.0F, 32.0F}) {
      CAPTURE(sigma);
      RenderNode background_only;
      RenderNode with_backdrop;
      const auto record_scene = [&](RenderNode& node, bool include_backdrop) {
        PaintContext paint(node.content, {0.0F, 0.0F, viewport.width, viewport.height});
        paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());
        paint.DrawRect({viewport.width * 0.5F, 0.0F, viewport.width * 0.5F, viewport.height}, Color::Rgb(30, 80, 190));
        const TextStyle text_style{Font::System(12.0F), Color::Black()};
        for (int row = 0; row < 8; ++row) {
          paint.DrawText({8.0F, 8.0F + row * 18.0F, viewport.width - 16.0F, 18.0F},
                         "HuxerUI crisp thin text 1234567890 IIIlll", text_style, {.wrap = TextWrap::NoWrap});
        }
        if (include_backdrop) {
          paint.DrawBackdrop(panel, BackdropFilter::GaussianBlur(sigma));
        }
        paint.Finish();
      };
      record_scene(background_only, false);
      record_scene(with_backdrop, true);

      const auto sharp = RenderBackdropPixels(renderer, background_only, viewport, scale);
      const auto actual = RenderBackdropPixels(renderer, with_backdrop, viewport, scale);
      const double physical_sigma = static_cast<double>(sigma) * static_cast<double>(scale);
      const auto expected_r = ReferenceGaussianBlurChannel(sharp, pw, ph, 16, physical_sigma, physical_sigma);

      double total_err = 0.0;
      double max_err = 0.0;
      int count = 0;
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          const std::size_t idx = static_cast<std::size_t>(y) * pw + x;
          const double actual_r = static_cast<double>((actual[idx] >> 16U) & 0xFFU);
          const double err = std::abs(actual_r - expected_r[idx]);
          total_err += err;
          max_err = std::max(max_err, err);
          ++count;
        }
      }
      CHECK(total_err / count <= 3.0);
      CHECK(max_err <= 8.0);
    }
  }

  renderer.Discard();
}

TEST_CASE("LinuxBackdropBlurHandlesEdgeCasesPremultipliedAlphaAndCustomShaders") {
  if (!HasGtkGlBackdropDisplay()) {
    SKIP("The current test host has no GTK OpenGL display");
  }

  detail::LinuxRenderer renderer;
  renderer.Initialize();

  // 1. sigma = 0 leaves sharp backdrop unchanged.
  {
    constexpr Size viewport{64.0F, 64.0F};
    RenderNode root;
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Black());
    for (int x = 0; x < 64; x += 2) {
      paint.DrawRect({static_cast<float>(x), 0.0F, 1.0F, viewport.height}, Color::White());
    }
    paint.DrawBackdrop({8.0F, 8.0F, 48.0F, 48.0F}, BackdropFilter::GaussianBlur(0.0F));
    paint.Finish();
    const auto pixels = RenderBackdropPixels(renderer, root, viewport, 1.0F);
    CHECK(pixels[32 * 64 + 20] == 0xFFFFFFFFU);
    CHECK(pixels[32 * 64 + 21] == 0xFF000000U);
  }

  // 2. Tiny 4x4 control with large sigma renders cleanly without crash or edge artifacts.
  {
    constexpr Size viewport{4.0F, 4.0F};
    RenderNode root;
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, 4.0F, 4.0F}, Color::Rgb(40, 120, 200));
    paint.DrawBackdrop({0.0F, 0.0F, 4.0F, 4.0F}, BackdropFilter::GaussianBlur(32.0F));
    paint.Finish();
    const auto pixels = RenderBackdropPixels(renderer, root, viewport, 2.0F);
    REQUIRE(pixels.size() == 8 * 8);
    CHECK(((pixels[4 * 8 + 4] >> 24U) & 0xFFU) == 255U);
    CHECK(((pixels[4 * 8 + 4] >> 16U) & 0xFFU) == Catch::Approx(40).margin(2));
    CHECK(((pixels[4 * 8 + 4] >> 8U) & 0xFFU) == Catch::Approx(120).margin(2));
    CHECK((pixels[4 * 8 + 4] & 0xFFU) == Catch::Approx(200).margin(2));
  }

  // 3. Premultiplied sRGB RGBA transparency stays drift-free without dark fringing.
  {
    constexpr Size viewport{96.0F, 96.0F};
    RenderNode root;
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Rgb(255, 0, 0, 0.5F));
    paint.DrawBackdrop({16.0F, 16.0F, 64.0F, 64.0F}, BackdropFilter::GaussianBlur(16.0F));
    paint.Finish();
    const auto pixels = RenderBackdropPixels(renderer, root, viewport, 2.0F);
    const std::uint32_t center = pixels[96 * 192 + 96];
    const unsigned a = (center >> 24U) & 0xFFU;
    const unsigned r = (center >> 16U) & 0xFFU;
    const unsigned g = (center >> 8U) & 0xFFU;
    const unsigned b = center & 0xFFU;
    CHECK(a == Catch::Approx(128).margin(2));
    CHECK(r == Catch::Approx(128).margin(2));
    CHECK(r <= a);
    CHECK(g == 0U);
    CHECK(b == 0U);
  }

  // 4. Custom BackdropShader sampling both sharp and pyramid-blurred inputs at 2x scale keeps aligned UVs.
  {
    constexpr Size viewport{160.0F, 96.0F};
    constexpr Rect panel{16.0F, 16.0F, 128.0F, 64.0F};
    const std::array sources{
        BackdropShader::Source{
            BackdropShader::Language::Glsl,
            R"(
vec4 huxerui_backdrop(HuxerUIBackdropInput data) {
  if (data.position.x < data.size.x * 0.5) {
    return huxerui_sample_backdrop(data, data.position);
  }
  return huxerui_sample_blurred_backdrop(data, data.position);
}
)",
        },
    };
    const auto shader = BackdropShader::FromSources(sources, 0);
    const auto filter = BackdropFilter::FromShader(shader, {}, {.blur_sigma = 16.0F});

    RenderNode root;
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Black());
    for (int x = 0; x < static_cast<int>(viewport.width); x += 2) {
      paint.DrawRect({static_cast<float>(x), 0.0F, 1.0F, viewport.height}, Color::White());
    }
    paint.DrawBackdrop(panel, filter);
    paint.Finish();

    constexpr float scale = 2.0F;
    const int pw = static_cast<int>(viewport.width * scale);
    const auto pixels = RenderBackdropPixels(renderer, root, viewport, scale);
    const int mid_y = static_cast<int>((panel.y + panel.height * 0.5F) * scale);

    // Left half uses huxerui_sample_backdrop: sharp alternating 2px-wide physical stripes (0 and 255).
    const int sharp_x = static_cast<int>((panel.x + 20.0F) * scale);
    const unsigned sharp_a = (pixels[static_cast<std::size_t>(mid_y) * pw + sharp_x] >> 16U) & 0xFFU;
    const unsigned sharp_b = (pixels[static_cast<std::size_t>(mid_y) * pw + sharp_x + 2] >> 16U) & 0xFFU;
    CHECK(std::abs(static_cast<int>(sharp_a) - static_cast<int>(sharp_b)) >= 250);

    // Right half uses huxerui_sample_blurred_backdrop: smooth gray ~127.5 with no stripe aliasing.
    const int blur_start = static_cast<int>((panel.x + panel.width * 0.5F + 8.0F) * scale);
    const int blur_end = static_cast<int>((panel.x + panel.width - 8.0F) * scale);
    for (int x = blur_start; x < blur_end; ++x) {
      const unsigned v = (pixels[static_cast<std::size_t>(mid_y) * pw + x] >> 16U) & 0xFFU;
      CHECK(v == Catch::Approx(127.5).margin(5.0));
    }

    // Re-rendering the same frame reuses cached pyramid targets identically.
    REQUIRE(RenderBackdropPixels(renderer, root, viewport, scale) == pixels);
  }

  // 5. Non-uniform transform (sigma_x = 16, sigma_y = 2) blurs horizontally without smearing vertically.
  {
    constexpr Size viewport{160.0F, 120.0F};
    RenderNode background;
    {
      PaintContext paint(background.content, {0.0F, 0.0F, viewport.width, viewport.height});
      paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Black());
      // Top half has 1px vertical stripes; bottom half is solid black.
      for (int x = 0; x < static_cast<int>(viewport.width); x += 2) {
        paint.DrawRect({static_cast<float>(x), 0.0F, 1.0F, 60.0F}, Color::White());
      }
      paint.Finish();
    }
    RenderNode panel_node;
    panel_node.offset = {16.0F, 16.0F};
    panel_node.transform = {.m11 = 2.0F, .m22 = 0.25F};
    {
      PaintContext paint(panel_node.content, {0.0F, 0.0F, 64.0F, 352.0F});
      paint.DrawBackdrop({0.0F, 0.0F, 64.0F, 352.0F}, BackdropFilter::GaussianBlur(8.0F));
      paint.Finish();
    }
    RenderNode root;
    root.children = {&background, &panel_node};
    const auto pixels = RenderBackdropPixels(renderer, root, viewport, 1.0F);
    // Inside the top half (y = 32), horizontal stripes average smoothly to ~127.5.
    for (int x = 40; x < 120; ++x) {
      const unsigned v = (pixels[static_cast<std::size_t>(32) * 160 + x] >> 16U) & 0xFFU;
      CHECK(v == Catch::Approx(127.5).margin(4.0));
    }
    // 10px below the y = 60 boundary (5 * sigma_y with sigma_y = 2), vertical blur has decayed to ~0.
    const unsigned below = (pixels[static_cast<std::size_t>(70) * 160 + 80] >> 16U) & 0xFFU;
    CHECK(below <= 2U);
  }

  renderer.Discard();
}

namespace {

void CollectRenderNodes(GskRenderNode* node, std::vector<GskRenderNode*>& out) {
  if (node == nullptr) {
    return;
  }
  out.push_back(node);
  switch (gsk_render_node_get_node_type(node)) {
  case GSK_CONTAINER_NODE: {
    const guint count = gsk_container_node_get_n_children(node);
    for (guint index = 0; index < count; ++index) {
      CollectRenderNodes(gsk_container_node_get_child(node, index), out);
    }
    break;
  }
  case GSK_TRANSFORM_NODE:
    CollectRenderNodes(gsk_transform_node_get_child(node), out);
    break;
  case GSK_OPACITY_NODE:
    CollectRenderNodes(gsk_opacity_node_get_child(node), out);
    break;
  case GSK_CLIP_NODE:
    CollectRenderNodes(gsk_clip_node_get_child(node), out);
    break;
  case GSK_ROUNDED_CLIP_NODE:
    CollectRenderNodes(gsk_rounded_clip_node_get_child(node), out);
    break;
  case GSK_FILL_NODE:
    CollectRenderNodes(gsk_fill_node_get_child(node), out);
    break;
  case GSK_STROKE_NODE:
    CollectRenderNodes(gsk_stroke_node_get_child(node), out);
    break;
  case GSK_BLUR_NODE:
    CollectRenderNodes(gsk_blur_node_get_child(node), out);
    break;
  case GSK_COLOR_MATRIX_NODE:
    CollectRenderNodes(gsk_color_matrix_node_get_child(node), out);
    break;
  case GSK_SHADOW_NODE:
    CollectRenderNodes(gsk_shadow_node_get_child(node), out);
    break;
  case GSK_REPEAT_NODE:
    CollectRenderNodes(gsk_repeat_node_get_child(node), out);
    break;
  case GSK_BLEND_NODE:
    CollectRenderNodes(gsk_blend_node_get_bottom_child(node), out);
    CollectRenderNodes(gsk_blend_node_get_top_child(node), out);
    break;
  case GSK_CROSS_FADE_NODE:
    CollectRenderNodes(gsk_cross_fade_node_get_start_child(node), out);
    CollectRenderNodes(gsk_cross_fade_node_get_end_child(node), out);
    break;
  case GSK_MASK_NODE:
    CollectRenderNodes(gsk_mask_node_get_source(node), out);
    CollectRenderNodes(gsk_mask_node_get_mask(node), out);
    break;
  case GSK_DEBUG_NODE:
    CollectRenderNodes(gsk_debug_node_get_child(node), out);
    break;
  case GSK_SUBSURFACE_NODE:
    CollectRenderNodes(gsk_subsurface_node_get_child(node), out);
    break;
  default:
    break;
  }
}

void AssertNoFractionalY2DTranslateNodes(GskRenderNode* root) {
  std::vector<GskRenderNode*> nodes;
  CollectRenderNodes(root, nodes);
  for (GskRenderNode* node : nodes) {
    if (gsk_render_node_get_node_type(node) != GSK_TRANSFORM_NODE) {
      continue;
    }
    GskTransform* transform = gsk_transform_node_get_transform(node);
    if (gsk_transform_get_category(transform) == GSK_TRANSFORM_CATEGORY_2D_TRANSLATE) {
      float dx = 0.0F;
      float dy = 0.0F;
      gsk_transform_to_translate(transform, &dx, &dy);
      CAPTURE(dx, dy);
      REQUIRE(dy == std::floor(dy));
    }
  }
}

std::size_t CountRenderNodeType(GskRenderNode* root, GskRenderNodeType type) {
  std::vector<GskRenderNode*> nodes;
  CollectRenderNodes(root, nodes);
  std::size_t count = 0;
  for (GskRenderNode* node : nodes) {
    if (gsk_render_node_get_node_type(node) == type) {
      ++count;
    }
  }
  return count;
}

std::vector<std::uint32_t> RenderFrameToPixels(detail::LinuxRenderer& renderer, const RenderFrame& frame,
                                               Size viewport, float scale) {
  GtkSnapshot* snapshot = gtk_snapshot_new();
  renderer.Snapshot(snapshot, frame, nullptr, viewport, scale);
  GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
  REQUIRE(node != nullptr);
  const int pixel_width = static_cast<int>(std::ceil(viewport.width * scale));
  const int pixel_height = static_cast<int>(std::ceil(viewport.height * scale));
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_width, pixel_height);
  REQUIRE(cairo_surface_status(surface) == CAIRO_STATUS_SUCCESS);
  cairo_surface_set_device_scale(surface, scale, scale);
  cairo_t* context = cairo_create(surface);
  REQUIRE(cairo_status(context) == CAIRO_STATUS_SUCCESS);
  gsk_render_node_draw(node, context);
  cairo_destroy(context);
  gsk_render_node_unref(node);
  cairo_surface_flush(surface);

  std::vector<std::uint32_t> pixels(static_cast<std::size_t>(pixel_width) * pixel_height);
  const int stride = cairo_image_surface_get_stride(surface);
  const auto* data = cairo_image_surface_get_data(surface);
  for (int y = 0; y < pixel_height; ++y) {
    const auto* row = reinterpret_cast<const std::uint32_t*>(data + y * stride);
    std::copy_n(row, pixel_width, pixels.data() + static_cast<std::size_t>(y) * pixel_width);
  }
  cairo_surface_destroy(surface);
  return pixels;
}

bool ContainsGtkHotPinkFallback(const std::vector<std::uint32_t>& pixels) noexcept {
  for (const std::uint32_t pixel : pixels) {
    const unsigned a = (pixel >> 24U) & 0xFFU;
    const unsigned r = (pixel >> 16U) & 0xFFU;
    const unsigned g = (pixel >> 8U) & 0xFFU;
    const unsigned b = pixel & 0xFFU;
    if (a == 255U && r == 255U && g == 105U && b == 180U) {
      return true;
    }
  }
  return false;
}

} // namespace

TEST_CASE("LinuxFrameDamageTrackerSkipsEmptyDamageAndCoalescesPendingRects") {
  detail::LinuxFrameDamageTracker tracker;
  REQUIRE(tracker.ShouldQueueDraw());
  const DamageRegion initial = tracker.ConsumeForSnapshot();
  REQUIRE(initial.full);
  REQUIRE_FALSE(tracker.ShouldQueueDraw());

  tracker.Merge(DamageRegion{.full = false, .rects = {}}, false);
  REQUIRE_FALSE(tracker.ShouldQueueDraw());

  const Rect dirty_a{12.0F, 24.0F, 48.0F, 48.0F};
  const Rect dirty_b{100.0F, 40.0F, 20.0F, 30.0F};
  tracker.Merge(DamageRegion{.full = false, .rects = {dirty_a}}, false);
  tracker.Merge(DamageRegion{.full = false, .rects = {dirty_b}}, false);
  REQUIRE(tracker.ShouldQueueDraw());
  const DamageRegion merged = tracker.ConsumeForSnapshot();
  REQUIRE_FALSE(merged.full);
  REQUIRE(merged.rects.size() == 2);
  REQUIRE(merged.rects[0] == dirty_a);
  REQUIRE(merged.rects[1] == dirty_b);
  REQUIRE_FALSE(tracker.ShouldQueueDraw());

  // Presentation redraw wakes GTK without fabricating dirty scene damage.
  tracker.MarkPresentationRedraw();
  REQUIRE(tracker.ShouldQueueDraw());
  const DamageRegion presentation = tracker.ConsumeForSnapshot();
  REQUIRE_FALSE(presentation.full);
  REQUIRE(presentation.rects.empty());

  // Overflowing tracked rects promotes cleanly to full damage.
  for (int index = 0; index < 70; ++index) {
    tracker.Merge(DamageRegion{.full = false, .rects = {{static_cast<float>(index), 0.0F, 1.0F, 1.0F}}}, false);
  }
  REQUIRE(tracker.ShouldQueueDraw());
  const DamageRegion overflow = tracker.ConsumeForSnapshot();
  REQUIRE(overflow.full);
  REQUIRE(overflow.rects.empty());

  tracker.Reset();
  REQUIRE(tracker.ShouldQueueDraw());
  REQUIRE(tracker.ConsumeForSnapshot().full);
}

TEST_CASE("LinuxRendererReusesCachedGskNodesAcrossSiblingUpdatesAndReclaimsOnUnmount") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{240.0F, 160.0F};

  RenderNode static_leaf;
  static_leaf.id = 11;
  static_leaf.revision = 1;
  static_leaf.offset = {8.0F, 8.0F};
  {
    PaintContext paint(static_leaf.content, {0.0F, 0.0F, 80.0F, 40.0F});
    paint.DrawShadow({4.0F, 4.0F, 72.0F, 32.0F}, Color::Rgb(0, 0, 0, 0.25F), {0.0F, 2.0F}, 6.0F, 0.0F, CornerRadii{6.0F});
    paint.DrawRect({4.0F, 4.0F, 72.0F, 32.0F}, Color::Rgb(40, 120, 220), CornerRadii{6.0F});
    paint.DrawText({10.0F, 10.0F, 60.0F, 20.0F}, "Static", TextStyle{Font::System(12.0F), Color::White()});
    paint.Finish();
  }

  RenderNode static_card;
  static_card.id = 10;
  static_card.revision = 1;
  static_card.offset = {10.0F, 10.0F};
  static_card.children = {&static_leaf};
  {
    PaintContext paint(static_card.content, {0.0F, 0.0F, 100.0F, 60.0F});
    paint.DrawRect({0.0F, 0.0F, 100.0F, 60.0F}, Color::Rgb(240, 244, 248), CornerRadii{8.0F});
    paint.DrawBorder({0.0F, 0.0F, 100.0F, 60.0F}, Color::Rgb(180, 190, 200), StrokeStyle{.width = 1.0F},
                     CornerRadii{8.0F});
    paint.Finish();
  }

  RenderNode animated_badge;
  animated_badge.id = 20;
  animated_badge.revision = 1;
  animated_badge.offset = {160.0F, 20.0F};
  const auto rebuild_badge = [&](std::uint64_t rev, Color color) {
    animated_badge.revision = rev;
    animated_badge.content = PaintSequence{};
    PaintContext paint(animated_badge.content, {0.0F, 0.0F, 48.0F, 48.0F});
    paint.DrawRect({0.0F, 0.0F, 48.0F, 48.0F}, color, CornerRadii{8.0F});
    paint.Finish();
  };
  rebuild_badge(1, Color::Rgb(220, 40, 40));

  RenderNode root;
  root.id = 1;
  root.revision = 1;
  root.children = {&static_card, &animated_badge};

  auto snapshot_frame = [&](std::uint64_t frame_rev, float scale = 1.0F) {
    GtkSnapshot* snap = gtk_snapshot_new();
    const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = false, .rects = {}}, .revision = frame_rev};
    renderer.Snapshot(snap, frame, nullptr, viewport, scale);
    GskRenderNode* node = gtk_snapshot_free_to_node(snap);
    REQUIRE(node != nullptr);
    return node;
  };

  // Frame 1 populates caches.
  GskRenderNode* frame1 = snapshot_frame(1);
  std::vector<GskRenderNode*> nodes1;
  CollectRenderNodes(frame1, nodes1);
  const std::unordered_set<GskRenderNode*> ptrs1(nodes1.begin(), nodes1.end());
  REQUIRE(renderer.Stats().cached_subtree_nodes >= 2);
  REQUIRE(renderer.Stats().cached_sequence_nodes >= 3);

  // Frame 2 mutates only the sibling badge; static_card subtree must reuse its exact GskRenderNode* pointer.
  rebuild_badge(2, Color::Rgb(40, 200, 80));
  const auto hits_before = renderer.Stats().subtree_cache_hits;
  GskRenderNode* frame2 = snapshot_frame(2);
  std::vector<GskRenderNode*> nodes2;
  CollectRenderNodes(frame2, nodes2);
  std::size_t reused_ptrs = 0;
  for (GskRenderNode* node : nodes2) {
    if (ptrs1.contains(node)) {
      ++reused_ptrs;
    }
  }
  REQUIRE(reused_ptrs > 0);
  REQUIRE(renderer.Stats().subtree_cache_hits > hits_before);
  gsk_render_node_unref(frame2);

  // Moving static_card offset & transform must still hit its local-coordinate cached subtree GskRenderNode*.
  static_card.offset = {24.0F, 36.0F};
  static_card.transform = Transform2D{1.0F, 0.0F, 0.0F, 1.0F, 4.0F, 2.0F};
  const auto hits_before_move = renderer.Stats().subtree_cache_hits;
  GskRenderNode* frame3 = snapshot_frame(3);
  std::vector<GskRenderNode*> nodes3;
  CollectRenderNodes(frame3, nodes3);
  std::size_t reused_after_move = 0;
  for (GskRenderNode* node : nodes3) {
    if (ptrs1.contains(node)) {
      ++reused_after_move;
    }
  }
  REQUIRE(reused_after_move > 0);
  REQUIRE(renderer.Stats().subtree_cache_hits > hits_before_move);
  gsk_render_node_unref(frame3);

  // Changing scale invalidates cached GskRenderNode* pointers (no stale pointer reuse).
  GskRenderNode* frame4 = snapshot_frame(4, 2.0F);
  std::vector<GskRenderNode*> nodes4;
  CollectRenderNodes(frame4, nodes4);
  for (GskRenderNode* node : nodes4) {
    REQUIRE_FALSE(ptrs1.contains(node));
  }
  gsk_render_node_unref(frame4);

  // Changing text DPI clears all cached GskRenderNode* entries.
  REQUIRE(renderer.UpdateTextDpi(144.0));
  REQUIRE(renderer.Stats().cached_subtree_nodes == 0);
  REQUIRE(renderer.Stats().cached_sequence_nodes == 0);
  REQUIRE(renderer.UpdateTextDpi(96.0));

  // Unmounting children sweeps their cached entries at frame end.
  root.children = {&animated_badge};
  GskRenderNode* frame5 = snapshot_frame(5);
  gsk_render_node_unref(frame5);
  REQUIRE(renderer.Stats().cached_subtree_nodes <= 2);

  // Churning 200 distinct mount/unmount node IDs must never grow cache unboundedly.
  for (std::uint64_t step = 0; step < 200; ++step) {
    RenderNode ephemeral;
    ephemeral.id = 1000 + step;
    ephemeral.revision = 1;
    PaintContext paint(ephemeral.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawRect({0.0F, 0.0F, 32.0F, 32.0F}, Color::Rgb(100, 120, 140));
    paint.Finish();
    root.children = {&ephemeral};
    GskRenderNode* frame = snapshot_frame(10 + step);
    gsk_render_node_unref(frame);
  }
  REQUIRE(renderer.Stats().cached_subtree_nodes <= 2);
  REQUIRE(renderer.Stats().cached_sequence_nodes <= 1);

  // Rendering an empty root reclaims all remaining cached nodes.
  RenderNode empty_root;
  {
    GtkSnapshot* snap = gtk_snapshot_new();
    const RenderFrame frame{.scene = {.root = &empty_root}, .damage = {.full = true, .rects = {}}, .revision = 999};
    renderer.Snapshot(snap, frame, nullptr, viewport, 1.0F);
    if (GskRenderNode* node = gtk_snapshot_free_to_node(snap)) {
      gsk_render_node_unref(node);
    }
  }
  REQUIRE(renderer.Stats().cached_subtree_nodes == 0);
  REQUIRE(renderer.Stats().cached_sequence_nodes == 0);

  gsk_render_node_unref(frame1);
  renderer.Discard();
}

TEST_CASE("LinuxRendererPreservesFullNodeGeometryWhenCachedUnderPartialViewportClip") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{64.0F, 64.0F};

  RenderNode tall_card;
  tall_card.id = 50;
  tall_card.revision = 1;
  tall_card.offset = {8.0F, 48.0F};
  {
    PaintContext paint(tall_card.content, {0.0F, 0.0F, 48.0F, 48.0F});
    paint.DrawRect({0.0F, 0.0F, 48.0F, 16.0F}, Color::Rgb(255, 0, 0));
    paint.DrawRect({0.0F, 24.0F, 48.0F, 16.0F}, Color::Rgb(0, 255, 0));
    paint.Finish();
  }

  // Frame 1: only the top red band is inside the 64x64 viewport; bottom green band is below y = 64.
  const RenderFrame frame1{.scene = {.root = &tall_card}, .damage = {.full = true, .rects = {}}, .revision = 1};
  const auto pixels1 = RenderFrameToPixels(renderer, frame1, viewport, 1.0F);
  REQUIRE(pixels1[56 * 64 + 24] == 0xFFFF0000U);

  // Frame 2: scroll the identical node (same id & revision) into view; green band must appear unclipped and hit cache.
  tall_card.offset = {8.0F, 8.0F};
  const auto seq_hits_before = renderer.Stats().sequence_cache_hits;
  const auto sub_hits_before = renderer.Stats().subtree_cache_hits;
  const RenderFrame frame2{.scene = {.root = &tall_card}, .damage = {.full = false, .rects = {}}, .revision = 2};
  const auto pixels2 = RenderFrameToPixels(renderer, frame2, viewport, 1.0F);
  REQUIRE(pixels2[16 * 64 + 24] == 0xFFFF0000U);
  REQUIRE(pixels2[40 * 64 + 24] == 0xFF00FF00U);
  REQUIRE((renderer.Stats().sequence_cache_hits > seq_hits_before ||
           renderer.Stats().subtree_cache_hits > sub_hits_before));
  renderer.Discard();
}

TEST_CASE("LinuxRendererSkipsStaticNodeCacheForDynamicCommands") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const auto texture = std::make_shared<linux::PixelTexture>(Size{2.0F, 2.0F});
  const auto publish_solid = [&](unsigned char r, unsigned char g, unsigned char b) {
    std::array<std::byte, 16> bytes{};
    for (std::size_t idx = 0; idx < 4; ++idx) {
      bytes[idx * 4 + 0] = static_cast<std::byte>(r);
      bytes[idx * 4 + 1] = static_cast<std::byte>(g);
      bytes[idx * 4 + 2] = static_cast<std::byte>(b);
      bytes[idx * 4 + 3] = static_cast<std::byte>(255);
    }
    texture->Publish({2, 2, 8, linux::PixelFormat::Rgba8888, bytes});
  };
  publish_solid(255, 0, 0);

  RenderNode dynamic_node;
  dynamic_node.id = 77;
  dynamic_node.revision = 1;
  {
    PaintContext paint(dynamic_node.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawImage(texture, {0.0F, 0.0F, 32.0F, 32.0F}, ImageSampling::Nearest, 1.0F);
    paint.Finish();
  }
  const RenderFrame frame1{.scene = {.root = &dynamic_node}, .damage = {.full = true, .rects = {}}, .revision = 1};
  const auto pixels1 = RenderFrameToPixels(renderer, frame1, {32.0F, 32.0F}, 1.0F);
  REQUIRE(pixels1[16 * 32 + 16] == 0xFFFF0000U);
  REQUIRE(renderer.Stats().cached_sequence_nodes == 0);
  REQUIRE(renderer.Stats().cached_subtree_nodes == 0);

  // Publishing a new ExternalTexture frame must be observed even when node.revision is unchanged.
  publish_solid(0, 255, 0);
  const RenderFrame frame2{.scene = {.root = &dynamic_node}, .damage = {.full = false, .rects = {}}, .revision = 2};
  const auto pixels2 = RenderFrameToPixels(renderer, frame2, {32.0F, 32.0F}, 1.0F);
  REQUIRE(pixels2[16 * 32 + 16] == 0xFF00FF00U);
  REQUIRE(renderer.Stats().cached_sequence_nodes == 0);
  REQUIRE(renderer.Stats().cached_subtree_nodes == 0);
  renderer.Discard();
}

TEST_CASE("LinuxRendererEmitsNativeGskNodesForHighFrequencyPrimitives") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const TextStyle label_style{Font::System(13.0F), Color::Rgb(20, 30, 40)};
  const auto rich_text = AttributedText::FromRanges(
      "Styled Text", {{{0, 6}, {.foreground = Color::Rgb(220, 40, 40), .decoration = TextDecoration::Underline}}});

  RenderNode root;
  PaintContext paint(root.content, {0.0F, 0.0F, 240.0F, 200.0F});
  paint.DrawShadow({12.0F, 12.0F, 80.0F, 40.0F}, Color::Rgb(0, 0, 0, 0.3F), {0.0F, 4.0F}, 9.0F, 0.0F, CornerRadii{8.0F});
  paint.DrawRect({12.0F, 12.0F, 80.0F, 40.0F}, Color::Rgb(250, 250, 252), CornerRadii{8.0F});
  paint.DrawRect(
      {104.0F, 12.0F, 60.0F, 40.0F},
      LinearGradient{
          .start = {0.0F, 0.0F},
          .end = {1.0F, 1.0F},
          .stops = {{0.0F, Color::Rgb(255, 100, 50)}, {1.0F, Color::Rgb(50, 100, 255)}},
      },
      CornerRadii{6.0F}
  );
  paint.DrawRect(
      {172.0F, 12.0F, 56.0F, 40.0F},
      RadialGradient{
          .radius = {0.5F, 0.5F},
          .stops = {{0.0F, Color::White()}, {1.0F, Color::Rgb(30, 60, 180)}},
      },
      CornerRadii{6.0F}
  );
  paint.DrawBorder({12.0F, 12.0F, 80.0F, 40.0F}, Color::Rgb(120, 130, 150), StrokeStyle{.width = 2.0F},
                   CornerRadii{8.0F});
  paint.DrawBorder({104.0F, 12.0F, 60.0F, 40.0F}, Color::Rgb(20, 140, 80),
                   StrokeStyle{.width = 2.0F, .join = StrokeJoin::Round, .dash_pattern = {4.0F, 2.0F}},
                   CornerRadii{4.0F});
  paint.FillPath(Path::RoundedRect({12.0F, 64.0F, 48.0F, 28.0F}, CornerRadii{4.0F}), Color::Rgb(60, 180, 120));
  paint.StrokePath(Path{}.MoveTo({72.0F, 68.0F}).LineTo({120.0F, 88.0F}),
                   LinearGradient{
                       .start = {0.0F, 0.0F},
                       .end = {1.0F, 0.0F},
                       .stops = {{0.0F, Color::Rgb(255, 0, 0)}, {1.0F, Color::Rgb(0, 0, 255)}},
                   },
                   {72.0F, 68.0F, 48.0F, 20.0F}, StrokeStyle{.width = 3.0F, .cap = StrokeCap::Round});
  paint.DrawCircle({150.0F, 78.0F}, 12.0F, Color::Rgb(200, 140, 20));
  paint.DrawLine({172.0F, 68.0F}, {224.0F, 88.0F}, Color::Rgb(90, 90, 200),
                 StrokeStyle{.width = 2.0F, .dash_pattern = {4.0F, 3.0F}});
  paint.DrawArc({200.0F, 120.0F}, 14.0F, 0.0F, 2.4F, Color::Rgb(200, 60, 140), StrokeStyle{.width = 3.0F});
  paint.DrawText({12.0F, 108.0F, 120.0F, 24.0F}, rich_text, label_style);
  paint.DrawText({12.0F, 136.0F, 120.0F, 24.0F}, "Plain Text", label_style);
  paint.DrawTextRun({12.0F, 160.0F, 120.0F, 24.0F}, {12.0F, 176.0F}, "Run Text",
                    TextStyle{Font::System(13.0F), Color::Rgb(30, 80, 180), TextDecoration::Underline});
  paint.Finish();

  const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};
  GskRenderNode* node = Snapshot(renderer, frame);
  REQUIRE(CountRenderNodeType(node, GSK_CAIRO_NODE) == 0);
  REQUIRE(CountRenderNodeType(node, GSK_COLOR_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_LINEAR_GRADIENT_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_RADIAL_GRADIENT_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_BORDER_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_OUTSET_SHADOW_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_FILL_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_STROKE_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_TEXT_NODE) > 0);
  REQUIRE(CountRenderNodeType(node, GSK_ROUNDED_CLIP_NODE) > 0);
  gsk_render_node_unref(node);
  renderer.Discard();
}

TEST_CASE("LinuxRendererNativePrimitivesRenderConsistentlyAcrossScalesTransformsAndClips") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{200.0F, 160.0F};

  // Nested rounded clip + 2D scale/rotate transform + shadow + EvenOdd donut + solid/dashed borders.
  RenderNode transformed_child;
  transformed_child.id = 2;
  transformed_child.offset = {100.0F, 24.0F};
  transformed_child.transform = Transform2D{1.25F, 0.25F, -0.25F, 1.25F, 0.0F, 0.0F};
  {
    PaintContext paint(transformed_child.content, {0.0F, 0.0F, 64.0F, 64.0F});
    paint.DrawRect({4.0F, 4.0F, 48.0F, 48.0F}, Color::Rgb(40, 160, 90), CornerRadii{8.0F});
    paint.DrawBorder({4.0F, 4.0F, 48.0F, 48.0F}, Color::Rgb(20, 60, 40), StrokeStyle{.width = 2.0F}, CornerRadii{8.0F});
    paint.Finish();
  }

  RenderNode root;
  root.id = 1;
  root.children = {&transformed_child};
  {
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    // Outset shadow with offset + spread: shifted/expanded caster interior stays excluded, outer falloff visible.
    paint.DrawShadow({20.0F, 20.0F, 40.0F, 40.0F}, Color::Black(), {4.0F, 6.0F}, 9.0F, 2.0F, CornerRadii{6.0F});

    // EvenOdd donut path: outer ring filled blue, inner hole stays transparent.
    Path donut;
    donut.MoveTo({16.0F, 92.0F}).LineTo({64.0F, 92.0F}).LineTo({64.0F, 140.0F}).LineTo({16.0F, 140.0F}).Close();
    donut.MoveTo({28.0F, 104.0F}).LineTo({52.0F, 104.0F}).LineTo({52.0F, 128.0F}).LineTo({28.0F, 128.0F}).Close();
    paint.FillPath(donut, Color::Rgb(0, 90, 220), PathFillRule::EvenOdd);

    // Nested clip confining a wide red rect to a 24x24 rounded box.
    paint.PushClip({96.0F, 96.0F, 48.0F, 48.0F}, CornerRadii{10.0F});
    paint.PushClip({104.0F, 104.0F, 24.0F, 24.0F});
    paint.DrawRect({80.0F, 80.0F, 80.0F, 80.0F}, Color::Rgb(230, 40, 40));
    paint.PopClip();
    paint.PopClip();
    paint.Finish();
  }

  for (const float scale : {1.0F, 2.0F}) {
    CAPTURE(scale);
    const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};
    const auto pixels = RenderFrameToPixels(renderer, frame, viewport, scale);
    REQUIRE_FALSE(ContainsGtkHotPinkFallback(pixels));
    const int pw = static_cast<int>(viewport.width * scale);
    const auto sample = [&](float x, float y) {
      const int px = static_cast<int>(std::floor(x * scale));
      const int py = static_cast<int>(std::floor(y * scale));
      return pixels[static_cast<std::size_t>(py) * pw + px];
    };

    // Shadow caster covers [22..66, 24..68]; center (44, 46) is excluded, outside left edge (19, 46) has shadow alpha.
    REQUIRE(sample(44.0F, 46.0F) == 0U);
    REQUIRE((sample(19.0F, 46.0F) >> 24U) > 0U);
    REQUIRE((sample(69.0F, 46.0F) >> 24U) > 0U);

    // EvenOdd donut: ring (20, 116) is solid blue, center hole (40, 116) is transparent.
    REQUIRE(sample(20.0F, 116.0F) == 0xFF005ADCU);
    REQUIRE(sample(40.0F, 116.0F) == 0U);

    // Nested clip: inside (116, 116) is red, outside inner clip (136, 116) is transparent.
    REQUIRE(sample(116.0F, 116.0F) == 0xFFE62828U);
    REQUIRE(sample(136.0F, 116.0F) == 0U);

    // Transformed child center maps near (128, 60) and paints green without software fallback.
    const std::uint32_t transformed_pixel = sample(128.0F, 60.0F);
    REQUIRE(((transformed_pixel >> 8U) & 0xFFU) > ((transformed_pixel >> 16U) & 0xFFU));
  }

  renderer.Discard();
}

TEST_CASE("LinuxRendererNativeTextAndTextRunsMatchPangoCairoAcrossScales") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();

  const auto font = Font::FromFamily(TestFontFamily(), 16.0F);
  const TextStyle base_style{font, Color::Rgb(20, 30, 40)};
  const auto rich = AttributedText::FromRanges(
      "ABCD",
      {
          {{0, 2}, {.foreground = Color::Rgb(210, 30, 40), .background = Color::Rgb(240, 230, 140)}},
          {{2, 4}, {.foreground = Color::Rgb(20, 90, 210), .decoration = TextDecoration::Underline}},
      }
  );
  constexpr Size viewport{160.0F, 96.0F};

  RenderNode root;
  {
    PaintContext paint(root.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());
    paint.DrawText({8.0F, 8.0F, 144.0F, 36.0F}, rich, base_style, {.wrap = TextWrap::NoWrap});
    paint.DrawTextRuns({
        TextRun{
            .bounds = {8.0F, 48.0F, 60.0F, 32.0F},
            .baseline_origin = {8.0F, 72.0F},
            .text = "AA",
            .style = TextStyle{font, Color::Rgb(180, 20, 20), TextDecoration::Underline},
            .shaping = {},
        },
        TextRun{
            .bounds = {40.0F, 48.0F, 80.0F, 32.0F},
            .baseline_origin = {40.0F, 72.0F},
            .text = "BB",
            .style = TextStyle{font.WithWeight(FontWeight::Bold), Color::Rgb(20, 130, 40),
                               TextDecoration::StrikeThrough},
            .shaping = {},
        },
    });
    paint.Finish();
  }

  // Compare native GSK text rendering against a forced Cairo-path reference (via BackdropScenePainter with sigma=0).
  RenderNode cairo_reference;
  {
    PaintContext paint(cairo_reference.content, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());
    paint.DrawText({8.0F, 8.0F, 144.0F, 36.0F}, rich, base_style, {.wrap = TextWrap::NoWrap});
    paint.DrawTextRuns({
        TextRun{
            .bounds = {8.0F, 48.0F, 60.0F, 32.0F},
            .baseline_origin = {8.0F, 72.0F},
            .text = "AA",
            .style = TextStyle{font, Color::Rgb(180, 20, 20), TextDecoration::Underline},
            .shaping = {},
        },
        TextRun{
            .bounds = {40.0F, 48.0F, 80.0F, 32.0F},
            .baseline_origin = {40.0F, 72.0F},
            .text = "BB",
            .style = TextStyle{font.WithWeight(FontWeight::Bold), Color::Rgb(20, 130, 40),
                               TextDecoration::StrikeThrough},
            .shaping = {},
        },
    });
    paint.DrawBackdrop({0.0F, 0.0F, viewport.width, viewport.height}, BackdropFilter::GaussianBlur(0.0F));
    paint.Finish();
  }

  for (const float scale : {1.0F, 2.0F}) {
    CAPTURE(scale);
    const RenderFrame native_frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};
    const auto native_pixels = RenderFrameToPixels(renderer, native_frame, viewport, scale);

    // Native GSK path must emit GskTextNode (and zero GskCairoNode) with visible colored spans and runs.
    {
      GtkSnapshot* snap = gtk_snapshot_new();
      renderer.Snapshot(snap, native_frame, nullptr, viewport, scale);
      GskRenderNode* node = gtk_snapshot_free_to_node(snap);
      REQUIRE(node != nullptr);
      REQUIRE(CountRenderNodeType(node, GSK_CAIRO_NODE) == 0);
      REQUIRE(CountRenderNodeType(node, GSK_TEXT_NODE) >= 2);
      gsk_render_node_unref(node);
    }

    int red_pixels = 0;
    int blue_pixels = 0;
    int green_pixels = 0;
    int highlight_pixels = 0;
    for (const std::uint32_t pixel : native_pixels) {
      const int r = static_cast<int>((pixel >> 16U) & 0xFFU);
      const int g = static_cast<int>((pixel >> 8U) & 0xFFU);
      const int b = static_cast<int>(pixel & 0xFFU);
      if (r > 150 && g < 100 && b < 100) ++red_pixels;
      if (b > 150 && r < 100) ++blue_pixels;
      if (g > 100 && r < 80 && b < 80) ++green_pixels;
      if (r > 220 && g > 210 && b < 180) ++highlight_pixels;
    }
    REQUIRE(red_pixels > 0);
    REQUIRE(blue_pixels > 0);
    REQUIRE(green_pixels > 0);
    REQUIRE(highlight_pixels > 0);

    if (HasGtkGlBackdropDisplay()) {
      const RenderFrame ref_frame{.scene = {.root = &cairo_reference}, .damage = {.full = true, .rects = {}}, .revision = 2};
      const auto ref_pixels = RenderFrameToPixels(renderer, ref_frame, viewport, scale);
      REQUIRE(ref_pixels.size() == native_pixels.size());
      double total_diff = 0.0;
      for (std::size_t idx = 0; idx < native_pixels.size(); ++idx) {
        for (int shift : {0, 8, 16, 24}) {
          const int a = static_cast<int>((native_pixels[idx] >> shift) & 0xFFU);
          const int b = static_cast<int>((ref_pixels[idx] >> shift) & 0xFFU);
          total_diff += std::abs(a - b);
        }
      }
      const double mean_channel_diff = total_diff / (static_cast<double>(native_pixels.size()) * 4.0);
      CHECK(mean_channel_diff <= 1.0);
    }
  }

  renderer.Discard();
}

TEST_CASE("LinuxRendererNativePrimitivesMatchCairoReferenceAt1xAnd2x") {
  if (!HasGtkGlBackdropDisplay()) {
    SKIP("The current test host has no GTK OpenGL display");
  }

  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{240.0F, 200.0F};

  const auto record_primitives = [&](PaintSequence& sequence, bool include_cairo_backdrop) {
    PaintContext paint(sequence, {0.0F, 0.0F, viewport.width, viewport.height});
    paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());

    // Rounded solid rect, skewed linear gradient rect, and quarter-turned radial gradient rect.
    paint.DrawRect({10.0F, 10.0F, 64.0F, 36.0F}, Color::Rgb(35, 110, 215), CornerRadii{8.0F});
    paint.DrawRect(
        {84.0F, 10.0F, 68.0F, 36.0F},
        LinearGradient{
            .start = {0.0F, 0.0F},
            .end = {1.0F, 1.0F},
            .stops = {{0.0F, Color::Rgb(240, 80, 40)}, {0.5F, Color::Rgb(250, 210, 60)}, {1.0F, Color::Rgb(40, 120, 230)}},
            .transform = Transform2D{1.0F, 0.35F, -0.2F, 1.0F, 0.0F, 0.0F},
        },
        CornerRadii{6.0F}
    );
    paint.DrawRect(
        {162.0F, 10.0F, 68.0F, 36.0F},
        RadialGradient{
            .radius = {0.45F, 0.25F},
            .stops = {{0.0F, Color::Rgb(255, 255, 255)}, {1.0F, Color::Rgb(40, 70, 160)}},
            .transform = Transform2D{0.0F, 1.0F, -1.0F, 0.0F, 1.0F, 0.0F},
        },
        CornerRadii{6.0F}
    );

    // Solid rounded border and dashed round-join border.
    paint.DrawBorder({10.0F, 56.0F, 64.0F, 36.0F}, Color::Rgb(30, 50, 90), StrokeStyle{.width = 2.0F},
                     CornerRadii{8.0F});
    paint.DrawBorder({84.0F, 56.0F, 68.0F, 36.0F}, Color::Rgb(20, 140, 80),
                     StrokeStyle{.width = 2.0F, .join = StrokeJoin::Round, .dash_pattern = {6.0F, 4.0F}},
                     CornerRadii{6.0F});

    // Blurred outset shadow with offset, spread, and rounded corners.
    paint.DrawShadow({172.0F, 60.0F, 44.0F, 28.0F}, Color::Rgb(0, 0, 0, 0.45F), {2.0F, 4.0F}, 9.0F, 1.0F,
                     CornerRadii{6.0F});

    // Path fill (linear gradient), path stroke (round cap + dash), circle, line, arc.
    paint.FillPath(
        Path{}.MoveTo({16.0F, 112.0F}).LineTo({68.0F, 112.0F}).LineTo({56.0F, 156.0F}).LineTo({16.0F, 148.0F}).Close(),
        LinearGradient{
            .start = {0.0F, 0.0F},
            .end = {1.0F, 0.0F},
            .stops = {{0.0F, Color::Rgb(200, 40, 120)}, {1.0F, Color::Rgb(40, 180, 200)}},
        }
    );
    paint.StrokePath(
        Path{}.MoveTo({84.0F, 118.0F}).LineTo({112.0F, 152.0F}).LineTo({146.0F, 118.0F}),
        Color::Rgb(160, 60, 20),
        StrokeStyle{.width = 3.0F, .cap = StrokeCap::Round, .join = StrokeJoin::Round, .dash_pattern = {8.0F, 4.0F}}
    );
    paint.DrawCircle({180.0F, 134.0F}, 16.0F, Color::Rgb(210, 140, 30));
    paint.DrawLine({16.0F, 178.0F}, {116.0F, 178.0F}, Color::Rgb(60, 60, 180),
                   StrokeStyle{.width = 3.0F, .cap = StrokeCap::Round, .dash_pattern = {10.0F, 5.0F}});
    paint.DrawArc({180.0F, 174.0F}, 16.0F, -0.5F, 2.5F, Color::Rgb(180, 40, 120),
                  StrokeStyle{.width = 3.0F, .cap = StrokeCap::Round});

    if (include_cairo_backdrop) {
      paint.DrawBackdrop({0.0F, 0.0F, viewport.width, viewport.height}, BackdropFilter::GaussianBlur(0.0F));
    }
    paint.Finish();
  };

  RenderNode native_root;
  record_primitives(native_root.content, false);
  RenderNode cairo_root;
  record_primitives(cairo_root.content, true);

  for (const float scale : {1.0F, 2.0F}) {
    CAPTURE(scale);
    const RenderFrame native_frame{.scene = {.root = &native_root}, .damage = {.full = true, .rects = {}}, .revision = 1};
    const RenderFrame cairo_frame{.scene = {.root = &cairo_root}, .damage = {.full = true, .rects = {}}, .revision = 2};

    {
      GtkSnapshot* snap = gtk_snapshot_new();
      renderer.Snapshot(snap, native_frame, nullptr, viewport, scale);
      GskRenderNode* node = gtk_snapshot_free_to_node(snap);
      REQUIRE(node != nullptr);
      REQUIRE(CountRenderNodeType(node, GSK_CAIRO_NODE) == 0);
      gsk_render_node_unref(node);
    }

    const auto native_pixels = RenderFrameToPixels(renderer, native_frame, viewport, scale);
    const auto cairo_pixels = RenderFrameToPixels(renderer, cairo_frame, viewport, scale);
    REQUIRE(native_pixels.size() == cairo_pixels.size());
    REQUIRE_FALSE(ContainsGtkHotPinkFallback(native_pixels));

    double total_diff = 0.0;
    std::size_t mismatched_pixels = 0;
    for (std::size_t idx = 0; idx < native_pixels.size(); ++idx) {
      int max_channel_diff = 0;
      for (int shift : {0, 8, 16, 24}) {
        const int a = static_cast<int>((native_pixels[idx] >> shift) & 0xFFU);
        const int b = static_cast<int>((cairo_pixels[idx] >> shift) & 0xFFU);
        const int diff = std::abs(a - b);
        total_diff += diff;
        max_channel_diff = std::max(max_channel_diff, diff);
      }
      if (max_channel_diff > 16) {
        ++mismatched_pixels;
      }
    }
    const double mean_channel_diff = total_diff / (static_cast<double>(native_pixels.size()) * 4.0);
    const double mismatch_ratio = static_cast<double>(mismatched_pixels) / static_cast<double>(native_pixels.size());
    CAPTURE(mean_channel_diff, mismatch_ratio);
    CHECK(mean_channel_diff <= 1.0);
    CHECK(mismatch_ratio <= 0.01);
  }

  renderer.Discard();
}

TEST_CASE("LinuxBackdropReusesCachedOutputForDisjointDamageAndUsesLocalizedCapture") {
  if (!HasGtkGlBackdropDisplay()) {
    SKIP("The current test host has no GTK OpenGL display");
  }

  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{320.0F, 200.0F};
  constexpr float scale = 2.0F;
  const std::uint64_t full_viewport_pixels =
      static_cast<std::uint64_t>(viewport.width * scale) * static_cast<std::uint64_t>(viewport.height * scale);

  const std::array custom_sources{
      BackdropShader::Source{
          BackdropShader::Language::Glsl,
          R"(
vec4 huxerui_backdrop(HuxerUIBackdropInput data) {
  vec4 blurred = huxerui_sample_blurred_backdrop(data, data.position);
  return vec4(blurred.rgb * vec3(0.9, 0.95, 1.0), blurred.a);
}
)",
      },
  };
  const auto custom_shader = BackdropShader::FromSources(custom_sources, 0);

  enum class BackdropCase { InteriorNativeBlur, EdgeGlBlur, CustomShader };
  for (const BackdropCase kind : {BackdropCase::InteriorNativeBlur, BackdropCase::EdgeGlBlur, BackdropCase::CustomShader}) {
    CAPTURE(static_cast<int>(kind));
    renderer.Discard();
    renderer.Initialize();

    const Rect panel = kind == BackdropCase::InteriorNativeBlur ? Rect{80.0F, 60.0F, 96.0F, 64.0F}
                       : kind == BackdropCase::EdgeGlBlur       ? Rect{0.0F, 0.0F, 80.0F, 60.0F}
                                                                : Rect{24.0F, 24.0F, 96.0F, 64.0F};
    const BackdropFilter filter =
        kind == BackdropCase::CustomShader ? BackdropFilter::FromShader(custom_shader, {}, {.blur_sigma = 10.0F})
                                           : BackdropFilter::GaussianBlur(10.0F);
    const Rect badge_rect{260.0F, 148.0F, 44.0F, 40.0F};

    RenderNode background;
    background.id = 10;
    const auto paint_background = [&](std::uint64_t rev, Color accent) {
      background.revision = rev;
      background.content = PaintSequence{};
      PaintContext paint(background.content, {0.0F, 0.0F, viewport.width, viewport.height});
      paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::Rgb(235, 240, 245));
      paint.DrawRect({panel.x + 12.0F, panel.y + 8.0F, 48.0F, 40.0F}, accent);
      paint.Finish();
    };
    paint_background(1, Color::Rgb(20, 80, 220));

    RenderNode backdrop_node;
    backdrop_node.id = 20;
    backdrop_node.revision = 1;
    {
      PaintContext paint(backdrop_node.content, {0.0F, 0.0F, viewport.width, viewport.height});
      paint.DrawBackdrop(panel, filter, CornerRadii{8.0F});
      paint.Finish();
    }

    RenderNode badge;
    badge.id = 30;
    const auto paint_badge = [&](std::uint64_t rev, Color color) {
      badge.revision = rev;
      badge.content = PaintSequence{};
      PaintContext paint(badge.content, badge_rect);
      paint.DrawRect(badge_rect, color);
      paint.Finish();
    };
    paint_badge(1, Color::Rgb(220, 40, 40));

    RenderNode root;
    root.id = 1;
    root.revision = 1;
    root.children = {&background, &backdrop_node, &badge};

    // Frame 1: full redraw computes the backdrop once.
    const RenderFrame frame1{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 1};
    const auto pixels1 = RenderFrameToPixels(renderer, frame1, viewport, scale);
    const auto stats1 = renderer.Stats();
    REQUIRE(stats1.cached_backdrops == 1);
    if (kind == BackdropCase::InteriorNativeBlur) {
      REQUIRE(stats1.native_blur_backdrop_executions == 1);
      REQUIRE(stats1.backdrop_filter_executions == 0);
    } else {
      REQUIRE(stats1.backdrop_filter_executions == 1);
      REQUIRE(stats1.last_backdrop_capture_pixels > 0);
      REQUIRE(stats1.last_backdrop_capture_pixels < full_viewport_pixels);
    }

    // Frame 2: disjoint badge update must reuse cached backdrop without re-running blur or GL filter.
    paint_badge(2, Color::Rgb(30, 200, 70));
    const RenderFrame frame2{
        .scene = {.root = &root},
        .damage = {.full = false, .rects = {badge_rect}},
        .revision = 2,
    };
    const auto pixels2 = RenderFrameToPixels(renderer, frame2, viewport, scale);
    const auto stats2 = renderer.Stats();
    REQUIRE(stats2.backdrop_cache_hits == stats1.backdrop_cache_hits + 1);
    REQUIRE(stats2.backdrop_filter_executions == stats1.backdrop_filter_executions);
    REQUIRE(stats2.native_blur_backdrop_executions == stats1.native_blur_backdrop_executions);

    const int pw = static_cast<int>(viewport.width * scale);
    const auto sample = [&](const std::vector<std::uint32_t>& buf, float x, float y) {
      return buf[static_cast<std::size_t>(static_cast<int>(y * scale)) * pw + static_cast<int>(x * scale)];
    };
    REQUIRE(sample(pixels2, panel.x + panel.width * 0.5F, panel.y + panel.height * 0.5F) ==
            sample(pixels1, panel.x + panel.width * 0.5F, panel.y + panel.height * 0.5F));
    REQUIRE(sample(pixels2, badge_rect.x + 16.0F, badge_rect.y + 16.0F) == 0xFF1EC846U);

    // Frame 3: intersecting background mutation must recompute backdrop and update pixels.
    paint_background(2, Color::Rgb(230, 60, 20));
    const RenderFrame frame3{
        .scene = {.root = &root},
        .damage = {.full = false, .rects = {{panel.x + 12.0F, panel.y + 8.0F, 48.0F, 40.0F}}},
        .revision = 3,
    };
    const auto pixels3 = RenderFrameToPixels(renderer, frame3, viewport, scale);
    const auto stats3 = renderer.Stats();
    if (kind == BackdropCase::InteriorNativeBlur) {
      REQUIRE(stats3.native_blur_backdrop_executions == stats2.native_blur_backdrop_executions + 1);
    } else {
      REQUIRE(stats3.backdrop_filter_executions == stats2.backdrop_filter_executions + 1);
    }
    const std::uint32_t before_center = sample(pixels1, panel.x + 36.0F, panel.y + 28.0F);
    const std::uint32_t after_center = sample(pixels3, panel.x + 36.0F, panel.y + 28.0F);
    REQUIRE(((after_center >> 16U) & 0xFFU) > ((before_center >> 16U) & 0xFFU));

    // Frame 4: unmounting the backdrop reclaims cached backdrop entry.
    root.children = {&background, &badge};
    const RenderFrame frame4{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = 4};
    static_cast<void>(RenderFrameToPixels(renderer, frame4, viewport, scale));
    REQUIRE(renderer.Stats().cached_backdrops == 0);
  }

  renderer.Discard();
}

TEST_CASE("LinuxRendererSplitsFractionalYTranslationsAcrossCachesClipsFallbacksAndTransforms") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{240.0F, 180.0F};

  const auto snapshot_and_check = [&](const RenderNode& root, std::uint64_t rev, float scale = 1.0F) {
    GtkSnapshot* snap = gtk_snapshot_new();
    const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true, .rects = {}}, .revision = rev};
    renderer.Snapshot(snap, frame, nullptr, viewport, scale);
    GskRenderNode* node = gtk_snapshot_free_to_node(snap);
    REQUIRE(node != nullptr);
    AssertNoFractionalY2DTranslateNodes(node);
    return node;
  };

  // 1. Single fractional-Y container (offset.y = 40.5) exercising subtree_nodes, sequence_nodes,
  //    and native GSK primitives (rects, gradients, borders, shadows, paths, lines, arcs, text, images).
  {
    Bytes bitmap_bytes(4 * 4 * 4, std::byte{255});
    const Bitmap sprite = Bitmap::FromRgba8(4, 4, std::move(bitmap_bytes));

    RenderNode leaf;
    leaf.id = 101;
    leaf.revision = 1;
    leaf.offset = {8.0F, 8.0F};
    {
      PaintContext paint(leaf.content, {0.0F, 0.0F, 120.0F, 80.0F});
      paint.DrawShadow({4.0F, 4.0F, 100.0F, 40.0F}, Color::Rgb(0, 0, 0, 0.25F), {0.0F, 2.0F}, 6.0F, 0.0F,
                       CornerRadii{6.0F});
      paint.DrawRect({4.0F, 4.0F, 100.0F, 40.0F}, Color::Rgb(40, 120, 220), CornerRadii{6.0F});
      paint.DrawBorder({4.0F, 4.0F, 100.0F, 40.0F}, Color::Rgb(20, 60, 140),
                       StrokeStyle{.width = 2.0F, .join = StrokeJoin::Round, .dash_pattern = {4.0F, 2.0F}},
                       CornerRadii{6.0F});
      paint.FillPath(Path::RoundedRect({8.0F, 50.0F, 30.0F, 16.0F}, CornerRadii{3.0F}), Color::Rgb(50, 190, 120));
      paint.DrawLine({44.0F, 58.0F}, {84.0F, 58.0F}, Color::Rgb(220, 90, 40), StrokeStyle{.width = 2.0F});
      paint.DrawArc({100.0F, 58.0F}, 8.0F, 0.0F, 2.5F, Color::Rgb(190, 50, 180), StrokeStyle{.width = 2.0F});
      paint.DrawText({10.0F, 12.0F, 80.0F, 20.0F}, "Subpixel", TextStyle{Font::System(12.0F), Color::White()});
      paint.DrawImage(sprite, {90.0F, 12.0F, 12.0F, 12.0F}, ImageSampling::Nearest, 1.0F);
      paint.Finish();
    }

    RenderNode container;
    container.id = 100;
    container.revision = 1;
    container.offset = {0.0F, 40.5F};
    container.children = {&leaf};
    {
      PaintContext paint(container.content, {0.0F, 0.0F, 160.0F, 100.0F});
      paint.DrawRect({0.0F, 0.0F, 160.0F, 100.0F}, Color::Rgb(240, 244, 248), CornerRadii{8.0F});
      paint.Finish();
    }

    GskRenderNode* frame1 = snapshot_and_check(container, 1);
    REQUIRE(renderer.Stats().cached_subtree_nodes >= 1);
    REQUIRE(renderer.Stats().cached_sequence_nodes >= 2);
    const auto hits_before = renderer.Stats().subtree_cache_hits;
    GskRenderNode* frame2 = snapshot_and_check(container, 2);
    REQUIRE(renderer.Stats().subtree_cache_hits > hits_before);
    gsk_render_node_unref(frame1);
    gsk_render_node_unref(frame2);
  }

  // 2. Nested sidebar (offset.x = 68.5) + 0.5pt titlebar divider (offset.y = 40.5) with ClipChildren
  //    (both rect and path clip) and a rounded linear-gradient foreground indicator bar at [30..32].
  {
    RenderNode body_bg;
    body_bg.id = 202;
    body_bg.revision = 1;
    {
      PaintContext paint(body_bg.content, {0.0F, 0.0F, 140.0F, 100.0F});
      paint.DrawRect({0.0F, 0.0F, 140.0F, 100.0F}, Color::Rgb(24, 30, 44));
      paint.Finish();
    }

    RenderNode body_host;
    body_host.id = 201;
    body_host.revision = 1;
    body_host.offset = {0.0F, 40.5F};
    body_host.child_clips.push_back(PushClipCommand{.rect = {0.0F, 0.0F, 140.0F, 100.0F}, .corner_radius = 6.0F});
    body_host.child_clips.push_back(PushPathClipCommand{
        .path = Path::RoundedRect({2.0F, 2.0F, 136.0F, 96.0F}, CornerRadii{4.0F}),
        .fill_rule = PathFillRule::NonZero,
    });
    body_host.children = {&body_bg};
    {
      PaintContext paint(body_host.foreground, {0.0F, 0.0F, 140.0F, 100.0F});
      paint.DrawRect(
          {10.0F, 30.0F, 60.0F, 2.0F},
          LinearGradient{
              .start = {0.0F, 0.0F},
              .end = {1.0F, 0.0F},
              .stops = {{0.0F, Color::Rgb(56, 189, 248)}, {1.0F, Color::Rgb(99, 102, 241)}},
          },
          CornerRadii{1.0F}
      );
      paint.Finish();
    }

    RenderNode sidebar_shell;
    sidebar_shell.id = 200;
    sidebar_shell.revision = 1;
    sidebar_shell.offset = {68.5F, 0.0F};
    sidebar_shell.children = {&body_host};

    GskRenderNode* node = snapshot_and_check(sidebar_shell, 3);
    gsk_render_node_unref(node);

    // Indicator sits at canvas y = [70.5, 72.5] -> spans physical rows 70, 71, 72 at scale=1.
    const RenderFrame frame{.scene = {.root = &sidebar_shell}, .damage = {.full = true, .rects = {}}, .revision = 4};
    const auto pixels = RenderFrameToPixels(renderer, frame, viewport, 1.0F);
    const int pw = static_cast<int>(viewport.width);
    const std::uint32_t bg_above = pixels[69 * pw + 90];
    const std::uint32_t bar_top = pixels[70 * pw + 90];
    const std::uint32_t bar_mid = pixels[71 * pw + 90];
    const std::uint32_t bar_bottom = pixels[72 * pw + 90];
    const std::uint32_t bg_below = pixels[73 * pw + 90];
    REQUIRE(bar_top != bg_above);
    REQUIRE(bar_mid != bg_above);
    REQUIRE(bar_bottom != bg_below);
    REQUIRE(bg_below == bg_above);
  }

  // 3. Negative fractional Y (offset.y = -0.5, scroll children_transform dy = -12.3),
  //    non-dyadic fractional Y (48.1), and tiny negative boundary (-1e-10).
  {
    RenderNode child_a;
    child_a.id = 301;
    child_a.revision = 1;
    child_a.offset = {10.0F, 48.1F};
    {
      PaintContext paint(child_a.content, {0.0F, 0.0F, 40.0F, 20.0F});
      paint.DrawRect({0.0F, 0.0F, 40.0F, 20.0F}, Color::Rgb(240, 80, 60));
      paint.Finish();
    }

    RenderNode child_b;
    child_b.id = 302;
    child_b.revision = 1;
    child_b.offset = {60.0F, -1e-10F};
    {
      PaintContext paint(child_b.content, {0.0F, 0.0F, 40.0F, 20.0F});
      paint.DrawRect({0.0F, 0.0F, 40.0F, 20.0F}, Color::Rgb(60, 200, 120));
      paint.Finish();
    }

    RenderNode scroller;
    scroller.id = 300;
    scroller.revision = 1;
    scroller.offset = {0.0F, -0.5F};
    scroller.children_transform = Transform2D{1.0F, 0.0F, 0.0F, 1.0F, 0.0F, -12.3F};
    scroller.children = {&child_a, &child_b};

    GskRenderNode* node = snapshot_and_check(scroller, 5);
    gsk_render_node_unref(node);

    // child_a lands at y = -0.5 - 12.3 + 48.1 = 35.3 -> center row 45 must be solid red.
    const RenderFrame frame{.scene = {.root = &scroller}, .damage = {.full = true, .rects = {}}, .revision = 6};
    const auto pixels = RenderFrameToPixels(renderer, frame, viewport, 1.0F);
    REQUIRE(pixels[45 * static_cast<int>(viewport.width) + 25] == 0xFFF0503CU);
  }

  // 4. Cairo fallback Flush() under fractional Y (rotated RadialGradient + DrawPathShadow + thick DrawBorder).
  {
    const Transform2D forty_five_deg{0.70710677F, 0.70710677F, -0.70710677F, 0.70710677F, 0.5F, -0.20710677F};
    Path diamond;
    diamond.MoveTo({80.0F, 10.0F}).LineTo({100.0F, 30.0F}).LineTo({80.0F, 50.0F}).LineTo({60.0F, 30.0F}).Close();

    RenderNode cairo_child;
    cairo_child.id = 401;
    cairo_child.revision = 1;
    cairo_child.offset = {0.0F, 40.5F};
    {
      PaintContext paint(cairo_child.content, {0.0F, 0.0F, 160.0F, 64.0F});
      paint.DrawRect(
          {10.0F, 10.0F, 36.0F, 36.0F},
          RadialGradient{
              .radius = {0.45F, 0.2F},
              .stops = {{0.0F, Color::Rgb(255, 60, 40)}, {1.0F, Color::Rgb(40, 80, 220)}},
              .transform = forty_five_deg,
          }
      );
      paint.DrawPathShadow(diamond, Color::Rgb(0, 0, 0, 0.5F), {2.0F, 2.0F}, 6.0F);
      paint.DrawBorder({120.0F, 12.0F, 12.0F, 12.0F}, Color::Rgb(30, 180, 90), StrokeStyle{.width = 8.0F});
      paint.Finish();
    }

    RenderNode root;
    root.id = 400;
    root.revision = 1;
    root.children = {&cairo_child};

    GskRenderNode* node = snapshot_and_check(root, 7);
    REQUIRE(CountRenderNodeType(node, GSK_CAIRO_NODE) >= 1);
    gsk_render_node_unref(node);

    if (HasGtkGlBackdropDisplay()) {
      RenderNode ref_bg;
      ref_bg.children = {&cairo_child};
      {
        PaintContext paint(ref_bg.content, {0.0F, 0.0F, viewport.width, viewport.height});
        paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());
        paint.Finish();
      }
      RenderNode ref_with_backdrop;
      ref_with_backdrop.children = {&ref_bg};
      {
        PaintContext paint(ref_with_backdrop.foreground, {0.0F, 0.0F, viewport.width, viewport.height});
        paint.DrawBackdrop({0.0F, 0.0F, viewport.width, viewport.height}, BackdropFilter::GaussianBlur(0.0F));
        paint.Finish();
      }
      const auto native_pixels = RenderFrameToPixels(
          renderer, {.scene = {.root = &ref_bg}, .damage = {.full = true, .rects = {}}, .revision = 8}, viewport, 1.0F);
      const auto ref_pixels = RenderFrameToPixels(
          renderer, {.scene = {.root = &ref_with_backdrop}, .damage = {.full = true, .rects = {}}, .revision = 9},
          viewport, 1.0F);
      REQUIRE(native_pixels == ref_pixels);
    }
  }

  // 5. Non-translate transform (scale + rotate) and PushTransformCommand under a fractional-Y ancestor,
  //    plus a nested cached subtree with its own fractional Y inside the scaled child.
  {
    RenderNode inner_cached;
    inner_cached.id = 503;
    inner_cached.revision = 1;
    inner_cached.offset = {0.0F, 10.5F};
    {
      PaintContext paint(inner_cached.content, {0.0F, 0.0F, 40.0F, 24.0F});
      paint.DrawRect({0.0F, 0.0F, 40.0F, 24.0F}, Color::Rgb(30, 160, 210), CornerRadii{4.0F});
      paint.Finish();
    }

    RenderNode scaled_child;
    scaled_child.id = 502;
    scaled_child.revision = 1;
    scaled_child.offset = {40.0F, 12.0F};
    scaled_child.transform = Transform2D{1.2F, 0.25F, -0.25F, 1.2F, 0.0F, 0.0F};
    scaled_child.children = {&inner_cached};
    {
      PaintContext paint(scaled_child.content, {0.0F, 0.0F, 64.0F, 48.0F});
      paint.DrawRect({0.0F, 0.0F, 56.0F, 36.0F}, Color::Rgb(210, 70, 50), CornerRadii{6.0F});
      paint.Finish();
    }

    RenderNode seq_transform_child;
    seq_transform_child.id = 504;
    seq_transform_child.revision = 1;
    seq_transform_child.offset = {130.0F, 12.0F};
    {
      PaintContext paint(seq_transform_child.content, {0.0F, 0.0F, 80.0F, 80.0F});
      paint.PushTransform(Transform2D{1.15F, 0.2F, -0.2F, 1.15F, 4.0F, 2.0F});
      paint.DrawRect({0.0F, 0.0F, 36.0F, 28.0F}, Color::Rgb(40, 180, 90), CornerRadii{4.0F});
      paint.PopTransform();
      paint.Finish();
    }

    RenderNode fractional_parent;
    fractional_parent.id = 501;
    fractional_parent.revision = 1;
    fractional_parent.offset = {0.0F, 40.5F};
    fractional_parent.children = {&scaled_child, &seq_transform_child};

    RenderNode scene_root;
    scene_root.id = 500;
    scene_root.revision = 1;
    scene_root.children = {&fractional_parent};
    {
      PaintContext paint(scene_root.content, {0.0F, 0.0F, viewport.width, viewport.height});
      paint.DrawRect({0.0F, 0.0F, viewport.width, viewport.height}, Color::White());
      paint.Finish();
    }

    GskRenderNode* node = snapshot_and_check(scene_root, 10, 2.0F);
    gsk_render_node_unref(node);

    const auto native_pixels = RenderFrameToPixels(
        renderer, {.scene = {.root = &scene_root}, .damage = {.full = true, .rects = {}}, .revision = 11}, viewport,
        2.0F);
    REQUIRE_FALSE(ContainsGtkHotPinkFallback(native_pixels));

    if (HasGtkGlBackdropDisplay()) {
      RenderNode ref_root;
      ref_root.children = {&scene_root};
      {
        PaintContext paint(ref_root.foreground, {0.0F, 0.0F, viewport.width, viewport.height});
        paint.DrawBackdrop({0.0F, 0.0F, viewport.width, viewport.height}, BackdropFilter::GaussianBlur(0.0F));
        paint.Finish();
      }
      const auto ref_pixels = RenderFrameToPixels(
          renderer, {.scene = {.root = &ref_root}, .damage = {.full = true, .rects = {}}, .revision = 12}, viewport,
          2.0F);
      REQUIRE(native_pixels.size() == ref_pixels.size());
      double total_diff = 0.0;
      std::size_t mismatched = 0;
      for (std::size_t idx = 0; idx < native_pixels.size(); ++idx) {
        int max_diff = 0;
        for (int shift : {0, 8, 16, 24}) {
          const int diff = std::abs(static_cast<int>((native_pixels[idx] >> shift) & 0xFFU) -
                                    static_cast<int>((ref_pixels[idx] >> shift) & 0xFFU));
          total_diff += diff;
          max_diff = std::max(max_diff, diff);
        }
        if (max_diff > 16) {
          ++mismatched;
        }
      }
      const double mean_diff = total_diff / (static_cast<double>(native_pixels.size()) * 4.0);
      const double mismatch_ratio = static_cast<double>(mismatched) / static_cast<double>(native_pixels.size());
      CAPTURE(mean_diff, mismatch_ratio);
      CHECK(mean_diff <= 1.0);
      CHECK(mismatch_ratio <= 0.01);
    }
  }

  renderer.Discard();
}

TEST_CASE("LinuxRendererPreservesSubtreeAndSequenceCacheHitsAcrossHorizontalMotionAtFractionalY") {
  detail::LinuxRenderer renderer;
  renderer.Initialize();
  constexpr Size viewport{240.0F, 160.0F};

  RenderNode card_leaf;
  card_leaf.id = 602;
  card_leaf.revision = 1;
  card_leaf.offset = {8.0F, 8.0F};
  {
    PaintContext paint(card_leaf.content, {0.0F, 0.0F, 80.0F, 36.0F});
    paint.DrawRect({0.0F, 0.0F, 80.0F, 36.0F}, Color::Rgb(50, 120, 220), CornerRadii{6.0F});
    paint.DrawText({8.0F, 8.0F, 64.0F, 20.0F}, "Cached", TextStyle{Font::System(12.0F), Color::White()});
    paint.Finish();
  }

  RenderNode card;
  card.id = 601;
  card.revision = 1;
  card.offset = {0.0F, 40.5F};
  card.children = {&card_leaf};
  {
    PaintContext paint(card.content, {0.0F, 0.0F, 100.0F, 56.0F});
    paint.DrawRect({0.0F, 0.0F, 100.0F, 56.0F}, Color::Rgb(235, 240, 248), CornerRadii{8.0F});
    paint.Finish();
  }

  RenderNode badge;
  badge.id = 603;
  badge.revision = 1;
  badge.offset = {180.0F, 40.5F};
  const auto paint_badge = [&](std::uint64_t rev, Color color) {
    badge.revision = rev;
    badge.content = PaintSequence{};
    PaintContext paint(badge.content, {0.0F, 0.0F, 32.0F, 32.0F});
    paint.DrawRect({0.0F, 0.0F, 32.0F, 32.0F}, color, CornerRadii{4.0F});
    paint.Finish();
  };
  paint_badge(1, Color::Rgb(220, 40, 40));

  RenderNode root;
  root.id = 600;
  root.revision = 1;
  root.children = {&card, &badge};

  auto snap_frame = [&](std::uint64_t rev) {
    GtkSnapshot* snap = gtk_snapshot_new();
    const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = false, .rects = {}}, .revision = rev};
    renderer.Snapshot(snap, frame, nullptr, viewport, 1.0F);
    GskRenderNode* node = gtk_snapshot_free_to_node(snap);
    REQUIRE(node != nullptr);
    AssertNoFractionalY2DTranslateNodes(node);
    return node;
  };

  // Frame 1 populates caches at y = 40.5.
  GskRenderNode* frame1 = snap_frame(1);
  std::vector<GskRenderNode*> nodes1;
  CollectRenderNodes(frame1, nodes1);
  const std::unordered_set<GskRenderNode*> ptrs1(nodes1.begin(), nodes1.end());

  // Frames 2..5: sibling updates AND horizontal motion (integer and fractional X) at fixed y = 40.5
  // must preserve 100% subtree cache hits and exact GskRenderNode* pointer reuse.
  std::uint64_t rev = 2;
  for (const float x : {0.0F, 12.3F, 68.5F, -14.7F}) {
    CAPTURE(x);
    card.offset = {x, 40.5F};
    paint_badge(rev, Color::Rgb(40, static_cast<unsigned char>(100 + rev * 20), 90));
    const auto hits_before = renderer.Stats().subtree_cache_hits;
    GskRenderNode* frame = snap_frame(rev);
    REQUIRE(renderer.Stats().subtree_cache_hits > hits_before);
    std::vector<GskRenderNode*> nodes;
    CollectRenderNodes(frame, nodes);
    bool reused = false;
    for (GskRenderNode* n : nodes) {
      if (ptrs1.contains(n)) {
        reused = true;
        break;
      }
    }
    REQUIRE(reused);
    gsk_render_node_unref(frame);
    ++rev;
  }

  // Changing vertical subpixel phase (40.5 -> 40.25) invalidates the cached subtree cleanly
  // so no stale 0.5-shifted node is reused.
  card.offset = {0.0F, 40.25F};
  const auto misses_before = renderer.Stats().subtree_cache_misses;
  GskRenderNode* phase_changed = snap_frame(rev);
  REQUIRE(renderer.Stats().subtree_cache_misses > misses_before);
  std::vector<GskRenderNode*> phase_nodes;
  CollectRenderNodes(phase_changed, phase_nodes);
  for (GskRenderNode* n : phase_nodes) {
    REQUIRE_FALSE(ptrs1.contains(n));
  }
  gsk_render_node_unref(phase_changed);
  gsk_render_node_unref(frame1);
  renderer.Discard();
}

} // namespace huxerui::test
