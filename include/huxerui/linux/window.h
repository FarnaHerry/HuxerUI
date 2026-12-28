#pragma once

#include <optional>

#include <huxerui/geometry.h>

typedef struct _GdkSurface GdkSurface;

namespace huxerui {

class UiWindow;

namespace linux {

/// Describes where a window's drawing content sits inside its native surface.
struct WindowGeometry {
  /// The native surface backing the window, or null before realization.
  GdkSurface* surface = nullptr;
  /// Drawing-content origin inside the surface, in DIPs. Compositor decorations such as
  /// client-side shadows offset the content from the surface origin.
  double content_x = 0.0;
  double content_y = 0.0;
  /// Surface pixels per DIP.
  double scale = 1.0;
};

/// Reads the native geometry of one window. Call on the GTK application thread.
WindowGeometry NativeGeometry(UiWindow& window);

/// Sets or clears one transparent screen-viewfinder aperture of a window.
///
/// Inside the rectangle, given in window-local DIPs, the compositor shows the desktop behind the
/// window instead of the application's drawing; content outside it is unchanged. Passing an empty
/// value restores the fully opaque window. The aperture survives resizes until cleared or replaced.
/// Returns false when this window cannot host an aperture. Call on the GTK application thread.
bool SetWindowAperture(UiWindow& window, std::optional<Rect> region);

/// The exact color that SetWindowMarker paints, so screen-reading clients can locate it.
/// The value is chosen to be unlikely to appear in ordinary application palettes.
struct MarkerColor {
  unsigned char red = 1;
  unsigned char green = 160;
  unsigned char blue = 253;
};

/// Paints one opaque locator strip of MarkerColor over the given window-local DIP rectangle, or
/// clears the strip when an empty value is passed. The strip is drawn above everything the window
/// renders and is meant to be visible only while a screen read localizes itself against a
/// compositor screen stream. Returns false when this window cannot host a marker.
bool SetWindowMarker(UiWindow& window, std::optional<Rect> region);

} // namespace linux

} // namespace huxerui
