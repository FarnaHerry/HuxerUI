#include "linux_internal.h"

#include <gtk/gtk.h>
#include <catch2/catch_amalgamated.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

#include <huxerui/huxerui.h>
#include <huxerui/linux/window.h>

namespace huxerui::test {
namespace {

struct SurfaceScenario {
  UiWindow* window = nullptr;
  std::optional<ApplicationHandle> application;
  std::exception_ptr failure;
  bool completed = false;
  int stage = 0;
  int settle = 0;
  std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

  static void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  }

  static std::uint32_t Pixel(GtkWidget* canvas, int x, int y) {
    GdkPaintable* paintable = gtk_widget_paintable_new(canvas);
    GtkSnapshot* snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, GDK_SNAPSHOT(snapshot),
        gtk_widget_get_width(canvas), gtk_widget_get_height(canvas));
    g_object_unref(paintable);
    GskRenderNode* node = gtk_snapshot_free_to_node(snapshot);
    Check(node != nullptr, "native canvas did not produce a snapshot");
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 160);
    cairo_t* context = cairo_create(surface);
    gsk_render_node_draw(node, context);
    cairo_destroy(context);
    gsk_render_node_unref(node);
    cairo_surface_flush(surface);
    const auto* row = cairo_image_surface_get_data(surface) + y * cairo_image_surface_get_stride(surface);
    const std::uint32_t pixel = reinterpret_cast<const std::uint32_t*>(row)[x];
    cairo_surface_destroy(surface);
    return pixel;
  }

  bool Advance() {
    Check(std::chrono::steady_clock::now() < deadline, "native canvas surface test timed out");
    if (!window || !application) return false;
    const auto geometry = linux::NativeGeometry(*window);
    if (!geometry.surface) return false;
    GtkNative* native = gtk_native_get_for_surface(geometry.surface);
    GtkWidget* canvas = gtk_window_get_child(GTK_WINDOW(native));
    if (!canvas || !gtk_widget_get_mapped(canvas) || ++settle < 5) return false;
    settle = 0;
    Check(geometry.scale > 0.0, "native surface did not report its scale");
    if (stage == 0) {
      Check((Pixel(canvas, 30, 30) >> 24U) == 255, "initial canvas was not opaque");
      Check(linux::SetWindowAperture(*window, Rect{20, 20, 40, 40}), "aperture request was rejected");
      Check(linux::SetWindowMarker(*window, Rect{80, 20, 30, 10}), "locator request was rejected");
      bool rejected = false;
      try {
        linux::SetWindowAperture(*window, Rect{0, 0, std::numeric_limits<float>::infinity(), 10});
      } catch (const std::invalid_argument&) {
        rejected = true;
      }
      Check(rejected, "nonfinite aperture dimensions were accepted");
    } else if (stage == 1) {
      Check(gtk_widget_has_css_class(GTK_WIDGET(native), "huxerui-transparent-window"),
            "window background stayed opaque");
      Check((Pixel(canvas, 30, 30) >> 24U) == 0, "aperture did not omit the selected canvas pixels");
      Check((Pixel(canvas, 5, 5) >> 24U) == 255, "aperture removed pixels outside its rectangle");
      Check(Pixel(canvas, 85, 25) == 0xFF01A0FDU, "locator did not use the documented opaque color");
      Check(linux::SetWindowAperture(*window, {}), "aperture restoration was rejected");
      Check(linux::SetWindowMarker(*window, {}), "locator removal was rejected");
    } else {
      Check(!gtk_widget_has_css_class(GTK_WIDGET(native), "huxerui-transparent-window"),
            "original background was not restored");
      Check((Pixel(canvas, 30, 30) >> 24U) == 255, "canvas did not repaint after aperture removal");
      Check(Pixel(canvas, 85, 25) == 0xFFCC3311U, "locator pixels survived removal");
      return true;
    }
    ++stage;
    return false;
  }
};

SurfaceScenario* surface_scenario = nullptr;

View SurfaceProbeContent() {
  Lifecycle([] {
    surface_scenario->window = OpenPlatformModule<UiWindow*>("test/native-surface");
    surface_scenario->application = UseApplication();
    return [] {};
  });
  return Canvas([](PaintContext& paint, Size size) {
    paint.DrawRect({0, 0, size.width, size.height}, Color::Rgb(204, 51, 17));
  });
}

} // namespace

