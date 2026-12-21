#include "runtime_test_support.h"

#include <objbase.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

#include <huxerui/bitmap.h>
#include <huxerui/paint.h>
#include <huxerui/render_scene.h>
#include <huxerui/text.h>

#include "win32_renderer.h"
#include "text/text_internal.h"
#include "font_test_support.h"

namespace huxerui::detail {

struct Win32RendererTestAccess {
  static std::vector<std::uint32_t> ReadPixels(Win32Renderer& renderer) {
    return renderer.ReadPixels();
  }
};

} // namespace huxerui::detail

namespace huxerui::test {
namespace {

struct RendererComScope {
  RendererComScope() {
    REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  }
  ~RendererComScope() {
    CoUninitialize();
  }
};

struct RendererWindow {
  HWND handle = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 128, 128, nullptr, nullptr, nullptr, nullptr);
  ~RendererWindow() {
    if (handle) {
      DestroyWindow(handle);
    }
  }
};

struct PaintFixture {
  RendererComScope com;
  RendererWindow window;
  detail::Win32Renderer renderer;
  float dpi = 96.0F;

  PaintFixture() {
    REQUIRE(window.handle != nullptr);
    renderer.Initialize();
    renderer.Resize(window.handle, dpi);
  }

  std::vector<std::uint32_t> Draw(const RenderNode& root) {
    RECT bounds{};
    REQUIRE(GetClientRect(window.handle, &bounds));
    const RenderFrame frame{.scene = {.root = &root}, .damage = {.full = true}, .revision = 1};
    REQUIRE(renderer.Render(window.handle, dpi, frame, bounds) == detail::Win32RenderResult::Presented);
    auto pixels = detail::Win32RendererTestAccess::ReadPixels(renderer);
    REQUIRE(pixels.size() == static_cast<std::size_t>(bounds.right) * bounds.bottom);
    return pixels;
  }
};

std::vector<GradientStop> RedBlueStops() {
  return {{0.0F, Color::Rgb(255, 0, 0)}, {1.0F, Color::Rgb(0, 0, 255)}};
}

void RecordGradients(RenderNode& root, bool reversed) {
  PaintContext paint(root.content, {0.0F, 0.0F, 128.0F, 128.0F});
  const auto stops = RedBlueStops();
  paint.DrawRect({0.0F, 0.0F, 64.0F, 32.0F}, LinearGradient{.start = reversed ? Point{1.0F, 0.0F} : Point{0.0F, 0.0F},
                                                            .end = reversed ? Point{0.0F, 0.0F} : Point{1.0F, 0.0F},
                                                            .stops = stops});
  paint.DrawRect({64.0F, 0.0F, 64.0F, 32.0F},
                 LinearGradient{.start = {1.0F, 0.0F}, .end = {0.0F, 0.0F}, .stops = stops});
  paint.DrawRect({0.0F, 32.0F, 64.0F, 64.0F}, RadialGradient{.center = {0.25F, 0.5F},
                                                             .radius = reversed ? Size{0.25F, 0.5F} : Size{0.5F, 0.25F},
                                                             .stops = stops});
  paint.DrawRect({64.0F, 32.0F, 64.0F, 64.0F}, RadialGradient{.center = {0.75F, 0.5F},
                                                              .radius = {0.25F, 0.5F},
                                                              .stops = stops,
                                                              .transform = {.translate_x = reversed ? -0.25F : 0.0F}});
  paint.Finish();
}

void RecordShadow(RenderNode& root, PathFillRule fill_rule, Color color, Point offset, float blur_radius) {
  Path path = Path::RoundedRect({24.0F, 24.0F, 48.0F, 48.0F}, CornerRadii{4.0F});
  // Identical contour direction distinguishes non-zero filling from an even-odd hole.
  path.MoveTo({36.0F, 36.0F}).LineTo({60.0F, 36.0F}).LineTo({60.0F, 60.0F}).LineTo({36.0F, 60.0F}).Close();
  PaintContext paint(root.content, {0.0F, 0.0F, 128.0F, 128.0F});
  paint.DrawRect({0.0F, 0.0F, 128.0F, 128.0F}, Color::White());
  paint.DrawPathShadow(path, color, offset, blur_radius, fill_rule);
  paint.Finish();
}

} // namespace

