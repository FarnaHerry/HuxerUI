#pragma once

#include "linux_internal.h"

#include <gtk/gtk.h>

#include <memory>

namespace huxerui::detail {

/// Optional, per-window KWin scripting access enabled by HUXERUI_KWIN_WINDOW_POLICY=1.
/// Keeps GTK's ordinary Wayland toplevel role and never installs persistent desktop settings.
class LinuxKWinWindowPolicy final {
public:
  explicit LinuxKWinWindowPolicy(GtkWindow* window);
  ~LinuxKWinWindowPolicy();

  LinuxKWinWindowPolicy(const LinuxKWinWindowPolicy&) = delete;
  LinuxKWinWindowPolicy& operator=(const LinuxKWinWindowPolicy&) = delete;

  [[nodiscard]] bool IsAvailable() const noexcept;
  [[nodiscard]] WindowRequestResult SetTopmost(bool topmost);
  void Mapped(bool topmost);
  void Unmapped() noexcept;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace huxerui::detail