TEST_CASE("LinuxNativeCanvasApertureAndLocatorRestoreDrawing", "[.][linux-native][window-surface]") {
  SurfaceScenario scenario;
  surface_scenario = &scenario;
  const guint timer = g_timeout_add(20, [](gpointer data) -> gboolean {
    auto& state = *static_cast<SurfaceScenario*>(data);
    try {
      if (!state.Advance()) return G_SOURCE_CONTINUE;
      state.completed = true;
    } catch (...) {
      state.failure = std::current_exception();
    }
    if (state.application) state.application->Quit();
    return G_SOURCE_REMOVE;
  }, &scenario);
  const Application application{
      SurfaceProbeContent,
      {
          .window = {.title = "HuxerUI canvas surface probe", .initial_size = {200, 160}},
          .show_debug_overlay = false,
          .application_hooks = {[](ApplicationContext& context) {
            context.RegisterPlatformModule<UiWindow*>("test/native-surface", [](UiWindow& window) { return &window; });
          }},
      },
  };
  try {
    static_cast<void>(detail::RunPlatformApplication(application));
  } catch (...) {
    if (!scenario.failure) scenario.failure = std::current_exception();
  }
  if (g_main_context_find_source_by_id(nullptr, timer)) g_source_remove(timer);
  surface_scenario = nullptr;
  if (scenario.failure) std::rethrow_exception(scenario.failure);
  REQUIRE(scenario.completed);
}

namespace {

struct EmptyDamageScenario {
  UiWindow* window = nullptr;
  std::optional<ApplicationHandle> application;
  GdkPaintable* paintable = nullptr;
  gulong invalidate_handler = 0;
  std::exception_ptr failure;
  bool completed = false;
  int stage = 0;
  int settle = 0;
  int idle_ticks = 0;
  int queue_draw_count = 0;
  int baseline_draws = 0;
  bool request_repaint = false;
  bool repainted_blue = false;
  std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

  struct FrameProbeSpec {
    EmptyDamageScenario* scenario = nullptr;

    struct Extension final : NodeExtension {
      Extension(ViewNode&, const FrameProbeSpec& spec) : scenario_(spec.scenario) {}

      void Update(ViewNode&, const FrameProbeSpec& spec) {
        scenario_ = spec.scenario;
      }

      FrameResult OnFrame(ViewNode&, const FrameInfo&) override {
        if (scenario_ == nullptr) {
          return {};
        }
        if (scenario_->request_repaint) {
          scenario_->request_repaint = false;
          scenario_->repainted_blue = true;
          InvalidatePaint(PaintInvalidation::Foreground);
          return {};
        }
        ++scenario_->idle_ticks;
        return {.wake_after = 0.016};
      }

      void PaintAboveContent(const ViewNode& node, PaintContext& paint) const override {
        if (scenario_ != nullptr && scenario_->repainted_blue) {
          const Rect bounds = node.Bounds();
          paint.DrawRect({0.0F, 0.0F, bounds.width, bounds.height}, Color::Rgb(20, 90, 220));
        }
      }

      EmptyDamageScenario* scenario_ = nullptr;
    };

    bool operator==(const FrameProbeSpec&) const = default;
  };

  ~EmptyDamageScenario() {
    DetachObserver();
  }

  void DetachObserver() noexcept {
    if (paintable != nullptr) {
      if (invalidate_handler != 0) {
        g_signal_handler_disconnect(paintable, invalidate_handler);
        invalidate_handler = 0;
      }
      g_object_unref(paintable);
      paintable = nullptr;
    }
  }

  static void OnCanvasInvalidated(GdkPaintable*, gpointer data) {
    ++static_cast<EmptyDamageScenario*>(data)->queue_draw_count;
  }