TEST_CASE("Win32GradientReusePreservesIndependentSamplingAndDeviceRecreation", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode root;
  RecordGradients(root, false);
  const auto initial = fixture.Draw(root);
  REQUIRE(fixture.Draw(root) == initial);
  const auto red = [](std::uint32_t pixel) { return (pixel >> 16U) & 255U; };
  const auto blue = [](std::uint32_t pixel) { return pixel & 255U; };
  REQUIRE(red(initial[8 * 128 + 8]) > blue(initial[8 * 128 + 8]));
  REQUIRE(blue(initial[8 * 128 + 56]) > red(initial[8 * 128 + 56]));
  REQUIRE(blue(initial[8 * 128 + 72]) > red(initial[8 * 128 + 72]));
  REQUIRE(red(initial[64 * 128 + 16]) > blue(initial[64 * 128 + 16]));
  REQUIRE(red(initial[64 * 128 + 112]) > blue(initial[64 * 128 + 112]));

  RecordGradients(root, true);
  const auto changed = fixture.Draw(root);
  REQUIRE(changed != initial);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == changed);
  fixture.dpi = 144.0F;
  fixture.renderer.DpiChanged(fixture.window.handle, fixture.dpi);
  const auto scaled = fixture.Draw(root);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == scaled);
}

TEST_CASE("Win32PathShadowReusePreservesColorOffsetFillRuleAndDpi", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode root;
  RecordShadow(root, PathFillRule::NonZero, Color::Black(), {}, 12.0F);
  const auto initial = fixture.Draw(root);
  REQUIRE(fixture.Draw(root) == initial);
  REQUIRE(initial[48 * 128 + 48] == 0xFFFFFFFFU);
  REQUIRE(initial[48 * 128 + 22] != 0xFFFFFFFFU);
  REQUIRE(initial[0] == 0xFFFFFFFFU);

  RecordShadow(root, PathFillRule::NonZero, Color::Rgb(255, 0, 0, 0.5F), {12.0F, 8.0F}, 12.0F);
  const auto moved = fixture.Draw(root);
  REQUIRE(moved != initial);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == moved);
  RecordShadow(root, PathFillRule::EvenOdd, Color::Black(), {}, 12.0F);
  const auto with_hole = fixture.Draw(root);
  REQUIRE(with_hole != initial);
  REQUIRE(with_hole[38 * 128 + 48] != 0xFFFFFFFFU);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == with_hole);
  fixture.dpi = 144.0F;
  fixture.renderer.DpiChanged(fixture.window.handle, fixture.dpi);
  const auto scaled = fixture.Draw(root);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == scaled);
}

TEST_CASE("Win32PaintResourceEvictionPreservesTheOriginalScene", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode original;
  RecordGradients(original, false);
  const auto gradients = fixture.Draw(original);
  RenderNode shadow;
  RecordShadow(shadow, PathFillRule::EvenOdd, Color::Black(), {}, 12.0F);
  const auto shadows = fixture.Draw(shadow);
  RenderNode churn;
  PaintContext paint(churn.content, {0.0F, 0.0F, 128.0F, 128.0F});
  for (int index = 0; index < 80; ++index) {
    paint.DrawRect({0.0F, 0.0F, 16.0F, 16.0F},
                   LinearGradient{.stops = {{0.0F, Color::Rgb(index * 3, 0, 0)}, {1.0F, Color::White()}}});
    const auto path = Path::RoundedRect({24.0F, 24.0F, 32.0F, 32.0F}, CornerRadii{index * 0.1F});
    paint.DrawPathShadow(path, Color::Black(), {}, 8.0F);
  }
  paint.Finish();
  fixture.Draw(churn);
  REQUIRE(fixture.Draw(original) == gradients);
  REQUIRE(fixture.Draw(shadow) == shadows);
}

TEST_CASE("Win32OversizedPaintResourcesStillRender", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode root;
  LinearGradient gradient;
  for (int index = 0; index <= 4096; ++index) {
    gradient.stops.push_back({index / 4096.0F, Color::Rgb(255, 0, 0)});
  }
  Path path;
  path.MoveTo({24.0F, 24.0F});
  for (int index = 0; index < 32768; ++index) {
    path.LineTo({72.0F, 24.0F});
  }
  path.LineTo({72.0F, 72.0F}).LineTo({24.0F, 72.0F}).Close();
  PaintContext paint(root.content, {0.0F, 0.0F, 128.0F, 128.0F});
  paint.DrawRect({0.0F, 0.0F, 128.0F, 128.0F}, Color::White());
  paint.DrawRect({0.0F, 0.0F, 16.0F, 16.0F}, gradient);
  paint.DrawPathShadow(path, Color::Black(), {}, 12.0F);
  paint.Finish();
  const auto pixels = fixture.Draw(root);
  REQUIRE(pixels[8 * 128 + 8] == 0xFFFF0000U);
  REQUIRE(pixels[48 * 128 + 22] != 0xFFFFFFFFU);
  REQUIRE(pixels[48 * 128 + 48] == 0xFFFFFFFFU);
  REQUIRE(fixture.Draw(root) == pixels);
}

