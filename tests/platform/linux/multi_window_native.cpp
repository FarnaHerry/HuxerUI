#include "linux_internal.h"

#include <gtk/gtk.h>
#include <catch2/catch_amalgamated.hpp>

#include <chrono>
#include <cstdint>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <huxerui/huxerui.h>

namespace huxerui::test {
namespace {

struct SharedCounter {
  State<int> value{0};
};

struct WindowRecord {
  WindowIdentity identity;
  std::optional<WindowHandle> handle;
  std::optional<State<int>> local;
  int compositions = 0;
  int unmounts = 0;
  int shared_value = 0;
};

struct NativeWatch {
  GWeakRef window;
  GWeakRef canvas;

  explicit NativeWatch(GtkWindow* native) {
    g_weak_ref_init(&window, native);
    g_weak_ref_init(&canvas, gtk_window_get_child(native));
  }
  ~NativeWatch() {
    g_weak_ref_clear(&window);
    g_weak_ref_clear(&canvas);
  }
  bool Released() {
    GObject* native = static_cast<GObject*>(g_weak_ref_get(&window));
    GObject* child = static_cast<GObject*>(g_weak_ref_get(&canvas));
    const bool released = native == nullptr && child == nullptr;
    if (native) g_object_unref(native);
    if (child) g_object_unref(child);
    return released;
  }
};

struct NativeScenario {
  std::map<std::uint32_t, WindowRecord> records;
  std::optional<ApplicationHandle> application;
  std::shared_ptr<SharedCounter> shared;
  std::vector<std::unique_ptr<NativeWatch>> watches;
  std::function<bool()> advance;
  std::exception_ptr failure;
  std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
  bool block_extra_close = true;
  int close_requests = 0;
  bool completed = false;
  bool native_primary_close = false;
  bool destroy_primary = false;

  void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
  }

  void Watch(const std::string& title) {
    GListModel* windows = gtk_window_get_toplevels();
    for (guint index = 0; index < g_list_model_get_n_items(windows); ++index) {
      auto* window = GTK_WINDOW(g_list_model_get_item(windows, index));
      const bool match = title == gtk_window_get_title(window);
      if (match) watches.push_back(std::make_unique<NativeWatch>(window));
      g_object_unref(window);
      if (match) return;
    }
    throw std::runtime_error("Native test window was not found");
  }
};

NativeScenario* current_scenario = nullptr;

View NativeMultiWindowRoot() {
  auto& scenario = *current_scenario;
  const auto identity = UseEnvironment<WindowIdentity>();
  if (identity.key == "throw") throw std::runtime_error("HuxerUI native test composition failure");
  auto& record = scenario.records[identity.ordinal];
  record.identity = identity;
  record.handle = UseWindow();
  record.local = UseState(0);
  record.shared_value = UseService<SharedCounter>()->value.Get();
  ++record.compositions;
  scenario.application = UseApplication();
  Lifecycle([&record] { return [&record] { ++record.unmounts; }; });
  if (identity.ordinal == 1) {
    record.handle->OnCloseRequest([&scenario] {
      ++scenario.close_requests;
      return scenario.block_extra_close;
    });
  }
  return Text::Format("{}: {} / {}", identity.key, record.local->Get(), record.shared_value);
}

void RunScenario(NativeScenario& scenario, const std::string& expected_failure = {}) {
  current_scenario = &scenario;
  const guint timer = g_timeout_add(10, [](gpointer data) -> gboolean {
    auto& scenario = *static_cast<NativeScenario*>(data);
    try {
      scenario.Check(std::chrono::steady_clock::now() < scenario.deadline, "Native multi-window test timed out");
      if (!scenario.advance()) return G_SOURCE_CONTINUE;
      scenario.completed = true;
    } catch (...) {
      scenario.failure = std::current_exception();
    }
    if (scenario.completed && scenario.native_primary_close) {
      auto* native = GTK_WINDOW(g_weak_ref_get(&scenario.watches.front()->window));
      if (scenario.destroy_primary) {
        gtk_window_destroy(native);
      } else {
        gtk_window_close(native);
      }
      g_object_unref(native);
    } else if (scenario.records.contains(0)) {
      scenario.records.at(0).handle->Close();
    }
    return G_SOURCE_CONTINUE;
  }, &scenario);
  std::exception_ptr runner_failure;
  try {
    const Application application{
        NativeMultiWindowRoot,
        {
            .window = {.title = "HuxerUI native primary", .key = "primary", .initial_size = {320.0F, 240.0F}},
            .extra_windows = {{
                .title = "HuxerUI native extra", .key = "extra", .initial_size = {200.0F, 160.0F},
                .minimum_size = Size{360.0F, 220.0F}, .chrome_mode = WindowChromeMode::Custom,
            }},
            .show_debug_overlay = false,
            .application_hooks = {[&scenario](ApplicationContext& context) {
              scenario.shared = std::make_shared<SharedCounter>();
              context.Provide(scenario.shared);
            }},
        },
    };
    scenario.Check(detail::RunPlatformApplication(application) == 0, "Native application returned a failure code");
  } catch (...) {
    runner_failure = std::current_exception();
  }
  g_source_remove(timer);
  current_scenario = nullptr;
  if (scenario.failure) std::rethrow_exception(scenario.failure);
  if (expected_failure.empty()) {
    if (runner_failure) std::rethrow_exception(runner_failure);
    REQUIRE(scenario.completed);
  } else {
    REQUIRE(runner_failure != nullptr);
    REQUIRE_THROWS_WITH(std::rethrow_exception(runner_failure), expected_failure);
  }
  for (const auto& [ordinal, record] : scenario.records) {
    INFO(ordinal);
    REQUIRE(record.unmounts == 1);
    record.handle->Show();
    record.handle->Close();
  }
  for (const auto& watch : scenario.watches) REQUIRE(watch->Released());
}

} // namespace