  bool Advance() {
    SurfaceScenario::Check(std::chrono::steady_clock::now() < deadline, "native empty-damage probe timed out");
    if (!window || !application) return false;
    const auto geometry = linux::NativeGeometry(*window);
    if (!geometry.surface) return false;
    GtkNative* native = gtk_native_get_for_surface(geometry.surface);
    GtkWidget* canvas = gtk_window_get_child(GTK_WINDOW(native));
    if (!canvas || !gtk_widget_get_mapped(canvas)) return false;
    if (stage == 0) {
      if (++settle < 5) return false;
      paintable = gtk_widget_paintable_new(canvas);
      invalidate_handler =
          g_signal_connect(paintable, "invalidate-contents", G_CALLBACK(&OnCanvasInvalidated), this);
      baseline_draws = queue_draw_count;
      idle_ticks = 0;
      stage = 1;
      return false;
    }
    if (stage == 1) {
      if (idle_ticks < 8) return false;
      SurfaceScenario::Check(queue_draw_count == baseline_draws,
                             "empty DamageRegion triggered redundant gtk_widget_queue_draw()");
      request_repaint = true;
      stage = 2;
      settle = 0;
      return false;
    }
    if (!repainted_blue || ++settle < 4) return false;
    SurfaceScenario::Check(queue_draw_count > baseline_draws,
                           "InvalidatePaint() did not trigger gtk_widget_queue_draw()");
    SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 30, 30) == 0xFF145ADCU,
                           "canvas did not repaint after InvalidatePaint()");
    DetachObserver();
    return true;
  }
};

EmptyDamageScenario* empty_damage_scenario = nullptr;

View EmptyDamageProbeContent() {
  Lifecycle([] {
    empty_damage_scenario->window = OpenPlatformModule<UiWindow*>("test/native-empty-damage");
    empty_damage_scenario->application = UseApplication();
    return [] {};
  });
  return Canvas([](PaintContext& paint, Size size) {
           paint.DrawRect({0, 0, size.width, size.height}, Color::Rgb(204, 51, 17));
         })
      .With(EmptyDamageScenario::FrameProbeSpec{empty_damage_scenario});
}

} // namespace

TEST_CASE("LinuxNativeEmptyDamageSkipsRedundantQueueDraw", "[.][linux-native][window-surface]") {
  EmptyDamageScenario scenario;
  empty_damage_scenario = &scenario;
  const guint timer = g_timeout_add(
      20,
      [](gpointer data) -> gboolean {
        auto& state = *static_cast<EmptyDamageScenario*>(data);
        try {
          if (!state.Advance()) return G_SOURCE_CONTINUE;
          state.completed = true;
        } catch (...) {
          state.failure = std::current_exception();
        }
        state.DetachObserver();
        if (state.application) state.application->Quit();
        return G_SOURCE_REMOVE;
      },
      &scenario
  );
  const Application application{
      EmptyDamageProbeContent,
      {
          .window = {.title = "HuxerUI empty-damage probe", .initial_size = {200, 160}},
          .show_debug_overlay = false,
          .application_hooks = {[](ApplicationContext& context) {
            context.RegisterPlatformModule<UiWindow*>("test/native-empty-damage", [](UiWindow& window) { return &window; });
          }},
      },
  };
  try {
    static_cast<void>(detail::RunPlatformApplication(application));
  } catch (...) {
    if (!scenario.failure) scenario.failure = std::current_exception();
  }
  scenario.DetachObserver();
  if (g_main_context_find_source_by_id(nullptr, timer)) g_source_remove(timer);
  empty_damage_scenario = nullptr;
  if (scenario.failure) std::rethrow_exception(scenario.failure);
  REQUIRE(scenario.completed);
}