TEST_CASE("Win32CachedGradientsPreserveAncestorClippingOpacityAndResize", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode child;
  RecordGradients(child, false);
  RenderNode parent;
  parent.children = {&child};
  parent.opacity = 0.6F;
  parent.transform = {.m11 = 0.8F, .m22 = 1.1F, .translate_x = 5.0F, .translate_y = 7.0F};
  parent.child_clips.push_back(PushClipCommand{{8.0F, 12.0F, 100.0F, 80.0F}, 6.0F});
  const auto initial = fixture.Draw(parent);
  REQUIRE(fixture.Draw(parent) == initial);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(parent) == initial);
  parent.children_transform = {.translate_x = 12.0F, .translate_y = -4.0F};
  const auto moved = fixture.Draw(parent);
  REQUIRE(moved != initial);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(parent) == moved);
  REQUIRE(SetWindowPos(fixture.window.handle, nullptr, 0, 0, 160, 96, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
  fixture.renderer.Resize(fixture.window.handle, fixture.dpi);
  const auto resized = fixture.Draw(parent);
  REQUIRE(resized.size() == 160 * 96);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(parent) == resized);
}

TEST_CASE("Win32PathShadowBlurChangesDoNotReuseAnIncompatibleMask", "[paint-resources]") {
  PaintFixture fixture;
  RenderNode root;
  RecordShadow(root, PathFillRule::NonZero, Color::Black(), {}, 12.0F);
  const auto wide = fixture.Draw(root);
  RecordShadow(root, PathFillRule::NonZero, Color::Black(), {}, 6.0F);
  const auto narrow = fixture.Draw(root);
  REQUIRE(narrow != wide);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == narrow);
  RecordShadow(root, PathFillRule::NonZero, Color::Black(), {}, 0.0F);
  const auto solid = fixture.Draw(root);
  REQUIRE(solid[48 * 128 + 48] == 0xFF000000U);
  RecordShadow(root, PathFillRule::NonZero, Color::Transparent(), {}, 12.0F);
  const auto transparent = fixture.Draw(root);
  REQUIRE(transparent[48 * 128 + 22] == 0xFFFFFFFFU);
  REQUIRE(transparent[48 * 128 + 48] == 0xFFFFFFFFU);
}

TEST_CASE("Win32UnboundedTextMeasurementIgnoresParagraphAlignment") {
  const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  REQUIRE(SUCCEEDED(com_result));
  detail::Win32Renderer renderer;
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
  CoUninitialize();
}

TEST_CASE("Win32AutomaticDirectionUsesTheFirstStrongCharacter") {
  REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  struct ComLifetime { ~ComLifetime() { CoUninitialize(); } } com;
  detail::Win32Renderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(20.0F), Color::Black()};
  const AttributedText text("\U0001F642 \u05E9\u05DC\u05D5\u05DD");
  constexpr float width = 240.0F;
  const auto automatic = renderer.CreatePlatformTextLayout(text, style, width, {});
  const auto rtl = renderer.CreatePlatformTextLayout(text, style, width,
      {.shaping = {.direction = TextDirection::RightToLeft}});
  const auto ltr = renderer.CreatePlatformTextLayout(text, style, width,
      {.shaping = {.direction = TextDirection::LeftToRight}});
  const auto rtl_x = rtl->LineMetrics().front().bounds.x;
  CHECK(rtl_x > ltr->LineMetrics().front().bounds.x);
  CHECK(automatic->LineMetrics().front().bounds.x == Catch::Approx(rtl_x));
}