TEST_CASE("LinuxNativeWindowsIsolateStateAndReleaseClosedAttachments", "[.][linux-native]") {
  if (!gtk_is_initialized() || !gdk_display_get_default()) SKIP("No GTK display available");
  NativeScenario scenario;
  SECTION("The initial handle requests application shutdown") {}
  SECTION("Native initial-window close requests application shutdown") { scenario.native_primary_close = true; }
  SECTION("Native initial-window destruction requests application shutdown") {
    scenario.native_primary_close = true;
    scenario.destroy_primary = true;
  }
  int phase = 0;
  int primary_compositions = 0;
  int extra_compositions = 0;
  std::uint32_t cycle_ordinal = 2;
  scenario.advance = [&] {
    auto& records = scenario.records;
    if (!records.contains(0) || !records.contains(1)) return false;
    auto& primary = records.at(0);
    auto& extra = records.at(1);
    switch (phase) {
    case 0: {
      scenario.Check(primary.identity.key == "primary" && extra.identity.key == "extra", "Window keys mismatch");
      scenario.Watch("HuxerUI native primary");
      scenario.Watch("HuxerUI native extra");
      auto* native = GTK_WINDOW(g_weak_ref_get(&scenario.watches.back()->window));
      int width = 0;
      int height = 0;
      gtk_window_get_default_size(native, &width, &height);
      const bool valid_options = width >= 360 && height >= 220 && !gtk_window_get_decorated(native);
      g_object_unref(native);
      scenario.Check(valid_options, "Extra window did not apply its own size or chrome");
      primary_compositions = primary.compositions;
      extra_compositions = extra.compositions;
      *primary.local = 1;
      ++phase;
      return false;
    }
    case 1:
      if (primary.compositions == primary_compositions) return false;
      scenario.Check(extra.compositions == extra_compositions, "Local state recomposed another window");
      scenario.shared->value = 1;
      ++phase;
      return false;
    case 2:
      if (primary.shared_value != 1 || extra.shared_value != 1) return false;
      extra.handle->Close();
      scenario.Check(scenario.close_requests == 1 && extra.unmounts == 0, "Close interception failed");
      scenario.block_extra_close = false;
      {
        auto* native = GTK_WINDOW(g_weak_ref_get(&scenario.watches.back()->window));
        gtk_window_close(native);
        g_object_unref(native);
      }
      ++phase;
      return false;
    case 3:
      if (!scenario.watches.back()->Released() || extra.unmounts != 1) return false;
      extra.handle->Activate();
      extra.handle->Close();
      scenario.Check(primary.unmounts == 0, "Closing an extra window retired the primary");
      {
        const guint baseline = g_list_model_get_n_items(gtk_window_get_toplevels());
        bool rejected = false;
        try {
          static_cast<void>(scenario.application->OpenWindow({.title = "Invalid", .title_bar_height = -1.0F}));
        } catch (const std::invalid_argument&) {
          rejected = true;
        }
        scenario.Check(rejected, "Invalid window options were accepted");
        scenario.Check(g_list_model_get_n_items(gtk_window_get_toplevels()) == baseline,
                       "Failed window creation retained a GTK toplevel");
        // Failed creation consumes an ordinal; successful windows must not depend on contiguous identities.
        ++cycle_ordinal;
      }
      ++phase;
      return false;
    case 4:
      static_cast<void>(scenario.application->OpenWindow({.title = "HuxerUI native cycle", .key = "cycle"}));
      ++phase;
      return false;
    case 5:
      if (!records.contains(cycle_ordinal)) return false;
      scenario.Watch("HuxerUI native cycle");
      scenario.Check(records.at(cycle_ordinal).local->Get() == 0, "New window reused retired state");
      if (cycle_ordinal == 6) primary.handle->Hide();
      if (cycle_ordinal % 2 == 0) {
        records.at(cycle_ordinal).handle->Close();
      } else {
        auto* native = GTK_WINDOW(g_weak_ref_get(&scenario.watches.back()->window));
        gtk_window_destroy(native);
        g_object_unref(native);
      }
      ++phase;
      return false;
    case 6:
      if (!scenario.watches.back()->Released() || records.at(cycle_ordinal).unmounts != 1) return false;
      scenario.Check(primary.unmounts == 0, "Runtime close stopped the application");
      if (++cycle_ordinal <= 6) {
        phase = 4;
      } else {
        primary.handle->Show();
        static_cast<void>(scenario.application->OpenWindow({.title = "HuxerUI native survivor", .key = "survivor"}));
        ++phase;
      }
      return false;
    default:
      if (!records.contains(cycle_ordinal)) return false;
      scenario.Watch("HuxerUI native survivor");
      return true;
    }
  };
  REQUIRE_NOTHROW(RunScenario(scenario));
}

TEST_CASE("LinuxNativeWindowFrameFailuresPropagateFromTheSharedLoop", "[.][linux-native]") {
  if (!gtk_is_initialized() || !gdk_display_get_default()) SKIP("No GTK display available");
  NativeScenario scenario;
  bool opened = false;
  scenario.advance = [&] {
    if (!opened && scenario.application && scenario.records.contains(1)) {
      opened = true;
      scenario.Watch("HuxerUI native primary");
      scenario.Watch("HuxerUI native extra");
      static_cast<void>(scenario.application->OpenWindow({.title = "HuxerUI native failure", .key = "throw"}));
      scenario.Watch("HuxerUI native failure");
    }
    return false;
  };
  REQUIRE_NOTHROW(RunScenario(scenario, "HuxerUI native test composition failure"));
}

} // namespace huxerui::test