namespace {

void VerifyNoFractionalY2DTranslate(GskRenderNode* node) {
  if (node == nullptr) return;
  switch (gsk_render_node_get_node_type(node)) {
  case GSK_TRANSFORM_NODE: {
    GskTransform* transform = gsk_transform_node_get_transform(node);
    if (gsk_transform_get_category(transform) == GSK_TRANSFORM_CATEGORY_2D_TRANSLATE) {
      float dx = 0.0F;
      float dy = 0.0F;
      gsk_transform_to_translate(transform, &dx, &dy);
      SurfaceScenario::Check(dy == std::floor(dy), "live canvas emitted fractional-Y 2D_TRANSLATE GskTransformNode");
    }
    VerifyNoFractionalY2DTranslate(gsk_transform_node_get_child(node));
    break;
  }
  case GSK_CONTAINER_NODE: {
    const guint count = gsk_container_node_get_n_children(node);
    for (guint i = 0; i < count; ++i) VerifyNoFractionalY2DTranslate(gsk_container_node_get_child(node, i));
    break;
  }
  case GSK_CLIP_NODE:
    VerifyNoFractionalY2DTranslate(gsk_clip_node_get_child(node));
    break;
  case GSK_ROUNDED_CLIP_NODE:
    VerifyNoFractionalY2DTranslate(gsk_rounded_clip_node_get_child(node));
    break;
  case GSK_OPACITY_NODE:
    VerifyNoFractionalY2DTranslate(gsk_opacity_node_get_child(node));
    break;
  case GSK_FILL_NODE:
    VerifyNoFractionalY2DTranslate(gsk_fill_node_get_child(node));
    break;
  case GSK_STROKE_NODE:
    VerifyNoFractionalY2DTranslate(gsk_stroke_node_get_child(node));
    break;
  case GSK_BLUR_NODE:
    VerifyNoFractionalY2DTranslate(gsk_blur_node_get_child(node));
    break;
  case GSK_SHADOW_NODE:
    VerifyNoFractionalY2DTranslate(gsk_shadow_node_get_child(node));
    break;
  case GSK_REPEAT_NODE:
    VerifyNoFractionalY2DTranslate(gsk_repeat_node_get_child(node));
    break;
  case GSK_BLEND_NODE:
    VerifyNoFractionalY2DTranslate(gsk_blend_node_get_bottom_child(node));
    VerifyNoFractionalY2DTranslate(gsk_blend_node_get_top_child(node));
    break;
  case GSK_CROSS_FADE_NODE:
    VerifyNoFractionalY2DTranslate(gsk_cross_fade_node_get_start_child(node));
    VerifyNoFractionalY2DTranslate(gsk_cross_fade_node_get_end_child(node));
    break;
  case GSK_MASK_NODE:
    VerifyNoFractionalY2DTranslate(gsk_mask_node_get_source(node));
    VerifyNoFractionalY2DTranslate(gsk_mask_node_get_mask(node));
    break;
  case GSK_DEBUG_NODE:
    VerifyNoFractionalY2DTranslate(gsk_debug_node_get_child(node));
    break;
  case GSK_SUBSURFACE_NODE:
    VerifyNoFractionalY2DTranslate(gsk_subsurface_node_get_child(node));
    break;
  default:
    break;
  }
}

struct FractionalYDiffScenario {
  UiWindow* window = nullptr;
  std::optional<ApplicationHandle> application;
  std::exception_ptr failure;
  bool completed = false;
  int stage = 0;
  int settle = 0;
  bool move_right = false;
  bool moved_right = false;
  std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

  struct IndicatorSpec {
    FractionalYDiffScenario* scenario = nullptr;

    struct Extension final : NodeExtension {
      Extension(ViewNode&, const IndicatorSpec& spec) : scenario_(spec.scenario) {}
      void Update(ViewNode&, const IndicatorSpec& spec) { scenario_ = spec.scenario; }

      FrameResult OnFrame(ViewNode&, const FrameInfo&) override {
        if (scenario_ != nullptr && scenario_->move_right && !scenario_->moved_right) {
          scenario_->moved_right = true;
          InvalidatePaint(PaintInvalidation::Foreground);
          return {};
        }
        return {.wake_after = 0.016};
      }

      void PaintAboveContent(const ViewNode&, PaintContext& paint) const override {
        const bool moved = scenario_ != nullptr && scenario_->moved_right;
        const float x = moved ? 100.0F : 20.0F;
        paint.DrawRect({x, 30.0F, 60.0F, 2.0F}, Color::Rgb(56, 189, 248));
        if (!moved) {
          paint.DrawBorder({20.0F, 50.0F, 60.0F, 20.0F}, Color::Rgb(56, 189, 248), StrokeStyle{.width = 1.0F});
        }
        paint.DrawText(
            {20.0F, 76.0F, 120.0F, 21.0F},
            moved ? "111.11" : "888.88",
            TextStyle{Font::System(12.0F), Color::White()},
            TextLayoutOptions{.vertical_align = TextVerticalAlign::Center}
        );
      }

      FractionalYDiffScenario* scenario_ = nullptr;
    };

    bool operator==(const IndicatorSpec&) const = default;
  };