TEST_CASE("Win32RunMeasurementRejectsUnicodeLineBreaks") {
  REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  struct ComLifetime { ~ComLifetime() { CoUninitialize(); } } com;
  detail::Win32Renderer renderer;
  renderer.Initialize();

  const TextStyle style{Font::System(14.0F), Color::Black()};
  for (const auto* text : {"a\u0085b", "a\u2028b", "a\u2029b"}) {
    CHECK_THROWS_AS(renderer.MeasureRun(text, style, {}), std::invalid_argument);
  }
  CHECK(renderer.MeasureRun("\u2026", style, {}).advance > 0.0F);
}

TEST_CASE("Win32AttributedParagraphSharesNativeMeasurementAndSelectionMetrics") {
  const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  REQUIRE(SUCCEEDED(com_result));
  detail::Win32Renderer renderer;
  renderer.Initialize();
  const TextStyle style{Font::System(14.0F), Color::Black()};
  const AttributedText text{
    TextSpan("small "),
    TextSpan("LARGE").Style({.font_size = 36.0F, .font_weight = FontWeight::Bold}),
    TextSpan(" small"),
  };
  const auto metrics = renderer.MeasureText(text, style, 240.0F, {});
  const auto plain = renderer.MeasureText(text.PlainText(), style, 240.0F, {});
  const auto layout = renderer.CreatePlatformTextLayout(text, style, 240.0F, {});
  REQUIRE(metrics.size.height > plain.size.height);
  REQUIRE(layout->Measure().height == metrics.size.height);
  const auto ranges = layout->RangeRects({6, 11});
  REQUIRE_FALSE(ranges.empty());
  REQUIRE(ranges.front().width > 70.0F);
  const auto caret = layout->CaretRect(8, TextAffinity::Downstream);
  REQUIRE(layout->HitTest({caret.x, caret.y + caret.height * 0.5F}).offset == 8);
  const auto wrapped = renderer.MeasureText(text, style, 85.0F, {.wrap = TextWrap::Word});
  REQUIRE(wrapped.line_count > metrics.line_count);
  const auto combining = renderer.CreatePlatformTextLayout(
      AttributedText::FromRanges("a\u0301b", {{{1, 2}, {.foreground = Color::White()}}}), style, 200.0F, {});
  REQUIRE(combining->NextCaretOffset(0) == 2);
  REQUIRE(combining->PreviousCaretOffset(2) == 0);
  const auto styled_combining = renderer.CreatePlatformTextLayout(
      AttributedText::FromRanges("a\u0301b", {{{1, 2}, {.font_size = 24.0F}}}), style, 200.0F, {});
  REQUIRE(styled_combining->NextCaretOffset(0) == 2);
  REQUIRE(styled_combining->PreviousCaretOffset(2) == 0);
  const auto emoji = renderer.CreatePlatformTextLayout(
      AttributedText::FromRanges("\U0001F469\u200D\U0001F4BB!", {{{2, 3}, {.font_size = 24.0F}}}), style, 200.0F, {});
  REQUIRE(emoji->NextCaretOffset(0) == 5);
  REQUIRE(emoji->PreviousCaretOffset(5) == 0);
  const auto bidi = renderer.CreatePlatformTextLayout(AttributedText("abc \u05D0\u05D1\u05D2 xyz"), style, 240.0F, {});
  REQUIRE(bidi->CaretRect(4, TextAffinity::Upstream).x != bidi->CaretRect(4, TextAffinity::Downstream).x);
  REQUIRE(bidi->RangeRects({2, 5}).size() >= 2);
  renderer.Discard();
  CoUninitialize();
}

