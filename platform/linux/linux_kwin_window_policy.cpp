#include "linux_internal.h"
#include "linux_kwin_window_policy.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif

#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace huxerui::detail {
namespace {

constexpr const char* scripting_interface = "org.kde.kwin.Scripting";
constexpr const char* policy_interface = "org.huxerui.KWinWindowPolicy1";
constexpr int call_timeout_ms = 2000;

// UTF-16 escapes keep captions, including separators and quotes, out of executable script syntax.
std::string ScriptString(const std::string& value) {
  glong length = 0;
  gunichar2* utf16 = g_utf8_to_utf16(value.data(), static_cast<glong>(value.size()), nullptr, &length, nullptr);
  if (utf16 == nullptr) throw std::invalid_argument("HuxerUI KWin window title must be valid UTF-8");
  constexpr char digits[] = "0123456789abcdef";
  std::string result = "\"";
  for (glong index = 0; index < length; ++index) {
    const auto unit = utf16[index];
    result += "\\u";
    for (int shift = 12; shift >= 0; shift -= 4) result += digits[(unit >> shift) & 15];
  }
  g_free(utf16);
  return result + "\"";
}

bool UniqueMappedTitle(GtkWindow* target, const std::string& title) {
  if (!gtk_widget_get_mapped(GTK_WIDGET(target))) return false;
  GListModel* windows = gtk_window_get_toplevels();
  unsigned int matches = 0;
  for (guint index = 0; index < g_list_model_get_n_items(windows); ++index) {
    auto* window = GTK_WINDOW(g_list_model_get_item(windows, index));
    const char* candidate = gtk_window_get_title(window);
    if (candidate != nullptr && title == candidate) ++matches;
    g_object_unref(window);
  }
  return matches == 1;
}

} // namespace

struct LinuxKWinWindowPolicy::State : std::enable_shared_from_this<State> {
  struct Operation;
  GWeakRef window;
  GDBusConnection* connection = nullptr;
  std::string kwin_owner;
  guint owner_subscription = 0;
  bool available = false;
  bool mapped = false;
  bool topmost = false;
  bool requested = false;
  std::uint64_t revision = 0;
  std::shared_ptr<Operation> operation;

  explicit State(GtkWindow* native) { g_weak_ref_init(&window, native); }
  ~State() {
    if (owner_subscription != 0) g_dbus_connection_signal_unsubscribe(connection, owner_subscription);
    g_clear_object(&connection);
    g_weak_ref_clear(&window);
  }

  void Initialize(GtkWindow* native) {
#ifdef GDK_WINDOWING_WAYLAND
    if (g_strcmp0(g_getenv("HUXERUI_KWIN_WINDOW_POLICY"), "1") != 0 ||
        !GDK_IS_WAYLAND_DISPLAY(gtk_widget_get_display(GTK_WIDGET(native)))) return;
    connection = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (connection == nullptr) return;
    GVariant* reply = g_dbus_connection_call_sync(connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "GetNameOwner", g_variant_new("(s)", "org.kde.KWin"), G_VARIANT_TYPE("(s)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, call_timeout_ms, nullptr, nullptr);
    if (reply == nullptr) return;
    const char* owner = nullptr;
    g_variant_get(reply, "(&s)", &owner);
    kwin_owner = owner;
    g_variant_unref(reply);
    available = true;
    owner_subscription = g_dbus_connection_signal_subscribe(connection, "org.freedesktop.DBus",
        "org.freedesktop.DBus", "NameOwnerChanged", "/org/freedesktop/DBus", "org.kde.KWin",
        G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* parameters,
            gpointer data) {
          const auto self = static_cast<std::weak_ptr<State>*>(data)->lock();
          if (!self) return;
          const char* name = nullptr;
          const char* old_owner = nullptr;
          const char* new_owner = nullptr;
          g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
          if (self->kwin_owner != new_owner) {
            self->available = false;
            self->Cancel();
          }
        }, new std::weak_ptr<State>(shared_from_this()), [](gpointer data) {
          delete static_cast<std::weak_ptr<State>*>(data);
        });
#else
    static_cast<void>(native);
#endif
  }

  void Start();
  void Cancel() noexcept;
};

struct LinuxKWinWindowPolicy::State::Operation : std::enable_shared_from_this<Operation> {
  std::weak_ptr<State> owner;
  GDBusConnection* connection;
  std::string kwin_owner;
  std::string title;
  std::string plugin;
  std::string path;
  std::string filename;
  std::uint64_t revision;
  bool topmost;
  bool finished = false;
  guint registration = 0;
  guint timeout = 0;