  bool Advance() {
    SurfaceScenario::Check(std::chrono::steady_clock::now() < deadline, "native fractional-Y diff probe timed out");
    if (!window || !application) return false;
    const auto geometry = linux::NativeGeometry(*window);
    if (!geometry.surface) return false;
    GtkNative* native = gtk_native_get_for_surface(geometry.surface);
    GtkWidget* canvas = gtk_window_get_child(GTK_WINDOW(native));
    if (!canvas || !gtk_widget_get_mapped(canvas)) return false;

    const auto check_snapshot = [&](GtkWidget* widget) {
      GdkPaintable* paintable = gtk_widget_paintable_new(widget);
      GtkSnapshot* snap = gtk_snapshot_new();
      gdk_paintable_snapshot(paintable, GDK_SNAPSHOT(snap), gtk_widget_get_width(widget),
                             gtk_widget_get_height(widget));
      g_object_unref(paintable);
      GskRenderNode* node = gtk_snapshot_free_to_node(snap);
      SurfaceScenario::Check(node != nullptr, "native fractional-Y canvas produced null snapshot");
      VerifyNoFractionalY2DTranslate(node);
      gsk_render_node_unref(node);
    };

    if (stage == 0) {
      if (++settle < 5) return false;
      check_snapshot(canvas);
      // Indicator covers canvas y = [78.5, 80.5] (rows 78, 79, 80) at x = [20, 80],
      // and hover border bottom edge covers canvas y = [117.5, 118.5] (rows 117, 118).
      const std::uint32_t bg = SurfaceScenario::Pixel(canvas, 50, 77);
      SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 78) != bg, "initial bar top row missing");
      SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 79) != bg, "initial bar middle row missing");
      SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 80) != bg, "initial bar bottom row missing");
      SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 118) != bg, "initial hover border bottom row missing");
      move_right = true;
      stage = 1;
      settle = 0;
      return false;
    }
    if (!moved_right || ++settle < 5) return false;
    check_snapshot(canvas);
    const std::uint32_t bg = SurfaceScenario::Pixel(canvas, 50, 77);
    SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 80) == bg, "stale 1px ghost remained on old bottom row");
    SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 50, 118) == bg,
                           "stale 1px ghost remained on hover border bottom row");
    SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 130, 78) != bg, "moved bar top row missing");
    SurfaceScenario::Check(SurfaceScenario::Pixel(canvas, 130, 80) != bg, "moved bar bottom row missing");
    return true;
  }
};

FractionalYDiffScenario* fractional_y_scenario = nullptr;

View FractionalYDiffProbeContent() {
  Lifecycle([] {
    fractional_y_scenario->window = OpenPlatformModule<UiWindow*>("test/native-fractional-y-diff");
    fractional_y_scenario->application = UseApplication();
    return [] {};
  });
  return Column {
    Stack {}.With(Frame{.width = 200.0F, .height = 48.5F}, Background(Color::Rgb(15, 23, 42))),
    Stack {
      Canvas([](PaintContext& paint, Size size) {
        paint.DrawRect({0.0F, 0.0F, size.width, size.height}, Color::Rgb(24, 30, 44));
      }).With(Frame{.width = 200.0F, .height = 111.5F}),
      Stack {}
          .With(Frame{.width = 200.0F, .height = 111.5F})
          .With(FractionalYDiffScenario::IndicatorSpec{fractional_y_scenario}),
    }.With(Frame{.width = 200.0F, .height = 111.5F}),
  }.With(Spacing(0.0F), Frame{.width = 200.0F, .height = 160.0F});
}

} // namespace

TEST_CASE("LinuxNativeFractionalYIndicatorUpdatesWithoutDiffTruncation", "[.][linux-native][window-surface]") {
  FractionalYDiffScenario scenario;
  fractional_y_scenario = &scenario;
  const guint timer = g_timeout_add(
      20,
      [](gpointer data) -> gboolean {
        auto& state = *static_cast<FractionalYDiffScenario*>(data);
        try {
          if (!state.Advance()) return G_SOURCE_CONTINUE;
          state.completed = true;
        } catch (...) {
          state.failure = std::current_exception();
        }
        if (state.application) state.application->Quit();
        return G_SOURCE_REMOVE;
      },
      &scenario
  );
  const Application application{
      FractionalYDiffProbeContent,
      {
          .window = {.title = "HuxerUI fractional-Y diff probe", .initial_size = {200, 160}},
          .show_debug_overlay = false,
          .application_hooks = {[](ApplicationContext& context) {
            context.RegisterPlatformModule<UiWindow*>("test/native-fractional-y-diff",
                                                      [](UiWindow& window) { return &window; });
          }},
      },
  };
  try {
    static_cast<void>(detail::RunPlatformApplication(application));
  } catch (...) {
    if (!scenario.failure) scenario.failure = std::current_exception();
  }
  if (g_main_context_find_source_by_id(nullptr, timer)) g_source_remove(timer);
  fractional_y_scenario = nullptr;
  if (scenario.failure) std::rethrow_exception(scenario.failure);
  REQUIRE(scenario.completed);
}

} // namespace huxerui::test