TEST_CASE("Win32TransparentSurfacePreservesPremultipliedAlphaAndErasesOldSilhouettes", "[transparent-surface]") {
  PaintFixture fixture;
  SetWindowLongPtrW(fixture.window.handle, GWL_EXSTYLE, WS_EX_LAYERED);
  fixture.renderer.SetTransparentSurface(true);
  RenderNode root;
  {
    PaintContext paint(root.content, {0.0F, 0.0F, 128.0F, 128.0F});
    paint.DrawCircle({64.0F, 64.0F}, 24.0F, Color::Rgb(255, 0, 0, 0.5F));
    paint.Finish();
  }
  const auto pixels = fixture.Draw(root);
  REQUIRE(pixels[0] == 0);
  REQUIRE(((pixels[64 * 128 + 64] >> 24U) & 255U) == Catch::Approx(128).margin(1));
  REQUIRE(((pixels[64 * 128 + 64] >> 16U) & 255U) == Catch::Approx(128).margin(1));
  REQUIRE((pixels[64 * 128 + 64] & 65535U) == 0);
  fixture.renderer.ResetDeviceResources();
  REQUIRE(fixture.Draw(root) == pixels);
  {
    PaintContext paint(root.content, {0.0F, 0.0F, 128.0F, 128.0F});
    paint.DrawCircle({16.0F, 16.0F}, 8.0F, Color::White());
    paint.Finish();
  }
  const RenderFrame changed{.scene = {.root = &root}, .damage = {.full = false}, .revision = 2};
  REQUIRE(fixture.renderer.Render(fixture.window.handle, 96.0F, changed, {0, 0, 100, 100}) ==
      detail::Win32RenderResult::Presented);
  const auto moved = detail::Win32RendererTestAccess::ReadPixels(fixture.renderer);
  REQUIRE(moved[64 * 128 + 64] == 0);
  REQUIRE(moved[16 * 128 + 16] == 0xFFFFFFFFU);
  REQUIRE_THROWS_AS(fixture.renderer.EnablePlatformComposition(fixture.window.handle), std::logic_error);
  REQUIRE(SetWindowPos(fixture.window.handle, nullptr, 0, 0, 160, 128, SWP_NOMOVE | SWP_NOZORDER));
  fixture.renderer.Resize(fixture.window.handle, 96.0F);
  REQUIRE(fixture.Draw(root).size() == 160 * 128);
}

TEST_CASE("Win32CustomFontsKeepExactFaceAndLoaderLifetimeAcrossRendererDiscard") {
  REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
  struct ComLifetime { ~ComLifetime() { CoUninitialize(); } } com;
  detail::Win32Renderer renderer;
  renderer.Initialize();
  const auto font = Font::FromFamily(TestFontFamily(), 20.0F);
  const TextStyle regular{font, Color::Black()};
  REQUIRE(renderer.MeasureRun("AA", regular, {}).advance == Catch::Approx(20.0F));
  REQUIRE(renderer.MeasureRun("AA", {font.WithWeight(FontWeight::Bold), Color::Black()}, {}).advance == Catch::Approx(32.0F));
  const auto rich = AttributedText::FromRanges("AA", {{{1, 2}, {.font_weight = FontWeight::Bold}}});
  auto layout = renderer.CreatePlatformTextLayout(rich, regular, 200.0F, {.wrap = TextWrap::NoWrap});
  REQUIRE(layout->CaretRect(2, TextAffinity::Upstream).x == Catch::Approx(26.0F));
  const auto system = Font::System(20.0F);
  const auto mixed = AttributedText::FromRanges("AA", {{{1, 2}, {.font = system}}});
  const auto mixed_layout = renderer.CreatePlatformTextLayout(mixed, regular, 200.0F, {.wrap = TextWrap::NoWrap});
  const float system_advance = renderer.MeasureRun("A", {system, Color::Black()}, {}).advance;
  REQUIRE(mixed_layout->CaretRect(2, TextAffinity::Upstream).x == Catch::Approx(10.0F + system_advance));
  renderer.Discard();
  REQUIRE(layout->Measure().width == Catch::Approx(26.0F));
  REQUIRE(layout->HitTest({20.0F, 10.0F}).offset == 2);
}

namespace {

struct SceneBitmapFixture {
  struct Apartment {
    Apartment() { REQUIRE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))); }
    ~Apartment() { CoUninitialize(); }
  } apartment;

  struct Window {
    HWND handle = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, nullptr, nullptr);
    ~Window() {
      if (handle) DestroyWindow(handle);
    }
  } window;

  detail::Win32Renderer renderer;
  float dpi = 96.0F;

  SceneBitmapFixture() {
    REQUIRE(window.handle != nullptr);
    renderer.Initialize();
  }

  Bitmap Draw(const RenderNode& node) {
    RECT client{};
    REQUIRE(GetClientRect(window.handle, &client));
    const RenderFrame frame{.scene = {&node}, .damage = {.full = true}};
    REQUIRE(renderer.Render(window.handle, dpi, frame, client) == detail::Win32RenderResult::Presented);

    auto bitmap = renderer.ReadScene(dpi / 96.0F);
    REQUIRE(bitmap.HasValue());
    REQUIRE(bitmap.PixelWidth() == static_cast<std::uint32_t>(client.right));
    REQUIRE(bitmap.PixelHeight() == static_cast<std::uint32_t>(client.bottom));
    return bitmap;
  }
};