  Operation(const std::shared_ptr<State>& state, std::string caption)
      : owner(state), connection(G_DBUS_CONNECTION(g_object_ref(state->connection))), kwin_owner(state->kwin_owner),
        title(std::move(caption)), revision(state->revision), topmost(state->topmost) {
    gchar* id = g_uuid_string_random();
    plugin = std::string("huxerui-window-") + id;
    path = std::string("/org/huxerui/KWinWindowPolicy/") + id;
    for (char& value : path) if (value == '-') value = '_';
    g_free(id);
  }

  ~Operation() {
    if (registration != 0) g_dbus_connection_unregister_object(connection, registration);
    if (!filename.empty()) static_cast<void>(g_remove(filename.c_str()));
    g_object_unref(connection);
  }

  static void Method(GDBusConnection*, const gchar* sender, const gchar*, const gchar*, const gchar* method,
      GVariant* parameters, GDBusMethodInvocation* invocation, gpointer data) {
    const auto self = static_cast<std::weak_ptr<Operation>*>(data)->lock();
    if (!self) {
      g_dbus_method_invocation_return_dbus_error(invocation, "org.huxerui.Error", "HuxerUI window policy disconnected");
      return;
    }
    if (self->kwin_owner != sender) {
      g_dbus_method_invocation_return_dbus_error(invocation, "org.huxerui.Error", "HuxerUI unexpected KWin caller");
      return;
    }
    if (g_str_equal(method, "Claim")) {
      const auto state = self->owner.lock();
      bool accepted = !self->finished && state && state->available && state->mapped &&
          state->revision == self->revision;
      auto* window = state ? GTK_WINDOW(g_weak_ref_get(&state->window)) : nullptr;
      accepted = accepted && window != nullptr && g_strcmp0(gtk_window_get_title(window), self->title.c_str()) == 0 &&
          UniqueMappedTitle(window, self->title);
      if (window != nullptr) g_object_unref(window);
      g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", accepted));
    } else {
      gboolean applied = FALSE;
      g_variant_get(parameters, "(b)", &applied);
      g_dbus_method_invocation_return_value(invocation, nullptr);
      self->Finish(applied != FALSE);
    }
  }

  std::string Source() const {
    const std::string endpoint = ScriptString(g_dbus_connection_get_unique_name(connection)) + "," +
        ScriptString(path) + "," + ScriptString(policy_interface);
    return "const target_pid=" + std::to_string(getpid()) + ";\nconst target_title=" + ScriptString(title) +
        ";\nconst desired=" + (topmost ? "true" : "false") + ";\n" +
        "const endpoint=[" + endpoint + "];\n" + R"JS(
let done = false;
let timer = new QTimer();
timer.singleShot = true;
function complete(applied) {
  if (done) return;
  done = true;
  timer.stop();
  callDBus(endpoint[0], endpoint[1], endpoint[2], 'Complete', applied);
}
function find_target() {
  if (done) return;
  const matches = workspace.windowList().filter(function(window) {
    return !window.deleted && window.pid === target_pid && window.caption === target_title;
  });
  if (matches.length > 1) { complete(false); return; }
  if (matches.length === 0) return;
  const target = matches[0];
  done = true;
  callDBus(endpoint[0], endpoint[1], endpoint[2], 'Claim', function(accepted) {
    done = false;
    let applied = false;
    if (accepted && !target.deleted && target.pid === target_pid && target.caption === target_title) {
      target.keepAbove = desired;
      applied = target.keepAbove === desired;
    }
    complete(applied);
  });
}
workspace.windowAdded.connect(find_target);
timer.timeout.connect(function() { complete(false); });
timer.start(1500);
find_target();
)JS";
  }