int RedAt(const Bitmap& bitmap, int x, int y) {
  const auto pixel = static_cast<std::size_t>(y) * bitmap.PixelWidth() + static_cast<std::size_t>(x);
  return std::to_integer<int>(bitmap.Pixels()[pixel * 4]);
}

} // namespace

TEST_CASE("Win32BackdropGaussianBlurEliminatesLargeRadiusAliasingAndPreservesShaderContract", "[paint-resources]") {
  SceneBitmapFixture fixture;
  constexpr int width = 240;
  constexpr int height = 160;
  REQUIRE(SetWindowPos(fixture.window.handle, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));

  for (const float dpi : {96.0F, 192.0F}) {
    CAPTURE(dpi);
    fixture.dpi = dpi;
    fixture.renderer.DpiChanged(fixture.window.handle, dpi);
    const float scale = dpi / 96.0F;
    const float logical_w = static_cast<float>(width) / scale;
    const float logical_h = static_cast<float>(height) / scale;
    const Rect panel{logical_w * 0.2F, logical_h * 0.2F, logical_w * 0.6F, logical_h * 0.6F};

    // High-frequency 1px physical stripes covered by sigma=16pt GaussianBlur.
    RenderNode root;
    {
      PaintContext paint(root.content, {0.0F, 0.0F, logical_w, logical_h});
      paint.DrawRect({0.0F, 0.0F, logical_w, logical_h}, Color::Black());
      for (int x = 0; x < width; x += 2) {
        paint.DrawRect({static_cast<float>(x) / scale, 0.0F, 1.0F / scale, logical_h}, Color::White());
      }
      paint.DrawBackdrop(panel, BackdropFilter::GaussianBlur(16.0F));
      paint.Finish();
    }
    const auto blurred = fixture.Draw(root);
    const int x0 = static_cast<int>((panel.x + panel.width * 0.25F) * scale);
    const int x1 = static_cast<int>((panel.x + panel.width * 0.75F) * scale);
    const int y0 = static_cast<int>((panel.y + panel.height * 0.25F) * scale);
    const int y1 = static_cast<int>((panel.y + panel.height * 0.75F) * scale);

    double sum = 0.0;
    double sum_sq = 0.0;
    double max_grad = 0.0;
    int count = 0;
    for (int y = y0; y < y1; ++y) {
      for (int x = x0; x < x1; ++x) {
        const double v = RedAt(blurred, x, y);
        sum += v;
        sum_sq += v * v;
        ++count;
        if (x + 1 < x1) {
          const double right = RedAt(blurred, x + 1, y);
          max_grad = std::max(max_grad, std::abs(right - v));
        }
      }
    }
    const double mean = sum / count;
    const double stddev = std::sqrt(std::max(0.0, sum_sq / count - mean * mean));
    CHECK(mean == Catch::Approx(127.5).margin(5.0));
    CHECK(stddev <= 2.5);
    CHECK(max_grad <= 2.0);

    // Custom HLSL BackdropShader sampling both sharp and blurred inputs.
    const std::array sources{
        BackdropShader::Source{
            BackdropShader::Language::Hlsl,
            R"(
float4 huxerui_backdrop(HuxerUIBackdropInput data) {
  if (data.position.x < data.size.x * huxerui_parameter(data, 0)) {
    return huxerui_sample_backdrop(data, data.position);
  }
  return huxerui_sample_blurred_backdrop(data, data.position);
}
)",
        },
    };
    const auto shader = BackdropShader::FromSources(sources, 1);
    const auto custom_filter = BackdropFilter::FromShader(shader, std::array{0.5F}, {.blur_sigma = 16.0F});
    RenderNode custom;
    {
      PaintContext paint(custom.content, {0.0F, 0.0F, logical_w, logical_h});
      paint.DrawRect({0.0F, 0.0F, logical_w, logical_h}, Color::Black());
      for (int x = 0; x < width; x += 2) {
        paint.DrawRect({static_cast<float>(x) / scale, 0.0F, 1.0F / scale, logical_h}, Color::White());
      }
      paint.DrawBackdrop(panel, custom_filter);
      paint.Finish();
    }
    const auto custom_pixels = fixture.Draw(custom);
    const int mid_y = (y0 + y1) / 2;
    const int sharp_a = RedAt(custom_pixels, x0, mid_y);
    const int sharp_b = RedAt(custom_pixels, x0 + 1, mid_y);
    CHECK(std::abs(sharp_a - sharp_b) >= 240);
    CHECK(RedAt(custom_pixels, x1 - 4, mid_y) == Catch::Approx(127.5).margin(5.0));

    // Device reset recreates pyramid textures cleanly.
    fixture.renderer.ResetDeviceResources();
    REQUIRE(std::ranges::equal(fixture.Draw(custom).Pixels(), custom_pixels.Pixels()));
  }

  // Tiny 4x4 control with large sigma renders without failure.
  REQUIRE(SetWindowPos(fixture.window.handle, nullptr, 0, 0, 4, 4, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
  fixture.dpi = 96.0F;
  fixture.renderer.Resize(fixture.window.handle, fixture.dpi);
  RenderNode tiny;
  {
    PaintContext paint(tiny.content, {0.0F, 0.0F, 4.0F, 4.0F});
    paint.DrawRect({0.0F, 0.0F, 4.0F, 4.0F}, Color::Rgb(40, 120, 200));
    paint.DrawBackdrop({0.0F, 0.0F, 4.0F, 4.0F}, BackdropFilter::GaussianBlur(32.0F));
    paint.Finish();
  }
  const auto tiny_pixels = fixture.Draw(tiny);
  REQUIRE(tiny_pixels.Pixels().size() == 16 * 4);
  CHECK(RedAt(tiny_pixels, 1, 1) == Catch::Approx(40).margin(2));
}

TEST_CASE("Win32BackdropRespectsNestedClipsAndTransparentGroups", "[paint-resources]") {
  detail::Win32Renderer renderer{detail::Win32Renderer::Offscreen{}};
  constexpr Rect bounds{0, 0, 160, 160};
  RenderNode root, group;
  root.children = {&group};
  root.child_clips = {PushClipCommand{{16, 16, 128, 128}, 60}};
  PaintContext background(root.content, bounds);
  for (int x = 0; x < 160; ++x) {
    const int gray = x % 2 ? 0 : 255;
    background.DrawRect({static_cast<float>(x), 0, 1, 160}, Color::Rgb(gray, gray, gray, 0.5F));
  }
  background.Finish();

  group.offset = {8, 8};
  PaintContext paint(group.content, bounds);
  // The white square is entirely outside the rounded corner, but inside the blur's sampling footprint.
  paint.DrawRect({8, 8, 16, 16}, Color::White());
  paint.DrawRect({64, 40, 36, 64}, Color::Rgb(0, 0, 0, 0.5F));
  paint.PushClip({0, 0, 144, 100});
  paint.PushPathClip(Path::RoundedRect({0, 0, 104, 144}, {12}));
  paint.PushTransform({.translate_x = -8, .translate_y = -8});
  paint.DrawBackdrop(bounds, BackdropFilter::GaussianBlur(8.0F));
  paint.PopTransform();
  paint.PopClip();
  paint.PopClip();
  paint.Finish();

  RenderFrame frame{.scene = {&root}, .damage = {.full = true}};
  for (const float opacity : {1.0F, 0.999F, 0.5F}) {
    CAPTURE(opacity);
    group.opacity = opacity;
    ++frame.revision;
    const auto image = renderer.Rasterize(frame, bounds, 1.0F);
    REQUIRE(image.HasValue());
    const auto alpha = [&](int x, int y) {
      return std::to_integer<int>(image.Pixels()[(y * 160 + x) * 4 + 3]);
    };
    const auto contrast = [&](int x, int y) { return RedAt(image, x, y) - RedAt(image, x + 1, y); };
    CHECK(contrast(40, 60) == Catch::Approx(255 * (1 - opacity)).margin(5));
    CHECK(contrast(18, 18) == 255);
    CHECK(contrast(108, 32) == Catch::Approx(255 * (1 - opacity)).margin(5));
    CHECK(contrast(114, 32) == 255);
    CHECK(contrast(56, 104) == Catch::Approx(255 * (1 - opacity)).margin(5));
    CHECK(contrast(56, 110) == 255);
    CHECK(alpha(34, 34) == Catch::Approx(128).margin(2));
    CHECK(alpha(40, 60) == Catch::Approx(128).margin(2));
    CHECK(alpha(90, 80) == Catch::Approx(128 + 64 * opacity).margin(3));
  }
}

} // namespace huxerui::test