  void Begin() {
    static const GDBusInterfaceVTable table{Method, nullptr, nullptr, {nullptr}};
    GDBusNodeInfo* info = g_dbus_node_info_new_for_xml(
        "<node><interface name='org.huxerui.KWinWindowPolicy1'>"
        "<method name='Claim'><arg type='b' direction='out'/></method>"
        "<method name='Complete'><arg type='b' direction='in'/></method>"
        "</interface></node>", nullptr);
    auto* reference = new std::weak_ptr<Operation>(shared_from_this());
    registration = g_dbus_connection_register_object(connection, path.c_str(), info->interfaces[0], &table,
        reference, [](gpointer data) { delete static_cast<std::weak_ptr<Operation>*>(data); }, nullptr);
    g_dbus_node_info_unref(info);
    if (registration == 0) { delete reference; Finish(false); return; }
    const std::string source = Source();
    gchar* temporary = nullptr;
    const int descriptor = g_file_open_tmp("huxerui-kwin-XXXXXX", &temporary, nullptr);
    if (descriptor < 0) { Finish(false); return; }
    filename = temporary;
    g_free(temporary);
    std::size_t offset = 0;
    while (offset < source.size()) {
      const auto written = write(descriptor, source.data() + offset, source.size() - offset);
      if (written < 0 && errno == EINTR) continue;
      if (written <= 0) { close(descriptor); Finish(false); return; }
      offset += static_cast<std::size_t>(written);
    }
    close(descriptor);
    timeout = g_timeout_add_full(G_PRIORITY_DEFAULT, 6000, [](gpointer data) -> gboolean {
      auto self = *static_cast<std::shared_ptr<Operation>*>(data);
      self->timeout = 0;
      if (const auto state = self->owner.lock()) state->available = false;
      g_warning("HuxerUI KWin window policy timed out");
      self->Finish(false);
      return G_SOURCE_REMOVE;
    }, new std::shared_ptr<Operation>(shared_from_this()), [](gpointer data) {
      delete static_cast<std::shared_ptr<Operation>*>(data);
    });
    g_dbus_connection_call(connection, kwin_owner.c_str(), "/Scripting", scripting_interface, "loadScript",
        g_variant_new("(ss)", filename.c_str(), plugin.c_str()), G_VARIANT_TYPE("(i)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, call_timeout_ms, nullptr, Loaded,
        new std::shared_ptr<Operation>(shared_from_this()));
  }

  static void Loaded(GObject* source, GAsyncResult* result, gpointer data) {
    auto self = std::move(*static_cast<std::shared_ptr<Operation>*>(data));
    delete static_cast<std::shared_ptr<Operation>*>(data);
    GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
    if (self->finished) {
      if (reply != nullptr) g_variant_unref(reply);
      self->Unload();
      return;
    }
    gint script = -1;
    if (reply != nullptr) {
      g_variant_get(reply, "(i)", &script);
      g_variant_unref(reply);
    }
    if (script < 0) {
      if (const auto state = self->owner.lock()) state->available = false;
      g_warning("HuxerUI KWin scripting is unavailable for this window");
      self->Finish(false);
      return;
    }
    const std::string object = "/Scripting/Script" + std::to_string(script);
    g_dbus_connection_call(self->connection, self->kwin_owner.c_str(), object.c_str(), "org.kde.kwin.Script", "run",
        nullptr, G_VARIANT_TYPE("()"), G_DBUS_CALL_FLAGS_NO_AUTO_START, call_timeout_ms, nullptr,
        [](GObject* source, GAsyncResult* result, gpointer data) {
          auto self = std::move(*static_cast<std::shared_ptr<Operation>*>(data));
          delete static_cast<std::shared_ptr<Operation>*>(data);
          GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
          if (self->finished) {
            if (reply != nullptr) g_variant_unref(reply);
            return;
          }
          if (reply == nullptr) {
            if (const auto state = self->owner.lock()) state->available = false;
            g_warning("HuxerUI KWin could not run its window policy");
            self->Finish(false);
          } else {
            g_variant_unref(reply);
          }
        }, new std::shared_ptr<Operation>(self));
  }

  void Unload() const {
    g_dbus_connection_call(connection, kwin_owner.c_str(), "/Scripting", scripting_interface, "unloadScript",
        g_variant_new("(s)", plugin.c_str()), nullptr, G_DBUS_CALL_FLAGS_NO_AUTO_START,
        call_timeout_ms, nullptr, nullptr, nullptr);
  }

  void Finish(bool applied) {
    if (finished) return;
    finished = true;
    if (timeout != 0) { g_source_remove(timeout); timeout = 0; }
    if (registration != 0) {
      g_dbus_connection_unregister_object(connection, registration);
      registration = 0;
    }
    Unload();
    if (!filename.empty()) {
      static_cast<void>(g_remove(filename.c_str()));
      filename.clear();
    }
    if (const auto state = owner.lock()) {
      if (state->operation.get() == this) state->operation.reset();
      if (state->mapped && state->available && state->revision != revision) state->Start();
      else if (!applied && state->mapped && state->available) {
        g_warning("HuxerUI KWin topmost request was not applied");
      }
    }
  }
};

void LinuxKWinWindowPolicy::State::Start() {
  if (!available || !mapped || operation) return;
  auto* native = GTK_WINDOW(g_weak_ref_get(&window));
  if (native == nullptr) return;
  const char* caption = gtk_window_get_title(native);
  std::string title = caption != nullptr ? caption : "";
  g_object_unref(native);
  if (!g_utf8_validate(title.c_str(), static_cast<gssize>(title.size()), nullptr)) {
    g_warning("HuxerUI KWin window title must be valid UTF-8");
    return;
  }
  auto pending = std::make_shared<Operation>(shared_from_this(), std::move(title));
  operation = pending;
  pending->Begin();
}

void LinuxKWinWindowPolicy::State::Cancel() noexcept {
  mapped = false;
  ++revision;
  if (operation) {
    auto pending = operation;
    pending->Finish(false);
  }
}

LinuxKWinWindowPolicy::LinuxKWinWindowPolicy(GtkWindow* window) : state_(std::make_shared<State>(window)) {
  state_->Initialize(window);
}

LinuxKWinWindowPolicy::~LinuxKWinWindowPolicy() { state_->Cancel(); }

bool LinuxKWinWindowPolicy::IsAvailable() const noexcept {
  return state_->available && !g_dbus_connection_is_closed(state_->connection);
}

WindowRequestResult LinuxKWinWindowPolicy::SetTopmost(bool topmost) {
  if (!IsAvailable()) return WindowRequestResult::Unavailable;
  auto* native = GTK_WINDOW(g_weak_ref_get(&state_->window));
  if (native == nullptr) return WindowRequestResult::Rejected;
  const char* caption = gtk_window_get_title(native);
  const bool valid_title = caption == nullptr || g_utf8_validate(caption, -1, nullptr);
  const bool unique = valid_title && (!state_->mapped || UniqueMappedTitle(native, caption != nullptr ? caption : ""));
  g_object_unref(native);
  if (!unique) return WindowRequestResult::Rejected;
  state_->topmost = topmost;
  state_->requested = true;
  ++state_->revision;
  state_->Start();
  return WindowRequestResult::Submitted;
}

void LinuxKWinWindowPolicy::Mapped(bool topmost) {
  state_->mapped = true;
  state_->topmost = topmost;
  state_->requested = state_->requested || topmost;
  ++state_->revision;
  if (state_->requested) state_->Start();
}

void LinuxKWinWindowPolicy::Unmapped() noexcept { state_->Cancel(); }

} // namespace huxerui::detail
