#include <windows.h>
#include <windowsx.h>
#ifdef IsMaximized
#undef IsMaximized
#endif
#ifdef IsMinimized
#undef IsMinimized
#endif
#if !defined(HUXERUI_WINDOWS_7_COMPAT)
#include <directmanipulation.h>
#endif
#include <dwmapi.h>
#include <objbase.h>
#include <ole2.h>
#include <directmanipulation.h>
#include <psapi.h>
#include <roapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <winstring.h>
#include <windows.ui.viewmanagement.h>
#include <wrl.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <huxerui/app.h>
#include <huxerui/windows/platform_registry.h>

#include "runtime/mounted_node_internal.h"
#include "internal_access.h"
#include "application/platform_frame_internal.h"
#include "resources/resource_internal.h"
#include "runtime/gesture_internal.h"
#include "text/text_internal.h"
#include "win32_accessibility.h"
#include "win32_application_internal.h"
#include "application/application_internal.h"
#include "application/system_task_internal.h"
#include "win32_application_runner.h"
#include "win32_file_internal.h"
#include "win32_http_internal.h"
#include "win32_internal.h"
#include "win32_platform_view.h"
#include "win32_renderer.h"
#include "win32_system_tray.h"
#include "win32_text_input.h"
#include "win32_ui_dispatcher.h"
#include "win32_vsync_pacer.h"
#include "application/window_internal.h"
#include "macros_internal.h"

namespace huxerui::detail {

namespace {

constexpr UINT kRenderMessage = WM_APP + 1;
constexpr UINT kWindowCommandMessage = WM_APP + 3;
constexpr UINT kFullscreenMessage = WM_APP + 4;
constexpr UINT kApplicationDragMessage = WM_APP + 5;
constexpr UINT kVsyncMessage = WM_APP + 6;
constexpr UINT_PTR kFrameTimer = 1;
constexpr UINT_PTR kTouchpadHorizontalScrollTimer = 2;
constexpr UINT_PTR kTouchpadVerticalScrollTimer = 3;
constexpr UINT kTouchpadScrollIdleMs = 120;
constexpr double kDirectManipulationIdlePollSeconds = 1.0 / 120.0;
constexpr double kDirectManipulationContactGraceSeconds = 0.25;
constexpr float kDipsPerInch = 96.0F;
constexpr UINT kDmPointerHitTestMessage = 0x0250;
constexpr DWORD kPointerInputTypeTouchpad = 5;
constexpr DWORD kInputMessageDeviceMouse = 0x00000002;
constexpr DWORD kInputMessageDeviceTouchpad = 0x00000010;
#if defined(DM_POINTERHITTEST)
static_assert(kDmPointerHitTestMessage == static_cast<UINT>(DM_POINTERHITTEST));
#endif
#if WINVER >= 0x0603
static_assert(kPointerInputTypeTouchpad == static_cast<DWORD>(PT_TOUCHPAD));
static_assert(kInputMessageDeviceMouse == static_cast<DWORD>(IMDT_MOUSE));
static_assert(kInputMessageDeviceTouchpad == static_cast<DWORD>(IMDT_TOUCHPAD));
#endif
constexpr DWORD pointer_pass_through_style = WS_EX_LAYERED | WS_EX_TRANSPARENT;
#if defined(WS_EX_NOREDIRECTIONBITMAP)
constexpr DWORD no_redirection_bitmap_style = WS_EX_NOREDIRECTIONBITMAP;
#else
// Win7-compatible builds can use this style on hosts where DirectComposition is available.
constexpr DWORD no_redirection_bitmap_style = 0x00200000L;
#endif

// The Win7-compatible binary probes WinRT dynamically instead of importing newer OS entry points.
class Win32SystemTheme final {
public:
  Win32SystemTheme() {
    module_ = LoadLibraryW(L"combase.dll");
    if (!module_) return;
    const auto initialize = reinterpret_cast<decltype(&RoInitialize)>(GetProcAddress(module_, "RoInitialize"));
    uninitialize_ = reinterpret_cast<decltype(&RoUninitialize)>(GetProcAddress(module_, "RoUninitialize"));
    const auto activate = reinterpret_cast<decltype(&RoActivateInstance)>(
        GetProcAddress(module_, "RoActivateInstance"));
    const auto create_string = reinterpret_cast<decltype(&WindowsCreateString)>(
        GetProcAddress(module_, "WindowsCreateString"));
    const auto delete_string = reinterpret_cast<decltype(&WindowsDeleteString)>(
        GetProcAddress(module_, "WindowsDeleteString"));
    if (!initialize || !uninitialize_ || !activate || !create_string || !delete_string) return;
    const HRESULT initialized = initialize(RO_INIT_SINGLETHREADED);
    apartment_initialized_ = SUCCEEDED(initialized);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return;
    constexpr wchar_t name[] = L"Windows.UI.ViewManagement.UISettings";
    HSTRING class_name = nullptr;
    if (FAILED(create_string(name, static_cast<UINT32>(std::size(name) - 1), &class_name))) return;
    Microsoft::WRL::ComPtr<IInspectable> instance;
    const HRESULT result = activate(class_name, &instance);
    delete_string(class_name);
    if (SUCCEEDED(result)) HUXERUI_DISCARD(instance.As(&settings_));
  }

  ~Win32SystemTheme() {
    Stop();
    settings_.Reset();
    if (apartment_initialized_) uninitialize_();
    if (module_) FreeLibrary(module_);
  }

  Win32SystemTheme(const Win32SystemTheme&) = delete;
  Win32SystemTheme& operator=(const Win32SystemTheme&) = delete;

  ThemeBrightness Query() const {
    ABI::Windows::UI::Color foreground{};
    if (!settings_ || FAILED(settings_->GetColorValue(
        ABI::Windows::UI::ViewManagement::UIColorType_Foreground, &foreground))) {
      return ThemeBrightness::Light;
    }
    return 5 * foreground.G + 2 * foreground.R + foreground.B > 8 * 128
        ? ThemeBrightness::Dark : ThemeBrightness::Light;
  }

  void Observe(std::function<void()> changed) {
    if (!settings_) return;
    using Handler = ABI::Windows::Foundation::ITypedEventHandler<
        ABI::Windows::UI::ViewManagement::UISettings*, IInspectable*>;
    auto handler = Microsoft::WRL::Callback<Handler>(
        [changed = std::move(changed)](ABI::Windows::UI::ViewManagement::IUISettings*, IInspectable*) -> HRESULT {
          try { changed(); } catch (...) { return E_FAIL; }
          return S_OK;
        });
    observing_ = SUCCEEDED(settings_->add_ColorValuesChanged(handler.Get(), &token_));
  }

  void Stop() noexcept {
    if (observing_) {
      HUXERUI_DISCARD(settings_->remove_ColorValuesChanged(token_));
      observing_ = false;
    }
  }

private:
  HMODULE module_ = nullptr;
  decltype(&RoUninitialize) uninitialize_ = nullptr;
  Microsoft::WRL::ComPtr<ABI::Windows::UI::ViewManagement::IUISettings3> settings_;
  EventRegistrationToken token_{};
  bool apartment_initialized_ = false;
  bool observing_ = false;
};

enum class MouseTrackingArea {
  None,
  Client,
  NonClient,
};

#ifndef HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID
#define HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID 0
#endif

HICON LoadApplicationIcon(HINSTANCE instance, int width, int height) {
#if HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID
  return static_cast<HICON>(LoadImageW(
      instance, MAKEINTRESOURCEW(HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID), IMAGE_ICON, width, height,
      LR_DEFAULTCOLOR));
#else
  (void)instance;
  (void)width;
  (void)height;
  return nullptr;
#endif
}

LPCWSTR Win32PointerCursorResource(PointerCursorKind kind) noexcept {
  switch (kind) {
  case PointerCursorKind::Default:
    return IDC_ARROW;
  case PointerCursorKind::Text:
    return IDC_IBEAM;
  case PointerCursorKind::Hand:
    return IDC_HAND;
  case PointerCursorKind::Crosshair:
    return IDC_CROSS;
  case PointerCursorKind::Move:
    return IDC_SIZEALL;
  case PointerCursorKind::Grab:
    return IDC_HAND;
  case PointerCursorKind::Grabbing:
    return IDC_SIZEALL;
  case PointerCursorKind::ResizeHorizontal:
    return IDC_SIZEWE;
  case PointerCursorKind::ResizeVertical:
    return IDC_SIZENS;
  case PointerCursorKind::ResizeNorthEastSouthWest:
    return IDC_SIZENESW;
  case PointerCursorKind::ResizeNorthWestSouthEast:
    return IDC_SIZENWSE;
  case PointerCursorKind::NotAllowed:
    return IDC_NO;
  case PointerCursorKind::Wait:
    return IDC_WAIT;
  }
  return IDC_ARROW;
}

double FileTimeSeconds(const FILETIME& time) noexcept {
  ULARGE_INTEGER value{};
  value.LowPart = time.dwLowDateTime;
  value.HighPart = time.dwHighDateTime;
  return static_cast<double>(value.QuadPart) / 10'000'000.0;
}

struct Win32InputMessageSource {
  DWORD device_type = 0;
  DWORD origin_id = 0;
};
#if WINVER >= 0x0603
static_assert(sizeof(Win32InputMessageSource) == sizeof(INPUT_MESSAGE_SOURCE));
#endif

class Win32Api {
public:
  Win32Api() {
    shcore_ = LoadLibraryW(L"shcore.dll");
    if (shcore_ != nullptr) {
      get_dpi_for_monitor_ =
          reinterpret_cast<GetDpiForMonitorFunction>(GetProcAddress(shcore_, "GetDpiForMonitor"));
    }
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
      return;
    }
    get_pointer_type_ = reinterpret_cast<GetPointerTypeFunction>(GetProcAddress(user32, "GetPointerType"));
    get_current_input_message_source_ = reinterpret_cast<GetCurrentInputMessageSourceFunction>(
        GetProcAddress(user32, "GetCurrentInputMessageSource")
    );
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    set_process_dpi_awareness_context_ = reinterpret_cast<SetProcessDpiAwarenessContextFunction>(
        GetProcAddress(user32, "SetProcessDpiAwarenessContext")
    );
    get_dpi_for_system_ = reinterpret_cast<GetDpiForSystemFunction>(GetProcAddress(user32, "GetDpiForSystem"));
    get_dpi_for_window_ = reinterpret_cast<GetDpiForWindowFunction>(GetProcAddress(user32, "GetDpiForWindow"));
    adjust_window_rect_for_dpi_ =
        reinterpret_cast<AdjustWindowRectExForDpiFunction>(GetProcAddress(user32, "AdjustWindowRectExForDpi"));
    get_system_metrics_for_dpi_ =
        reinterpret_cast<GetSystemMetricsForDpiFunction>(GetProcAddress(user32, "GetSystemMetricsForDpi"));
#endif
  }

  ~Win32Api() {
    if (shcore_ != nullptr) {
      FreeLibrary(shcore_);
    }
  }

  Win32Api(const Win32Api&) = delete;
  Win32Api& operator=(const Win32Api&) = delete;

  std::optional<DWORD> PointerType(UINT32 pointer_id) const noexcept {
    if (get_pointer_type_ == nullptr) {
      return std::nullopt;
    }
    DWORD type = 0;
    return get_pointer_type_(pointer_id, &type) != FALSE ? std::optional<DWORD>{type} : std::nullopt;
  }

  std::optional<DWORD> CurrentInputMessageDeviceType() const noexcept {
    if (get_current_input_message_source_ == nullptr) {
      return std::nullopt;
    }
    Win32InputMessageSource source{};
    return get_current_input_message_source_(&source) != FALSE ? std::optional<DWORD>{source.device_type}
                                                               : std::nullopt;
  }

  void ConfigureProcessDpiAwareness() const noexcept {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    if (set_process_dpi_awareness_context_ != nullptr) {
      constexpr std::intptr_t per_monitor_aware_v2 = -4;
      HUXERUI_DISCARD(set_process_dpi_awareness_context_(reinterpret_cast<HANDLE>(per_monitor_aware_v2)));
      return;
    }
    HUXERUI_DISCARD(SetProcessDPIAware());
#else
    HUXERUI_DISCARD(SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
#endif
  }

  UINT SystemDpi() const noexcept {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    if (get_dpi_for_system_ != nullptr) {
      return get_dpi_for_system_();
    }
    return LegacySystemDpi();
#else
    return GetDpiForSystem();
#endif
  }

  UINT WindowDpi(HWND window) const noexcept {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    if (get_dpi_for_window_ != nullptr) {
      return get_dpi_for_window_(window);
    }
    return LegacySystemDpi();
#else
    return GetDpiForWindow(window);
#endif
  }

  UINT MonitorDpi(HMONITOR monitor) const noexcept {
    if (monitor != nullptr && get_dpi_for_monitor_ != nullptr) {
      UINT dpi_x = 0;
      UINT dpi_y = 0;
      constexpr int effective_dpi = 0; // MDT_EFFECTIVE_DPI
      if (SUCCEEDED(get_dpi_for_monitor_(monitor, effective_dpi, &dpi_x, &dpi_y)) && dpi_x > 0) {
        return dpi_x;
      }
    }
    return SystemDpi();
  }

  BOOL AdjustWindowRectForDpi(RECT* rect, DWORD style, BOOL menu, DWORD extended_style, UINT dpi) const noexcept {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    if (adjust_window_rect_for_dpi_ != nullptr) {
      return adjust_window_rect_for_dpi_(rect, style, menu, extended_style, dpi);
    }
    return AdjustWindowRectEx(rect, style, menu, extended_style);
#else
    return AdjustWindowRectExForDpi(rect, style, menu, extended_style, dpi);
#endif
  }

  int SystemMetricForDpi(int index, UINT dpi) const noexcept {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    if (get_system_metrics_for_dpi_ != nullptr) {
      return get_system_metrics_for_dpi_(index, dpi);
    }
    const int value = GetSystemMetrics(index);
    return static_cast<int>(std::lround(static_cast<double>(value) * dpi / LegacySystemDpi()));
#else
    return GetSystemMetricsForDpi(index, dpi);
#endif
  }

private:
  using GetPointerTypeFunction = BOOL(WINAPI*)(UINT32, DWORD*);
  using GetCurrentInputMessageSourceFunction = BOOL(WINAPI*)(Win32InputMessageSource*);
  using GetDpiForMonitorFunction = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);

  GetPointerTypeFunction get_pointer_type_ = nullptr;
  GetCurrentInputMessageSourceFunction get_current_input_message_source_ = nullptr;
  HMODULE shcore_ = nullptr;
  GetDpiForMonitorFunction get_dpi_for_monitor_ = nullptr;
#if defined(HUXERUI_WINDOWS_7_COMPAT)
  using SetProcessDpiAwarenessContextFunction = BOOL(WINAPI*)(HANDLE);
  using GetDpiForSystemFunction = UINT(WINAPI*)();
  using GetDpiForWindowFunction = UINT(WINAPI*)(HWND);
  using AdjustWindowRectExForDpiFunction = BOOL(WINAPI*)(RECT*, DWORD, BOOL, DWORD, UINT);
  using GetSystemMetricsForDpiFunction = int(WINAPI*)(int, UINT);

  static UINT LegacySystemDpi() noexcept {
    HDC context = GetDC(nullptr);
    if (context == nullptr) {
      return static_cast<UINT>(kDipsPerInch);
    }
    const int dpi = GetDeviceCaps(context, LOGPIXELSX);
    ReleaseDC(nullptr, context);
    return dpi > 0 ? static_cast<UINT>(dpi) : static_cast<UINT>(kDipsPerInch);
  }

  SetProcessDpiAwarenessContextFunction set_process_dpi_awareness_context_ = nullptr;
  GetDpiForSystemFunction get_dpi_for_system_ = nullptr;
  GetDpiForWindowFunction get_dpi_for_window_ = nullptr;
  AdjustWindowRectExForDpiFunction adjust_window_rect_for_dpi_ = nullptr;
  GetSystemMetricsForDpiFunction get_system_metrics_for_dpi_ = nullptr;
#endif
};

std::vector<Win32DisplayMapping> QueryWin32DisplayMappings(const Win32Api& api) {
  struct Context {
    const Win32Api* api = nullptr;
    std::vector<Win32PhysicalMonitor> monitors;
  } context{&api, {}};
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) -> BOOL {
        auto& state = *reinterpret_cast<Context*>(parameter);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) {
          return TRUE;
        }
        std::string id = WideToUtf8(info.szDevice);
        std::string name = id;
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (EnumDisplayDevicesW(info.szDevice, 0, &device, 0) && device.DeviceString[0] != L'\0') {
          name = WideToUtf8(device.DeviceString);
        }
        const UINT dpi = state.api->MonitorDpi(monitor);
        state.monitors.push_back(Win32PhysicalMonitor{
            .id = std::move(id),
            .name = std::move(name),
            .bounds = info.rcMonitor,
            .work_area = info.rcWork,
            .scale_factor = static_cast<float>(std::max(dpi, 1U)) / kDipsPerInch,
            .is_primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0,
        });
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));
  return BuildWin32DisplayLayout(context.monitors);
}
Key TranslateKey(WPARAM virtual_key, LPARAM key_data) {
  if (virtual_key >= 'A' && virtual_key <= 'Z') {
    return static_cast<Key>(static_cast<int>(Key::A) + static_cast<int>(virtual_key - 'A'));
  }
  if (virtual_key >= '0' && virtual_key <= '9') {
    return static_cast<Key>(static_cast<int>(Key::Digit0) + static_cast<int>(virtual_key - '0'));
  }
  if (virtual_key >= VK_F1 && virtual_key <= VK_F24) {
    return static_cast<Key>(static_cast<int>(Key::F1) + static_cast<int>(virtual_key - VK_F1));
  }
  if (virtual_key >= VK_NUMPAD0 && virtual_key <= VK_NUMPAD9) {
    return static_cast<Key>(static_cast<int>(Key::Numpad0) + static_cast<int>(virtual_key - VK_NUMPAD0));
  }
  const bool extended = (static_cast<std::uintptr_t>(key_data) & (1ULL << 24U)) != 0;
  switch (virtual_key) {
  case VK_LSHIFT:
    return Key::ShiftLeft;
  case VK_RSHIFT:
    return Key::ShiftRight;
  case VK_SHIFT: {
    const UINT scan_code = (static_cast<UINT>(key_data) >> 16U) & 0xFFU;
    return MapVirtualKeyW(scan_code, MAPVK_VSC_TO_VK_EX) == VK_RSHIFT ? Key::ShiftRight : Key::ShiftLeft;
  }
  case VK_LCONTROL:
    return Key::ControlLeft;
  case VK_RCONTROL:
    return Key::ControlRight;
  case VK_CONTROL:
    return extended ? Key::ControlRight : Key::ControlLeft;
  case VK_LMENU:
    return Key::AltLeft;
  case VK_RMENU:
    return Key::AltRight;
  case VK_MENU:
    return extended ? Key::AltRight : Key::AltLeft;
  case VK_LWIN:
    return Key::MetaLeft;
  case VK_RWIN:
    return Key::MetaRight;
  case VK_BACK:
    return Key::Backspace;
  case VK_TAB:
    return Key::Tab;
  case VK_RETURN:
    return extended ? Key::NumpadEnter : Key::Enter;
  case VK_ESCAPE:
    return Key::Escape;
  case VK_SPACE:
    return Key::Space;
  case VK_INSERT:
    return extended ? Key::Insert : Key::Numpad0;
  case VK_DELETE:
    return extended ? Key::Delete : Key::NumpadDecimal;
  case VK_HOME:
    return extended ? Key::Home : Key::Numpad7;
  case VK_END:
    return extended ? Key::End : Key::Numpad1;
  case VK_PRIOR:
    return extended ? Key::PageUp : Key::Numpad9;
  case VK_NEXT:
    return extended ? Key::PageDown : Key::Numpad3;
  case VK_LEFT:
    return extended ? Key::ArrowLeft : Key::Numpad4;
  case VK_RIGHT:
    return extended ? Key::ArrowRight : Key::Numpad6;
  case VK_UP:
    return extended ? Key::ArrowUp : Key::Numpad8;
  case VK_DOWN:
    return extended ? Key::ArrowDown : Key::Numpad2;
  case VK_OEM_3:
    return Key::Backquote;
  case VK_OEM_MINUS:
    return Key::Minus;
  case VK_OEM_PLUS:
    return Key::Equal;
  case VK_OEM_4:
    return Key::BracketLeft;
  case VK_OEM_6:
    return Key::BracketRight;
  case VK_OEM_5:
    return Key::Backslash;
  case VK_OEM_1:
    return Key::Semicolon;
  case VK_OEM_7:
    return Key::Quote;
  case VK_OEM_COMMA:
    return Key::Comma;
  case VK_OEM_PERIOD:
    return Key::Period;
  case VK_OEM_2:
    return Key::Slash;
  case VK_OEM_102:
    return Key::IntlBackslash;
  case VK_CAPITAL:
    return Key::CapsLock;
  case VK_NUMLOCK:
    return Key::NumLock;
  case VK_SCROLL:
    return Key::ScrollLock;
  case VK_SNAPSHOT:
    return Key::PrintScreen;
  case VK_PAUSE:
    return Key::Pause;
  case VK_APPS:
    return Key::ContextMenu;
  case VK_HELP:
    return Key::Help;
  case VK_DECIMAL:
    return Key::NumpadDecimal;
  case VK_DIVIDE:
    return Key::NumpadDivide;
  case VK_MULTIPLY:
    return Key::NumpadMultiply;
  case VK_SUBTRACT:
    return Key::NumpadSubtract;
  case VK_ADD:
    return Key::NumpadAdd;
  case VK_SEPARATOR:
    return Key::NumpadComma;
  case VK_CLEAR:
    return Key::Numpad5;
  default:
    return Key::Unknown;
  }
}

PointerButton SemanticMouseButton(bool left) noexcept {
  const bool primary = left != (GetSystemMetrics(SM_SWAPBUTTON) != 0);
  return primary ? PointerButton::Primary : PointerButton::Secondary;
}

PointerButton MouseButtons(WPARAM state) noexcept {
  PointerButton buttons = PointerButton::None;
  if ((state & MK_LBUTTON) != 0) {
    buttons |= SemanticMouseButton(true);
  }
  if ((state & MK_RBUTTON) != 0) {
    buttons |= SemanticMouseButton(false);
  }
  if ((state & MK_MBUTTON) != 0) {
    buttons |= PointerButton::Middle;
  }
  if ((state & MK_XBUTTON1) != 0) {
    buttons |= PointerButton::Back;
  }
  if ((state & MK_XBUTTON2) != 0) {
    buttons |= PointerButton::Forward;
  }
  return buttons;
}

KeyModifiers CurrentKeyModifiers() {
  const bool alt_graph = (GetKeyState(VK_RMENU) & 0x8000) != 0 && (GetKeyState(VK_LCONTROL) & 0x8000) != 0 &&
                         (GetKeyState(VK_RCONTROL) & 0x8000) == 0;
  return {
      (GetKeyState(VK_SHIFT) & 0x8000) != 0,
      !alt_graph && (GetKeyState(VK_CONTROL) & 0x8000) != 0,
      (GetKeyState(VK_MENU) & 0x8000) != 0,
      (GetKeyState(VK_LWIN) & 0x8000) != 0 || (GetKeyState(VK_RWIN) & 0x8000) != 0,
  };
}

std::string TranslateKeyText(WPARAM virtual_key, LPARAM key_data) {
  BYTE keyboard_state[256]{};
  if (!GetKeyboardState(keyboard_state)) {
    return {};
  }

  wchar_t characters[8]{};
  const UINT scan_code = static_cast<UINT>((static_cast<std::uintptr_t>(key_data) >> 16U) & 0xFFU);
  const int length = ToUnicodeEx(
      static_cast<UINT>(virtual_key),
      scan_code,
      keyboard_state,
      characters,
      static_cast<int>(std::size(characters)),
      0,
      GetKeyboardLayout(0)
  );
  if (length <= 0) {
    return {};
  }
  return WideToUtf8(std::wstring_view(characters, static_cast<std::size_t>(length)));
}

class Win32COMApartment final {
public:
  Win32COMApartment() {
    const HRESULT result = OleInitialize(nullptr);
    if (FAILED(result)) {
      throw std::runtime_error("HuxerUI could not initialize Windows OLE services on its UI thread");
    }
    initialized_ = SUCCEEDED(result);
  }

  ~Win32COMApartment() {
    if (initialized_) {
      OleUninitialize();
    }
  }

  Win32COMApartment(const Win32COMApartment&) = delete;
  Win32COMApartment& operator=(const Win32COMApartment&) = delete;

private:
  bool initialized_ = false;
};

using Microsoft::WRL::ComPtr;

// Bridges Windows Precision Touchpad panning and pinch-to-zoom gestures via DirectManipulation into HuxerUI's
// TransformInputEvent stream (Zoom) and Touchpad (finger contact) / Wheel (system inertia) scroll streams. Fails
// gracefully on Windows 7 or environments without DirectManipulation.
class Win32DirectManipulation final {
public:
  using TransformHandler = std::function<void(const TransformInputEvent&)>;
  using ScrollHandler = std::function<void(const ScrollInputEvent&)>;
  using FrameRequester = std::function<void()>;
  using DpiScaleProvider = std::function<float()>;
  using CursorPointProvider = std::function<Point()>;

  Win32DirectManipulation() = default;
  ~Win32DirectManipulation() { Shutdown(); }

  Win32DirectManipulation(const Win32DirectManipulation&) = delete;
  Win32DirectManipulation& operator=(const Win32DirectManipulation&) = delete;

  bool Initialize(
      HWND window,
      TransformHandler on_transform,
      ScrollHandler on_scroll,
      FrameRequester request_frame,
      DpiScaleProvider dpi_scale,
      CursorPointProvider cursor_point
  ) {
    Shutdown();
    if (window == nullptr) {
      return false;
    }

    ComPtr<IDirectManipulationManager> manager;
    if (FAILED(CoCreateInstance(CLSID_DirectManipulationManager, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&manager))) ||
        !manager) {
      return false;
    }
    ComPtr<IDirectManipulationUpdateManager> update_manager;
    if (FAILED(manager->GetUpdateManager(IID_PPV_ARGS(&update_manager))) || !update_manager) {
      return false;
    }
    ComPtr<IDirectManipulationViewport> viewport;
    if (FAILED(manager->CreateViewport(nullptr, window, IID_PPV_ARGS(&viewport))) || !viewport) {
      return false;
    }

    const auto configuration = static_cast<DIRECTMANIPULATION_CONFIGURATION>(
        DIRECTMANIPULATION_CONFIGURATION_INTERACTION |
        DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_X |
        DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_Y |
        DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_INERTIA |
        DIRECTMANIPULATION_CONFIGURATION_SCALING
    );
    if (FAILED(viewport->ActivateConfiguration(configuration))) {
      HUXERUI_DISCARD(viewport->Abandon());
      return false;
    }

    // Explicit hit-testing keeps mouse and touchscreen contacts from being absorbed while inertia is active.
    const auto options = static_cast<DIRECTMANIPULATION_VIEWPORT_OPTIONS>(
        DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE |
        DIRECTMANIPULATION_VIEWPORT_OPTIONS_EXPLICITHITTEST
    );
    if (FAILED(viewport->SetViewportOptions(options))) {
      HUXERUI_DISCARD(viewport->Abandon());
      return false;
    }

    ComPtr<IDirectManipulationContent> content;
    ComPtr<IDirectManipulationPrimaryContent> primary_content;
    if (FAILED(viewport->GetPrimaryContent(IID_PPV_ARGS(&content))) || !content ||
        FAILED(content.As(&primary_content)) || !primary_content) {
      HUXERUI_DISCARD(viewport->Abandon());
      return false;
    }

    HUXERUI_DISCARD(viewport->SetChaining(DIRECTMANIPULATION_MOTION_NONE));
    HUXERUI_DISCARD(primary_content->SetZoomBoundaries(kMinZoomBoundary, kMaxZoomBoundary));

    const RECT viewport_rect = ResolveViewportRect(window);
    const LONG width = viewport_rect.right;
    const LONG height = viewport_rect.bottom;
    const LONG content_width = std::max<LONG>(width * kContentScaleMultiplier, kMinimumContentExtent);
    const LONG content_height = std::max<LONG>(height * kContentScaleMultiplier, kMinimumContentExtent);
    const LONG origin_x = (content_width - width) / 2;
    const LONG origin_y = (content_height - height) / 2;
    const RECT content_rect{0, 0, content_width, content_height};
    if (FAILED(viewport->SetViewportRect(&viewport_rect)) || FAILED(content->SetContentRect(&content_rect))) {
      HUXERUI_DISCARD(viewport->Abandon());
      return false;
    }

    ComPtr<ViewportEventHandler> handler;
    handler.Attach(new ViewportEventHandler(*this));
    DWORD cookie = 0;
    resetting_viewport_ = true;
    const bool registered = SUCCEEDED(viewport->AddEventHandler(window, handler.Get(), &cookie));
    const bool activated = registered && SUCCEEDED(manager->Activate(window));
    const bool enabled = activated && SUCCEEDED(viewport->Enable());
    resetting_viewport_ = false;
    if (!enabled) {
      if (registered) {
        HUXERUI_DISCARD(viewport->RemoveEventHandler(cookie));
      }
      handler->Detach();
      HUXERUI_DISCARD(viewport->Abandon());
      if (activated) {
        HUXERUI_DISCARD(manager->Deactivate(window));
      }
      return false;
    }

    window_ = window;
    manager_ = std::move(manager);
    update_manager_ = std::move(update_manager);
    viewport_ = std::move(viewport);
    content_ = std::move(content);
    primary_content_ = std::move(primary_content);
    event_handler_ = std::move(handler);
    event_cookie_ = cookie;
    viewport_rect_ = viewport_rect;
    content_origin_x_ = origin_x;
    content_origin_y_ = origin_y;
    on_transform_ = std::move(on_transform);
    on_scroll_ = std::move(on_scroll);
    request_frame_ = std::move(request_frame);
    dpi_scale_ = std::move(dpi_scale);
    cursor_point_ = std::move(cursor_point);

    DIRECTMANIPULATION_STATUS initial_status = DIRECTMANIPULATION_READY;
    status_ = SUCCEEDED(viewport_->GetStatus(&initial_status)) ? initial_status : DIRECTMANIPULATION_READY;
    ResetContentTransform();
    return true;
  }

  void Shutdown() noexcept {
    touchpad_gesture_active_ = false;
    gesture_mode_ = GestureMode::None;
    contact_grace_until_.reset();
    resetting_viewport_ = false;
    if (event_handler_) {
      event_handler_->Detach();
    }
    if (viewport_) {
      HUXERUI_DISCARD(viewport_->Stop());
      if (event_cookie_ != 0) {
        HUXERUI_DISCARD(viewport_->RemoveEventHandler(event_cookie_));
        event_cookie_ = 0;
      }
      HUXERUI_DISCARD(viewport_->Abandon());
    }
    if (manager_ && window_ != nullptr) {
      HUXERUI_DISCARD(manager_->Deactivate(window_));
    }
    event_handler_.Reset();
    primary_content_.Reset();
    content_.Reset();
    viewport_.Reset();
    update_manager_.Reset();
    manager_.Reset();
    window_ = nullptr;
    status_ = DIRECTMANIPULATION_DISABLED;
    content_origin_x_ = 0;
    content_origin_y_ = 0;
    has_transform_ = false;
    last_scale_ = 1.0F;
    last_tx_ = 0.0F;
    last_ty_ = 0.0F;
    on_transform_ = {};
    on_scroll_ = {};
    request_frame_ = {};
    dpi_scale_ = {};
    cursor_point_ = {};
  }

  [[nodiscard]] bool IsInitialized() const noexcept {
    return viewport_ != nullptr && update_manager_ != nullptr && content_ != nullptr;
  }

  [[nodiscard]] bool IsActive() const noexcept {
    return viewport_ != nullptr &&
           (status_ == DIRECTMANIPULATION_RUNNING || status_ == DIRECTMANIPULATION_INERTIA ||
            touchpad_gesture_active_ || gesture_mode_ != GestureMode::None);
  }

  [[nodiscard]] bool SuppressesTouchpadWheel(double now) const noexcept {
    return IsActive() || (viewport_ != nullptr && contact_grace_until_.has_value() && now < *contact_grace_until_);
  }

  [[nodiscard]] bool NeedsPolling(double now) const noexcept {
    if (!IsInitialized()) {
      return false;
    }
    return status_ == DIRECTMANIPULATION_RUNNING || status_ == DIRECTMANIPULATION_INERTIA ||
           (contact_grace_until_.has_value() && now < *contact_grace_until_);
  }

  bool SetContact(UINT32 pointer_id, double now) noexcept {
    if (!viewport_) {
      return false;
    }
    if (FAILED(viewport_->SetContact(pointer_id))) {
      return false;
    }
    contact_grace_until_ = now + kDirectManipulationContactGraceSeconds;
    return true;
  }

  void Poll(double now) noexcept {
    if (!update_manager_ || !viewport_) {
      return;
    }
    if (contact_grace_until_.has_value() && now >= *contact_grace_until_) {
      contact_grace_until_.reset();
    }
    const ComPtr<IDirectManipulationUpdateManager> update_manager = update_manager_;
    HUXERUI_DISCARD(update_manager->Update(nullptr));
  }

  void Resize(HWND window) noexcept {
    if (!viewport_ || !content_ || window == nullptr) {
      return;
    }
    const RECT next = ResolveViewportRect(window);
    if (next.right == viewport_rect_.right && next.bottom == viewport_rect_.bottom) {
      return;
    }
    const LONG width = next.right;
    const LONG height = next.bottom;
    const LONG content_width = std::max<LONG>(width * kContentScaleMultiplier, kMinimumContentExtent);
    const LONG content_height = std::max<LONG>(height * kContentScaleMultiplier, kMinimumContentExtent);
    content_origin_x_ = (content_width - width) / 2;
    content_origin_y_ = (content_height - height) / 2;
    viewport_rect_ = next;
    const RECT content_rect{0, 0, content_width, content_height};
    HUXERUI_DISCARD(viewport_->SetViewportRect(&viewport_rect_));
    HUXERUI_DISCARD(content_->SetContentRect(&content_rect));
    if (status_ == DIRECTMANIPULATION_READY) {
      ResetContentTransform();
    }
  }

  void Cancel(bool notify_cancel) noexcept {
    contact_grace_until_.reset();
    const GestureMode previous_mode = std::exchange(gesture_mode_, GestureMode::None);
    const bool was_touchpad_active = std::exchange(touchpad_gesture_active_, false);
    if (notify_cancel) {
      if (previous_mode == GestureMode::Zoom) {
        EmitTransform({
            TransformInputPhase::Cancel,
            CurrentCursorPoint(),
            {},
            1.0F,
            0.0F,
            PointerDeviceKind::Trackpad,
            CurrentKeyModifiers(),
        });
      } else if (was_touchpad_active) {
        EmitScroll({
            CurrentCursorPoint(), 0.0F, 0.0F, CurrentKeyModifiers(),
            ScrollInputKind::Touchpad, ScrollInputPhase::Cancel,
        });
      }
    }
    if (viewport_ && (status_ == DIRECTMANIPULATION_RUNNING || status_ == DIRECTMANIPULATION_INERTIA)) {
      HUXERUI_DISCARD(viewport_->Stop());
    }
  }

private:
  enum class GestureMode {
    None,
    Scroll,
    Zoom,
  };

  static constexpr LONG kContentScaleMultiplier = 25;
  static constexpr LONG kMinimumContentExtent = 200000;
  static constexpr float kMinZoomBoundary = 0.05F;
  static constexpr float kMaxZoomBoundary = 20.0F;
  static constexpr float kScaleEpsilon = 0.0001F;

  class ViewportEventHandler final : public IDirectManipulationViewportEventHandler {
  public:
    explicit ViewportEventHandler(Win32DirectManipulation& owner) noexcept : owner_(&owner) {}

    void Detach() noexcept { owner_ = nullptr; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
      if (object == nullptr) {
        return E_POINTER;
      }
      *object = nullptr;
      if (IsEqualIID(iid, IID_IUnknown) || IsEqualIID(iid, IID_IDirectManipulationViewportEventHandler)) {
        *object = static_cast<IDirectManipulationViewportEventHandler*>(this);
        AddRef();
        return S_OK;
      }
      return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }

    ULONG STDMETHODCALLTYPE Release() override {
      const ULONG remaining = --references_;
      if (remaining == 0) {
        delete this;
      }
      return remaining;
    }

    HRESULT STDMETHODCALLTYPE OnViewportStatusChanged(
        IDirectManipulationViewport*,
        DIRECTMANIPULATION_STATUS current,
        DIRECTMANIPULATION_STATUS previous
    ) override {
      if (owner_ != nullptr) {
        owner_->HandleViewportStatusChanged(current, previous);
      }
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnViewportUpdated(IDirectManipulationViewport*) override {
      return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnContentUpdated(
        IDirectManipulationViewport*,
        IDirectManipulationContent* content
    ) override {
      if (owner_ != nullptr && content != nullptr) {
        owner_->HandleContentUpdated(content);
      }
      return S_OK;
    }

  private:
    std::atomic<ULONG> references_{1};
    Win32DirectManipulation* owner_ = nullptr;
  };

  static RECT ResolveViewportRect(HWND window) noexcept {
    RECT client{};
    if (window == nullptr || GetClientRect(window, &client) == FALSE) {
      return {0, 0, 1, 1};
    }
    return {
        0,
        0,
        std::max<LONG>(1L, client.right - client.left),
        std::max<LONG>(1L, client.bottom - client.top),
    };
  }

  float CurrentDpiScale() const noexcept {
    if (!dpi_scale_) {
      return 1.0F;
    }
    try {
      const float scale = dpi_scale_();
      return std::isfinite(scale) && scale > 0.0F ? scale : 1.0F;
    } catch (...) {
      return 1.0F;
    }
  }

  Point CurrentCursorPoint() const noexcept {
    if (!cursor_point_) {
      return {};
    }
    try {
      return cursor_point_();
    } catch (...) {
      return {};
    }
  }

  void EmitTransform(const TransformInputEvent& event) noexcept {
    const TransformHandler handler = on_transform_;
    if (!handler) {
      return;
    }
    try {
      handler(event);
    } catch (...) {
    }
  }

  void EmitScroll(const ScrollInputEvent& event) noexcept {
    const ScrollHandler handler = on_scroll_;
    if (!handler) {
      return;
    }
    try {
      handler(event);
    } catch (...) {
    }
  }

  void RequestFrame() noexcept {
    const FrameRequester requester = request_frame_;
    if (!requester) {
      return;
    }
    try {
      requester();
    } catch (...) {
    }
  }

  void SyncTransformBaseline() noexcept {
    last_scale_ = 1.0F;
    last_tx_ = 0.0F;
    last_ty_ = 0.0F;
    has_transform_ = false;
    if (!content_) {
      return;
    }
    float transform[6]{};
    if (SUCCEEDED(content_->GetContentTransform(transform, static_cast<DWORD>(std::size(transform)))) &&
        std::isfinite(transform[0]) && transform[0] > 0.0F &&
        std::isfinite(transform[4]) && std::isfinite(transform[5])) {
      last_scale_ = transform[0];
      last_tx_ = transform[4];
      last_ty_ = transform[5];
      has_transform_ = true;
    }
  }

  void ResetContentTransform() noexcept {
    if (!content_ || resetting_viewport_) {
      return;
    }
    // Reset scale and center translation once idle so gestures never hit content-rect clamp boundaries.
    float matrix[6]{
        1.0F,
        0.0F,
        0.0F,
        1.0F,
        static_cast<float>(-content_origin_x_),
        static_cast<float>(-content_origin_y_),
    };
    resetting_viewport_ = true;
    const HRESULT result = content_->SyncContentTransform(matrix, static_cast<DWORD>(std::size(matrix)));
    resetting_viewport_ = false;
    if (SUCCEEDED(result)) {
      last_scale_ = 1.0F;
      last_tx_ = matrix[4];
      last_ty_ = matrix[5];
      has_transform_ = true;
    } else {
      SyncTransformBaseline();
    }
  }

  void HandleViewportStatusChanged(
      DIRECTMANIPULATION_STATUS current, DIRECTMANIPULATION_STATUS previous
  ) noexcept {
    status_ = current;
    if (resetting_viewport_) {
      return;
    }
    if (current != DIRECTMANIPULATION_READY) {
      contact_grace_until_.reset();
    }
    if (current == DIRECTMANIPULATION_RUNNING && previous != DIRECTMANIPULATION_RUNNING) {
      if (previous != DIRECTMANIPULATION_INERTIA) {
        gesture_mode_ = GestureMode::None;
        touchpad_gesture_active_ = false;
        SyncTransformBaseline();
      }
      if (viewport_) {
        RequestFrame();
      }
      return;
    }
    if (current == DIRECTMANIPULATION_INERTIA) {
      if (gesture_mode_ == GestureMode::Zoom) {
        gesture_mode_ = GestureMode::None;
        EmitTransform({
            TransformInputPhase::End,
            CurrentCursorPoint(),
            {},
            1.0F,
            0.0F,
            PointerDeviceKind::Trackpad,
            CurrentKeyModifiers(),
        });
      } else if (touchpad_gesture_active_) {
        touchpad_gesture_active_ = false;
        EmitScroll({
            CurrentCursorPoint(), 0.0F, 0.0F, CurrentKeyModifiers(),
            ScrollInputKind::Touchpad, ScrollInputPhase::End,
        });
      }
      if (viewport_) {
        RequestFrame();
      }
      return;
    }
    if (current == DIRECTMANIPULATION_READY || current == DIRECTMANIPULATION_SUSPENDED ||
        current == DIRECTMANIPULATION_DISABLED) {
      contact_grace_until_.reset();
      const bool canceled = current != DIRECTMANIPULATION_READY;
      const GestureMode previous_mode = std::exchange(gesture_mode_, GestureMode::None);
      const bool was_touchpad_active = std::exchange(touchpad_gesture_active_, false);
      if (previous_mode == GestureMode::Zoom) {
        EmitTransform({
            canceled ? TransformInputPhase::Cancel : TransformInputPhase::End,
            CurrentCursorPoint(),
            {},
            1.0F,
            0.0F,
            PointerDeviceKind::Trackpad,
            CurrentKeyModifiers(),
        });
      } else if (was_touchpad_active) {
        EmitScroll({
            CurrentCursorPoint(), 0.0F, 0.0F, CurrentKeyModifiers(),
            ScrollInputKind::Touchpad, canceled ? ScrollInputPhase::Cancel : ScrollInputPhase::End,
        });
      }
      if (current == DIRECTMANIPULATION_READY && content_) {
        ResetContentTransform();
      }
    }
  }

  void HandleContentUpdated(IDirectManipulationContent* content) noexcept {
    if (resetting_viewport_ || content == nullptr) {
      return;
    }
    float transform[6]{};
    if (FAILED(content->GetContentTransform(transform, static_cast<DWORD>(std::size(transform))))) {
      return;
    }
    const float scale = transform[0];
    const float tx = transform[4];
    const float ty = transform[5];
    if (!std::isfinite(scale) || scale <= 0.0F || !std::isfinite(tx) || !std::isfinite(ty)) {
      return;
    }
    if (status_ != DIRECTMANIPULATION_RUNNING && status_ != DIRECTMANIPULATION_INERTIA) {
      last_scale_ = scale;
      last_tx_ = tx;
      last_ty_ = ty;
      has_transform_ = true;
      return;
    }
    if (!has_transform_) {
      last_scale_ = scale;
      last_tx_ = tx;
      last_ty_ = ty;
      has_transform_ = true;
      return;
    }
    const float scale_ratio = scale / last_scale_;
    const Point delta = ResolveWin32DirectManipulationDelta(last_tx_, last_ty_, tx, ty, CurrentDpiScale());
    last_scale_ = scale;
    last_tx_ = tx;
    last_ty_ = ty;

    const bool has_scale = std::isfinite(scale_ratio) && std::abs(scale_ratio - 1.0F) > kScaleEpsilon;
    const bool has_pan = delta.x != 0.0F || delta.y != 0.0F;
    if (!has_scale && !has_pan) {
      return;
    }

    const Point position = CurrentCursorPoint();
    const KeyModifiers modifiers = CurrentKeyModifiers();

    if (gesture_mode_ == GestureMode::None) {
      if (has_scale && status_ == DIRECTMANIPULATION_RUNNING) {
        gesture_mode_ = GestureMode::Zoom;
        EmitTransform({
            TransformInputPhase::Begin,
            position,
            {},
            scale_ratio,
            0.0F,
            PointerDeviceKind::Trackpad,
            modifiers,
        });
        return;
      }
      if (has_pan) {
        gesture_mode_ = GestureMode::Scroll;
      }
    }

    if (gesture_mode_ == GestureMode::Zoom) {
      if (has_scale && status_ == DIRECTMANIPULATION_RUNNING) {
        EmitTransform({
            TransformInputPhase::Update,
            position,
            {},
            scale_ratio,
            0.0F,
            PointerDeviceKind::Trackpad,
            modifiers,
        });
      }
      return;
    }

    if (gesture_mode_ == GestureMode::Scroll && has_pan) {
      if (status_ == DIRECTMANIPULATION_RUNNING) {
        if (!touchpad_gesture_active_) {
          touchpad_gesture_active_ = true;
          EmitScroll({position, 0.0F, 0.0F, modifiers, ScrollInputKind::Touchpad, ScrollInputPhase::Begin});
        }
        EmitScroll({position, delta.x, delta.y, modifiers, ScrollInputKind::Touchpad, ScrollInputPhase::Update});
        return;
      }
      // Emit system inertia as Wheel so ScrollViews glide smoothly without extending Touchpad paging gestures.
      EmitScroll({position, delta.x, delta.y, modifiers, ScrollInputKind::Wheel, ScrollInputPhase::Update});
    }
  }

  HWND window_ = nullptr;
  ComPtr<IDirectManipulationManager> manager_;
  ComPtr<IDirectManipulationUpdateManager> update_manager_;
  ComPtr<IDirectManipulationViewport> viewport_;
  ComPtr<IDirectManipulationContent> content_;
  ComPtr<IDirectManipulationPrimaryContent> primary_content_;
  ComPtr<ViewportEventHandler> event_handler_;
  DWORD event_cookie_ = 0;
  RECT viewport_rect_{0, 0, 1, 1};
  LONG content_origin_x_ = 0;
  LONG content_origin_y_ = 0;
  DIRECTMANIPULATION_STATUS status_ = DIRECTMANIPULATION_DISABLED;
  GestureMode gesture_mode_ = GestureMode::None;
  bool touchpad_gesture_active_ = false;
  bool resetting_viewport_ = false;
  bool has_transform_ = false;
  float last_scale_ = 1.0F;
  float last_tx_ = 0.0F;
  float last_ty_ = 0.0F;
  std::optional<double> contact_grace_until_;
  TransformHandler on_transform_;
  ScrollHandler on_scroll_;
  FrameRequester request_frame_;
  DpiScaleProvider dpi_scale_;
  CursorPointProvider cursor_point_;
};

UINT HtmlFormat() { return RegisterClipboardFormatW(L"HTML Format"); }

UINT PngFormat() { return RegisterClipboardFormatW(L"PNG"); }

class ClipboardAccess {
public:
  explicit ClipboardAccess(HWND window) : opened_(window && OpenClipboard(window)) {}
  ~ClipboardAccess() { if (opened_) CloseClipboard(); }

  explicit operator bool() const noexcept { return opened_; }

private:
  bool opened_;
};

struct GlobalFreeDeleter {
  void operator()(HGLOBAL block) const noexcept { GlobalFree(block); }
};
using GlobalBlock = std::unique_ptr<void, GlobalFreeDeleter>;
using ClipboardFormats = std::vector<std::pair<UINT, GlobalBlock>>;

bool AddFormat(ClipboardFormats& formats, UINT format, std::span<const std::byte> bytes) {
  if (!format || bytes.empty()) return false;
  GlobalBlock block(GlobalAlloc(GMEM_MOVEABLE, bytes.size()));
  if (!block) return false;
  void* destination = GlobalLock(block.get());
  if (!destination) return false;
  std::memcpy(destination, bytes.data(), bytes.size());
  GlobalUnlock(block.get());
  formats.emplace_back(format, std::move(block));
  return true;
}

bool AddText(ClipboardFormats& formats, std::string_view text) {
  auto wide = StrictUtf8ToWide(text);
  return wide && AddFormat(formats, CF_UNICODETEXT, std::as_bytes(std::span(wide->c_str(), wide->size() + 1)));
}

IoResult<Bytes> CopyFormat(UINT format, std::size_t limit) {
  const HANDLE handle = GetClipboardData(format);
  const SIZE_T size = handle ? GlobalSize(handle) : 0;
  if (size > limit) return IoResult<Bytes>::Failure({IoErrorCode::TooLarge, "HuxerUI clipboard format is too large"});
  if (size == 0) return IoResult<Bytes>::Failure({IoErrorCode::Io, "HuxerUI clipboard format has no storage"});
  Bytes bytes(size);
  const void* source = GlobalLock(handle);
  if (!source) return IoResult<Bytes>::Failure({IoErrorCode::Io, "HuxerUI could not access clipboard storage"});
  std::memcpy(bytes.data(), source, size);
  GlobalUnlock(handle);
  return IoResult<Bytes>::Success(std::move(bytes));
}

IoResult<std::string> ReadUnicodeText() {
  if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return ClipboardFailure<std::string>(IoErrorCode::NotFound);
  HANDLE handle = GetClipboardData(CF_UNICODETEXT);
  const auto size = handle ? GlobalSize(handle) : 0;
  if (size > (clipboard_max_text_bytes + 1) * sizeof(wchar_t)) {
    return ClipboardFailure<std::string>(IoErrorCode::TooLarge);
  }
  if (size == 0) return ClipboardFailure<std::string>(IoErrorCode::Io);
  if (size % sizeof(wchar_t) != 0) return ClipboardFailure<std::string>(IoErrorCode::InvalidEncoding);
  struct Unlock {
    HANDLE handle;
    void operator()(const wchar_t*) const noexcept { GlobalUnlock(handle); }
  };
  const std::unique_ptr<const wchar_t, Unlock> data(static_cast<const wchar_t*>(GlobalLock(handle)), Unlock{handle});
  if (!data) return ClipboardFailure<std::string>(IoErrorCode::Io);
  const std::wstring_view wide(data.get(), size / sizeof(wchar_t));
  const auto end = wide.find(L'\0');
  if (end == wide.npos) return ClipboardFailure<std::string>(IoErrorCode::InvalidEncoding);
  auto text = StrictWideToUtf8(wide.substr(0, end));
  if (!text) return ClipboardFailure<std::string>(IoErrorCode::InvalidEncoding);
  return IoResult<std::string>::Success(std::move(*text));
}

std::string Win32Html(std::string_view fragment) {
  constexpr std::string_view prefix = "<html><body><!--StartFragment-->";
  constexpr std::string_view suffix = "<!--EndFragment--></body></html>";
  std::string result = "Version:0.9\r\nStartHTML:0000000000\r\nEndHTML:0000000000\r\n"
                       "StartFragment:0000000000\r\nEndFragment:0000000000\r\n";
  const auto html_start = result.size();
  const auto fragment_start = html_start + prefix.size();
  const auto fragment_end = fragment_start + fragment.size();
  const auto set = [&](std::string_view name, std::size_t offset) {
    const auto digits = std::to_string(offset);
    result.replace(result.find(name) + name.size() + 10 - digits.size(), digits.size(), digits);
  };
  set("StartHTML:", html_start);
  set("EndHTML:", fragment_end + suffix.size());
  set("StartFragment:", fragment_start);
  set("EndFragment:", fragment_end);
  result += prefix;
  result += fragment;
  result += suffix;
  return result;
}

IoResult<std::string> ReadWin32Html(UINT format) {
  auto bytes = CopyFormat(format, clipboard_max_text_bytes + 1024);
  if (!bytes.Succeeded()) return IoResult<std::string>::Failure(std::move(bytes).Error());
  std::string_view html(reinterpret_cast<const char*>(bytes.Value().data()), bytes.Value().size());
  html = html.substr(0, html.find('\0'));
  const auto offset = [&](std::string_view field) -> std::optional<std::size_t> {
    const auto header = html.substr(0, 1024);
    const auto start = header.find(field);
    if (start == header.npos) return std::nullopt;
    std::size_t value = 0;
    const auto parsed = std::from_chars(header.data() + start + field.size(), header.data() + header.size(), value);
    return parsed.ec == std::errc{} ? std::optional(value) : std::nullopt;
  };
  const auto start = offset("StartFragment:");
  const auto end = offset("EndFragment:");
  if (start && end && *start <= *end && *end <= html.size()) {
    return IoResult<std::string>::Success(std::string(html.substr(*start, *end - *start)));
  }
  constexpr std::string_view marker = "<!--StartFragment-->";
  const auto marker_start = html.find(marker);
  const auto marker_end = html.find("<!--EndFragment-->");
  if (marker_start == html.npos || marker_end == html.npos || marker_end < marker_start + marker.size()) {
    return ClipboardFailure<std::string>(IoErrorCode::InvalidEncoding);
  }
  const auto fragment_start = marker_start + marker.size();
  return IoResult<std::string>::Success(std::string(html.substr(fragment_start, marker_end - fragment_start)));
}

IoResult<std::vector<std::wstring>> CapturePaths() {
  using Paths = IoResult<std::vector<std::wstring>>;
  if (!IsClipboardFormatAvailable(CF_HDROP)) {
    const UINT promise = RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW);
    const auto code = promise && IsClipboardFormatAvailable(promise) ? IoErrorCode::Unsupported : IoErrorCode::NotFound;
    return Paths::Failure({code, "HuxerUI clipboard has no supported Windows file list"});
  }
  const auto drop = static_cast<HDROP>(GetClipboardData(CF_HDROP));
  if (!drop) return Paths::Failure({IoErrorCode::Io, "HuxerUI could not read the Windows clipboard file list"});
  const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
  if (count == 0 || count > clipboard_max_files) {
    return Paths::Failure({count ? IoErrorCode::TooLarge : IoErrorCode::NotFound,
                           "HuxerUI clipboard has no supported Windows file list"});
  }
  std::vector<std::wstring> paths;
  paths.reserve(count);
  for (UINT index = 0; index < count; ++index) {
    const UINT length = DragQueryFileW(drop, index, nullptr, 0);
    if (length == 0 || length > 32767) {
      return Paths::Failure({IoErrorCode::Io, "HuxerUI clipboard contains an invalid Windows file path"});
    }
    std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
    if (DragQueryFileW(drop, index, path.data(), length + 1) != length) {
      return Paths::Failure({IoErrorCode::Io, "HuxerUI could not read a Windows clipboard file path"});
    }
    path.resize(length);
    paths.push_back(std::move(path));
  }
  return Paths::Success(std::move(paths));
}

Task<IoResult<std::vector<FileReference>>> RetainPaths(std::vector<std::wstring> paths) {
  co_return co_await RunWorker([paths = std::move(paths)] {
    std::vector<FileReference> files;
    files.reserve(paths.size());
    for (const auto& path : paths) {
      if (!std::filesystem::path(path).is_absolute()) {
        return ClipboardFailure<std::vector<FileReference>>(IoErrorCode::InvalidEncoding);
      }
      const DWORD attributes = GetFileAttributesW(path.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto code = GetLastError() == ERROR_ACCESS_DENIED ? IoErrorCode::PermissionDenied : IoErrorCode::Io;
        return ClipboardFailure<std::vector<FileReference>>(code);
      }
      auto file = MakeWin32FileReference(path, false, (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
      if (!file) return ClipboardFailure<std::vector<FileReference>>(IoErrorCode::Io);
      files.push_back(std::move(*file));
    }
    return IoResult<std::vector<FileReference>>::Success(std::move(files));
  });
}

bool AddFiles(ClipboardFormats& formats, const ClipboardFiles& content) {
  const auto files = ClipboardFilePaths(content);
  if (!files) return false;
  std::wstring paths;
  for (const auto& file : *files) {
    auto path = StrictUtf8ToWide(file.Path());
    if (!path || path->empty()) return false;
    std::ranges::replace(*path, L'/', L'\\');
    paths += *path;
    paths += L'\0';
  }
  paths += L'\0';
  DROPFILES header{};
  header.pFiles = sizeof(DROPFILES);
  header.fWide = TRUE;
  Bytes data(sizeof(header) + paths.size() * sizeof(wchar_t));
  std::memcpy(data.data(), &header, sizeof(header));
  std::memcpy(data.data() + sizeof(header), paths.data(), paths.size() * sizeof(wchar_t));
  const DWORD effect = DROPEFFECT_COPY;
  return AddFormat(formats, CF_HDROP, data) &&
      AddFormat(formats, RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), std::as_bytes(std::span(&effect, 1)));
}

ComPtr<IWICBitmapFrameDecode> DecodeImage(IWICImagingFactory& factory, std::span<const std::byte> bytes) {
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (bytes.empty() || bytes.size() > MAXDWORD || FAILED(factory.CreateStream(&stream)) ||
      FAILED(stream->InitializeFromMemory(
          reinterpret_cast<BYTE*>(const_cast<std::byte*>(bytes.data())), static_cast<DWORD>(bytes.size()))) ||
      FAILED(factory.CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame))) return {};
  return frame;
}

ComPtr<IWICImagingFactory> ImagingFactory() {
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
    return {};
  }
  return factory;
}

bool AddImage(ClipboardFormats& formats, const ImageAsset& image) {
  auto factory = ImagingFactory();
  if (!factory) return false;
  auto frame = DecodeImage(*factory.Get(), image.EncodedBytes());
  ComPtr<IWICFormatConverter> pixels;
  if (!frame || FAILED(factory->CreateFormatConverter(&pixels)) ||
      FAILED(pixels->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                               nullptr, 0.0, WICBitmapPaletteTypeCustom))) return false;
  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header);
  header.bV5Width = static_cast<LONG>(image.PixelWidth());
  header.bV5Height = -static_cast<LONG>(image.PixelHeight());
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5SizeImage = image.PixelWidth() * image.PixelHeight() * 4;
  header.bV5RedMask = 0x00FF0000;
  header.bV5GreenMask = 0x0000FF00;
  header.bV5BlueMask = 0x000000FF;
  header.bV5AlphaMask = 0xFF000000;
  header.bV5CSType = LCS_sRGB;
  header.bV5Intent = LCS_GM_IMAGES;
  Bytes dib(sizeof(header) + header.bV5SizeImage);
  std::memcpy(dib.data(), &header, sizeof(header));
  if (FAILED(pixels->CopyPixels(nullptr, image.PixelWidth() * 4, header.bV5SizeImage,
                                reinterpret_cast<BYTE*>(dib.data() + sizeof(header))))) return false;
  return AddFormat(formats, CF_DIBV5, dib) &&
      (image.Format() != ImageFormat::Png || AddFormat(formats, PngFormat(), image.EncodedBytes()));
}

IoResult<ImageAsset> DecodeDib(Bytes dib) {
  BITMAPINFOHEADER info{};
  if (dib.size() < sizeof(info)) return ClipboardFailure<ImageAsset>(IoErrorCode::InvalidEncoding);
  std::memcpy(&info, dib.data(), sizeof(info));
  if (info.biSize < sizeof(info) || info.biSize > dib.size() || info.biWidth <= 0 || info.biHeight == 0 ||
      info.biPlanes != 1 || (info.biCompression != BI_RGB && info.biCompression != BI_BITFIELDS) ||
      (info.biBitCount != 1 && info.biBitCount != 4 && info.biBitCount != 8 && info.biBitCount != 16 &&
       info.biBitCount != 24 && info.biBitCount != 32)) {
    return ClipboardFailure<ImageAsset>(IoErrorCode::Unsupported);
  }
  const auto height = static_cast<std::size_t>(info.biHeight < 0 ? -std::int64_t(info.biHeight) : info.biHeight);
  if (!ClipboardImageSizeAllowed(info.biWidth, height)) return ClipboardFailure<ImageAsset>(IoErrorCode::TooLarge);
  const std::size_t masks = info.biSize == sizeof(info) && info.biCompression == BI_BITFIELDS ? 12 : 0;
  const std::size_t palette = info.biClrUsed ? info.biClrUsed : info.biBitCount <= 8 ? 1U << info.biBitCount : 0U;
  if (dib.size() - info.biSize < masks || palette > (dib.size() - info.biSize - masks) / 4) {
    return ClipboardFailure<ImageAsset>(IoErrorCode::InvalidEncoding);
  }
  const std::size_t pixels = info.biSize + masks + palette * 4;
  const auto stride = (static_cast<std::size_t>(info.biWidth) * info.biBitCount + 31) / 32 * 4;
  if (stride > (dib.size() - pixels) / height) return ClipboardFailure<ImageAsset>(IoErrorCode::InvalidEncoding);

  BITMAPFILEHEADER file{};
  file.bfType = 0x4D42;
  file.bfSize = static_cast<DWORD>(sizeof(file) + dib.size());
  file.bfOffBits = static_cast<DWORD>(sizeof(file) + pixels);
  dib.insert(dib.begin(), reinterpret_cast<const std::byte*>(&file),
             reinterpret_cast<const std::byte*>(&file) + sizeof(file));
  auto factory = ImagingFactory();
  if (!factory) return ClipboardFailure<ImageAsset>(IoErrorCode::Io);
  auto decoded = DecodeImage(*factory.Get(), dib);
  if (!decoded) return ClipboardFailure<ImageAsset>(IoErrorCode::InvalidEncoding);
  ComPtr<IStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
      FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
      FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
      FAILED(frame->WriteSource(decoded.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
    return ClipboardFailure<ImageAsset>(IoErrorCode::Io);
  }
  STATSTG stat{};
  if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) return ClipboardFailure<ImageAsset>(IoErrorCode::Io);
  if (stat.cbSize.QuadPart > clipboard_max_image_bytes) return ClipboardFailure<ImageAsset>(IoErrorCode::TooLarge);
  Bytes png(static_cast<std::size_t>(stat.cbSize.QuadPart));
  ULONG read = 0;
  if (FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr)) ||
      FAILED(stream->Read(png.data(), static_cast<ULONG>(png.size()), &read)) || read != png.size()) {
    return ClipboardFailure<ImageAsset>(IoErrorCode::Io);
  }
  return ClipboardImage(std::move(png));
}

Task<IoResult<ImageAsset>> DecodeDibAsync(Bytes bytes) {
  co_return co_await RunWorker([bytes = std::move(bytes)]() mutable {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) return ClipboardFailure<ImageAsset>(IoErrorCode::Io);
    struct Apartment {
      HRESULT initialized;
      ~Apartment() { if (SUCCEEDED(initialized)) CoUninitialize(); }
    } apartment{initialized};
    return DecodeDib(std::move(bytes));
  });
}

UINT Win32CustomClipboardFormat(std::string_view mime) {
  std::wstring name = L"HuxerUI MIME v1: ";
  name.append(mime.begin(), mime.end());
  return RegisterClipboardFormatW(name.c_str());
}

bool PublishWin32Clipboard(HWND window, ClipboardFormats formats) {
  ClipboardAccess access(window);
  if (!access || !EmptyClipboard()) return false;
  for (auto& [format, block] : formats) {
    if (!SetClipboardData(format, block.get())) {
      EmptyClipboard();
      return false;
    }
    block.release();
  }
  return true;
}

bool WriteWin32ClipboardItem(HWND window, const ClipboardItem& item) {
  ClipboardFormats formats;
  for (const auto& [mime, bytes] : item.custom_formats) {
    // GlobalSize may include padding. The registered format carries the logical byte count.
    const auto size = static_cast<std::uint32_t>(bytes.size());
    Bytes storage(sizeof(size) + bytes.size());
    std::memcpy(storage.data(), &size, sizeof(size));
    if (!bytes.empty()) std::memcpy(storage.data() + sizeof(size), bytes.data(), bytes.size());
    if (!AddFormat(formats, Win32CustomClipboardFormat(mime), storage)) return false;
  }
  if (item.html) {
    const auto html = Win32Html(*item.html);
    if (!AddFormat(formats, HtmlFormat(), std::as_bytes(std::span(html.c_str(), html.size() + 1)))) return false;
  }
  if (item.image && !AddImage(formats, *item.image)) return false;
  if (item.text && !AddText(formats, *item.text)) return false;
  return PublishWin32Clipboard(window, std::move(formats));
}

IoResult<Bytes> ReadWin32CustomClipboard(UINT format, std::size_t limit) {
  constexpr auto header_size = sizeof(std::uint32_t);
  if (!format) return ClipboardFailure<Bytes>(IoErrorCode::Io);
  if (!IsClipboardFormatAvailable(format)) return ClipboardFailure<Bytes>(IoErrorCode::NotFound);
  auto captured = CopyFormat(format, limit + header_size + 4096);
  if (!captured.Succeeded()) return captured;
  auto bytes = std::move(captured).Value();
  if (bytes.size() < header_size) return ClipboardFailure<Bytes>(IoErrorCode::Io);
  std::uint32_t size = 0;
  std::memcpy(&size, bytes.data(), header_size);
  if (size > limit) return ClipboardFailure<Bytes>(IoErrorCode::TooLarge);
  if (size > bytes.size() - header_size) return ClipboardFailure<Bytes>(IoErrorCode::Io);
  bytes.erase(bytes.begin(), bytes.begin() + header_size);
  bytes.resize(size);
  return IoResult<Bytes>::Success(std::move(bytes));
}

Task<IoResult<ImageAsset>> ReadWin32ClipboardImage() {
  const UINT png = PngFormat();
  if (png && IsClipboardFormatAvailable(png)) {
    auto bytes = CopyFormat(png, clipboard_max_image_bytes);
    if (!bytes.Succeeded()) return ClipboardResult(IoResult<ImageAsset>::Failure(std::move(bytes).Error()));
    return ClipboardResult(ClipboardImage(std::move(bytes).Value()));
  }
  const UINT format = IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : CF_DIB;
  if (!IsClipboardFormatAvailable(format)) return ClipboardResult(ClipboardFailure<ImageAsset>(IoErrorCode::NotFound));
  auto bytes = CopyFormat(format, clipboard_max_image_pixels * 4 + 64 * 1024);
  if (!bytes.Succeeded()) return ClipboardResult(IoResult<ImageAsset>::Failure(std::move(bytes).Error()));
  return DecodeDibAsync(std::move(bytes).Value());
}

Task<IoResult<ClipboardItem>> ReadWin32ClipboardItem(HWND window, const ClipboardReadOptions& options) {
  ClipboardAccess access(window);
  if (!access) return ClipboardResult(ClipboardFailure(IoErrorCode::Io));
  ClipboardItemRead item;
  if (options.text) item.SetText(&ClipboardItem::text, ReadUnicodeText());
  if (options.html) {
    const auto format = HtmlFormat();
    if (format && IsClipboardFormatAvailable(format)) item.SetText(&ClipboardItem::html, ReadWin32Html(format));
  }
  for (const auto& mime : options.custom_mime_types) {
    item.SetCustom(mime, ReadWin32CustomClipboard(Win32CustomClipboardFormat(mime), item.RemainingCustomBytes()));
  }
  if (options.image) return FinishClipboardItemRead(std::move(item), ReadWin32ClipboardImage());
  return ClipboardResult(std::move(item).Finish());
}

} // namespace

class WindowsUiWindow;

/// Owns process services and a hidden facilities HWND independently of visible WindowsUiWindow attachments.
/// Native facilities are prepared before shared startup and remain alive until Runtime::Retire completes.
class WindowsUiWindow;

class WindowsRuntime final : public huxerui::Runtime, public PlatformResources, public PlatformClipboard {
public:
  WindowsRuntime(Win32UiThreadDispatcher& dispatcher, std::shared_ptr<LocalNotificationTransport> notifications,
                 Win32WindowReady on_window_ready)
      : Runtime(dispatcher.Bind()), dispatcher_(dispatcher), on_window_ready_(std::move(on_window_ready)),
        notifications_(std::move(notifications)) {
    win32_api_.ConfigureProcessDpiAwareness();
    display_mappings_ = QueryWin32DisplayMappings(win32_api_);
    window_class_ = Win32ApplicationWindowClassName();
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = WindowProcedure;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = window_class_.c_str();
    if (!RegisterClassW(&window_class)) {
      throw std::runtime_error("HuxerUI could not register its application facilities window");
    }
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, window_class_.c_str(), L"", WS_POPUP,
                              0, 0, 0, 0, nullptr, nullptr, window_class.hInstance, this);
    if (!window_) {
      UnregisterClassW(window_class_.c_str(), window_class.hInstance);
      throw std::runtime_error("HuxerUI could not create its application facilities window");
    }
  }

  ~WindowsRuntime() override {
    Retire();
    vsync_pacer_.Shutdown();
    if (system_tray_) {
      system_tray_->SetWindow(nullptr);
    }
    DestroyWindow(window_);
    if (ui_class_registered_) UnregisterClassW(ui_window_class_.c_str(), GetModuleHandleW(nullptr));
    UnregisterClassW(window_class_.c_str(), GetModuleHandleW(nullptr));
    if (window_icon_ != nullptr) {
      DestroyIcon(window_icon_);
      window_icon_ = nullptr;
    }
    if (window_small_icon_ != nullptr) {
      DestroyIcon(window_small_icon_);
      window_small_icon_ = nullptr;
    }
  }

  bool SupportsMultipleWindows() const noexcept override { return true; }

  WindowCapabilities QueryWindowSupport() const noexcept override {
#if defined(HUXERUI_WINDOWS_7_COMPAT)
    const HMODULE composition = LoadLibraryW(L"dcomp.dll");
    const bool transparent_background = composition && GetProcAddress(composition, "DCompositionCreateDevice");
    if (composition) FreeLibrary(composition);
#else
    constexpr bool transparent_background = true;
#endif
    return {
        .transparent_background = transparent_background,
        .always_on_top = true,
        .non_activating = true,
        .pointer_pass_through = true,
        .resize_control = true,
        .position_control = true,
    };
  }

  const std::vector<Win32DisplayMapping>& DisplayMappings() const noexcept {
    return display_mappings_;
  }

  std::vector<DisplayInfo> QueryDisplays() const override {
    std::vector<DisplayInfo> displays;
    displays.reserve(display_mappings_.size());
    for (const Win32DisplayMapping& mapping : display_mappings_) {
      displays.push_back(mapping.logical);
    }
    return displays;
  }

  void RegisterUiWindow(WindowsUiWindow* window) {
    if (window != nullptr && std::find(live_windows_.begin(), live_windows_.end(), window) == live_windows_.end()) {
      live_windows_.push_back(window);
    }
  }

  void UnregisterUiWindow(WindowsUiWindow* window) noexcept {
    std::erase(live_windows_, window);
  }

  Win32VsyncPacer& VsyncPacer() noexcept {
    return vsync_pacer_;
  }

  void RefreshDisplays();

  std::unique_ptr<UiWindow> CreateUiWindow(ViewFactory content, const WindowOptions& options) override;

  int Run();

  void ReportFailure(std::exception_ptr failure) {
    if (!failure_) failure_ = std::move(failure);
    RequestShutdown();
  }

  /// Starts shared services after the facilities HWND and dispatcher are available.
  /// @param application Declaration retained by the application runner for this Runtime's lifetime.
  /// @param activation Initial native activation delivered after application hooks, on the application thread.
  void Start(const Application& application, ApplicationActivation activation) {
    single_instance_ = application.options.single_instance;
    InitializeApplication(application, std::move(activation));
  }

  /// Aggregates visible, non-minimized process windows, including windows created outside HuxerUI.
  /// The facilities tool window is excluded; call on the Win32 application thread after native state changes.
  void UpdateLifecycleState() {
    if (!IsInitialized()) return;
    ApplicationLifecycleState lifecycle = ApplicationLifecycleState::Background;
    EnumWindows([](HWND window, LPARAM parameter) -> BOOL {
      DWORD process = 0;
      GetWindowThreadProcessId(window, &process);
      if (process != GetCurrentProcessId() || !IsWindowVisible(window) || IsIconic(window) ||
          (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) return TRUE;
      auto& state = *reinterpret_cast<ApplicationLifecycleState*>(parameter);
      if (window == GetForegroundWindow()) {
        state = ApplicationLifecycleState::Active;
        return FALSE;
      }
      state = ApplicationLifecycleState::Inactive;
      return TRUE;
    }, reinterpret_cast<LPARAM>(&lifecycle));
    Runtime::UpdateApplicationLifecycleState(lifecycle);
  }

  PlatformClipboard* Clipboard() noexcept override {
    return this;
  }

  PlatformResources* Resources() noexcept override {
    return this;
  }

  std::optional<AppDirectories> CreateAppDirectories() override {
    return CreateWin32AppDirectories();
  }

  /// Pushes the registered application icons onto a window, so every window created from the
  /// shared class still carries the loaded icons.
  void ApplyWindowIcons(HWND window) const {
    if (window_icon_ != nullptr) {
      SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(window_icon_));
    }
    if (window_small_icon_ != nullptr) {
      SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(window_small_icon_));
    }
  }


  std::shared_ptr<HttpTransport> CreateHttpTransport() override {
    return CreateWin32HttpTransport();
  }

  std::shared_ptr<PermissionTransport> CreatePermissionTransport() override {
    return CreateWin32PermissionTransport();
  }

  std::shared_ptr<LocalNotificationTransport> CreateLocalNotificationTransport() override { return notifications_; }

  std::shared_ptr<SystemTaskTransport> CreateSystemTaskTransport() override {
    return std::make_shared<ProcessLocalSystemTasks>();
  }

  std::shared_ptr<ExternalOpenTransport> CreateExternalOpenTransport() override {
    return CreateWin32ExternalOpenTransport();
  }

  std::shared_ptr<GlobalShortcutTransport> CreateGlobalShortcutTransport() override {
    return CreateWin32GlobalShortcutTransport();
  }

  std::shared_ptr<SystemTrayTransport> CreateSystemTrayTransport() override {
    if (!system_tray_) {
      system_tray_ = std::make_shared<Win32SystemTrayTransport>();
      system_tray_->SetWindow(window_);
    }
    return system_tray_;
  }

  std::optional<ProcessMetrics> QueryProcessMetrics() noexcept override {
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == FALSE) {
      return std::nullopt;
    }
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) == FALSE) {
      return std::nullopt;
    }
    SYSTEM_INFO system_info{};
    GetSystemInfo(&system_info);
    return ProcessMetrics{
        .cpu_time_seconds = FileTimeSeconds(kernel) + FileTimeSeconds(user),
        .memory_usage_bytes = static_cast<std::uint64_t>(counters.WorkingSetSize),
        .processor_count = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(system_info.dwNumberOfProcessors)),
    };
  }

  ResourceConfiguration Configuration() const override {
    wchar_t locale_name[LOCALE_NAME_MAX_LENGTH]{};
    Locale locale = Locale::Default();
    if (GetUserDefaultLocaleName(locale_name, static_cast<int>(std::size(locale_name))) > 0) {
      locale = Locale::FromLanguageTag(WideToUtf8(locale_name));
    }
    const UINT dpi = win32_api_.SystemDpi();
    return {std::move(locale), static_cast<float>(dpi) / kDipsPerInch};
  }

  std::optional<InputStream> OpenRead(std::string_view package_path) override {
    if (!IsValidResourcePackagePath(package_path)) {
      throw std::logic_error("HuxerUI Windows resource path is invalid");
    }
    std::wstring executable_path(32768, L'\0');
    const DWORD length =
        GetModuleFileNameW(nullptr, executable_path.data(), static_cast<DWORD>(executable_path.size()));
    if (length == 0 || length >= executable_path.size()) {
      throw std::logic_error("HuxerUI Windows executable path could not be resolved");
    }
    executable_path.resize(length);
    std::filesystem::path resource_root(executable_path);
    resource_root.replace_extension(L".resources");
    const std::wstring wide_package_path = Utf8ToWide(package_path);
    if (wide_package_path.empty()) {
      throw std::logic_error("HuxerUI Windows resource path is not valid UTF-8");
    }
    const std::filesystem::path path = resource_root / std::filesystem::path(wide_package_path);
    return OpenPackageFile(path);
  }

  std::optional<std::string> ReadText() override {
    ClipboardAccess access(window_);
    if (!access) return std::nullopt;
    auto text = ReadUnicodeText();
    if (!text.Succeeded()) return std::nullopt;
    return std::move(text).Value();
  }

  bool WriteText(std::string_view text) override {
    ClipboardFormats formats;
    if (!AddText(formats, text) || !PublishWin32Clipboard(window_, std::move(formats))) return false;
    clipboard_references_.clear();
    return true;
  }

  bool WriteItem(ClipboardItem item) override {
    if (!WriteWin32ClipboardItem(window_, item)) return false;
    clipboard_references_.clear();
    return true;
  }

  Task<IoResult<ClipboardItem>> ReadItemAsync(ClipboardReadOptions options) override {
    return ReadWin32ClipboardItem(window_, options);
  }

  bool WriteFiles(ClipboardFiles files) override {
    ClipboardFormats formats;
    if (!AddFiles(formats, files) || !PublishWin32Clipboard(window_, std::move(formats))) return false;
    clipboard_references_.clear();
    if (auto* references = std::get_if<std::vector<FileReference>>(&files)) {
      clipboard_references_ = std::move(*references);
    }
    return true;
  }

  Task<IoResult<std::vector<FileReference>>> ReadFilesAsync() override {
    using Files = std::vector<FileReference>;
    ClipboardAccess access(window_);
    if (!access) return ClipboardResult(ClipboardFailure<Files>(IoErrorCode::Io));
    auto paths = CapturePaths();
    if (!paths.Succeeded()) return ClipboardResult(IoResult<Files>::Failure(std::move(paths).Error()));
    return RetainPaths(std::move(paths).Value());
  }

  bool MayHaveText() const noexcept override {
    return window_ && IsClipboardFormatAvailable(CF_UNICODETEXT);
  }

protected:
  void OnRuntimeStopped() override { PostQuitMessage(0); }

private:
  static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM w_param, LPARAM l_param) {
    auto* runtime = reinterpret_cast<WindowsRuntime*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      runtime = static_cast<WindowsRuntime*>(reinterpret_cast<CREATESTRUCTW*>(l_param)->lpCreateParams);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(runtime));
    }
    if (runtime) {
      if (message == WM_DESTROYCLIPBOARD) {
        runtime->clipboard_references_.clear();
        return 0;
      }
      if (message == WM_COPYDATA && runtime->IsInitialized()) {
        const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(l_param);
        if (data == nullptr || data->dwData != win32_application_activation_data_id || data->lpData == nullptr ||
            data->cbData % sizeof(wchar_t) != 0 ||
            data->cbData / sizeof(wchar_t) > win32_application_activation_max_characters) {
          return FALSE;
        }
        const auto* characters = static_cast<const wchar_t*>(data->lpData);
        const std::span<const wchar_t> payload(characters, data->cbData / sizeof(wchar_t));
        std::optional<ApplicationActivation> activation =
            DecodeWin32ApplicationActivation(payload, runtime->single_instance_);
        if (!activation.has_value()) return FALSE;
        try {
          runtime->HandleApplicationActivation(std::move(*activation));
          return TRUE;
        } catch (...) {
          runtime->ReportFailure(std::current_exception());
          return FALSE;
        }
      }
      if (runtime->system_tray_) {
        if (const auto handled = runtime->system_tray_->HandleMessage(message, w_param, l_param)) {
          return *handled;
        }
      }
      if (message == WM_SETTINGCHANGE && runtime->IsInitialized()) {
        runtime->UpdateResourceConfiguration(runtime->Configuration());
        runtime->RefreshDisplays();
      }
      if (message == WM_DISPLAYCHANGE && runtime->IsInitialized()) {
        runtime->RefreshDisplays();
      }
    }
    return DefWindowProcW(window, message, w_param, l_param);
  }

  Win32UiThreadDispatcher& dispatcher_;
  Win32WindowReady on_window_ready_;
  std::exception_ptr failure_;
  const std::wstring ui_window_class_ = Win32ApplicationWindowClassName() + L".Ui";
  bool ui_class_registered_ = false;
  HICON window_icon_ = nullptr;
  HICON window_small_icon_ = nullptr;
  HWND window_ = nullptr;
  std::vector<FileReference> clipboard_references_;
  std::wstring window_class_;
  Win32Api win32_api_;
  std::vector<Win32DisplayMapping> display_mappings_;
  std::vector<WindowsUiWindow*> live_windows_;
  Win32VsyncPacer vsync_pacer_{kVsyncMessage};
  std::shared_ptr<Win32SystemTrayTransport> system_tray_;
  std::shared_ptr<LocalNotificationTransport> notifications_;
  bool single_instance_ = false;
};

/// Owns one visible Win32 window, its rendering/text facilities, and the shared UiWindow state.
class WindowsUiWindow final : public huxerui::UiWindow {
public:
  WindowsUiWindow(Win32UiThreadDispatcher& ui_dispatcher, std::wstring window_class_name)
      : ui_dispatcher_(ui_dispatcher), window_class_name_(std::move(window_class_name)) {
    win32_api_.ConfigureProcessDpiAwareness();
  }

  ~WindowsUiWindow() override { Retire(); Cleanup(); }

  using UiWindow::IsInitialized;

  void Initialize(Runtime& application, ViewFactory content, const WindowOptions& options) {
    renderer_.Initialize(options.transparent_background);
    instance_ = GetModuleHandleW(nullptr);
    CreateApplicationWindow(application, std::move(content), options);
    const auto execution = InternalAccess::WindowExecution(*this);
    system_theme_.Observe([dispatch = ui_dispatcher_.Bind(), ui = execution->ui] {
      dispatch([ui] {
        if (const auto state = ui.lock(); state && state->ui_window) {
          auto* window = static_cast<WindowsUiWindow*>(state->ui_window);
          if (window->IsInitialized()) {
            window->UpdateSystemThemeBrightness(window->QuerySystemThemeBrightness());
          }
        }
      });
    });
    UpdateSystemThemeBrightness(QuerySystemThemeBrightness());
    UiWindow::UpdateResourceConfiguration(Configuration());
    UpdateRuntimeViewport();
    UpdateWindowMaximized(!windowed_placement_.has_value() && IsZoomed(window_) != FALSE);
    UpdateWindowMinimized(IsIconic(window_) != FALSE);
    SyncWindowPosition();
    SyncWindowDisplay(true);
    static_cast<WindowsRuntime&>(application).RegisterUiWindow(this);
    registered_runtime_ = &static_cast<WindowsRuntime&>(application);
    RequestFrameAt(Now());
  }

  void FinishInitialization() {
    if (initialization_failure_) std::rethrow_exception(initialization_failure_);
    initializing_ = false;
  }

  ThemeBrightness QuerySystemThemeBrightness() const override { return system_theme_.Query(); }

  HWND Window() const noexcept { return window_; }
  HWND BorrowNativeWindow() const noexcept { return IsInitialized() ? window_ : nullptr; }

  static void Dispatch(MSG& message, const std::wstring& window_class) {
    HWND root = GetAncestor(message.hwnd, GA_ROOT);
    wchar_t name[256]{};
    GetClassNameW(root, name, static_cast<int>(std::size(name)));
    auto* ui = window_class == name ?
        reinterpret_cast<WindowsUiWindow*>(GetWindowLongPtrW(root, GWLP_USERDATA)) : nullptr;
    ExecutionGuard guard(ui ? InternalAccess::WindowExecution(*ui) : nullptr);
    if (ui && ui->IsInitialized() && ui->platform_views_->HandleFocusTraversal(message)) {
      ui->platform_views_->SynchronizeFocus(GetFocus());
      return;
    }
    if (ui == nullptr || message.hwnd != root || !ui->IsInitialized() ||
        (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN)) {
      TranslateMessage(&message);
    }
    DispatchMessageW(&message);
    if (ui && ui->IsInitialized()) ui->platform_views_->SynchronizeFocus(GetFocus());
  }

  static void RegisterWindowClass(const std::wstring& name, HICON icon, HICON small_icon) {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    window_class.lpfnWndProc = WindowProcedure;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.lpszClassName = name.c_str();
    window_class.hIcon = icon;
    window_class.hIconSm = small_icon;
    if (!RegisterClassExW(&window_class)) {
      throw std::runtime_error("HuxerUI could not register its Windows window class");
    }
  }

  void RequestFrameAt(double deadline) override {
    if (const std::optional<double> scheduled = frame_coordinator_.Request(deadline, Now(), window_ != nullptr)) {
      ScheduleFrame(*scheduled, false);
    }
  }

  void CancelFrameTimer() noexcept {
    if (timer_armed_ && window_ != nullptr) {
      KillTimer(window_, kFrameTimer);
    }
    timer_armed_ = false;
    timer_deadline_.reset();
  }

  void CancelVsyncRequest() noexcept {
    ++vsync_generation_;
    if (vsync_requested_ && registered_runtime_ != nullptr && window_ != nullptr) {
      registered_runtime_->VsyncPacer().Cancel(window_);
    }
    vsync_requested_ = false;
  }

  void ScheduleFrame(double deadline, bool pace_to_vsync = false) {
    if (polling_direct_manipulation_) {
      return;
    }
    const double now = Now();
    const double delay_seconds = std::max(0.0, deadline - now);
    if (delay_seconds <= 0.0) {
      CancelFrameTimer();
      if (render_message_posted_) {
        return;
      }
      const bool can_pace = registered_runtime_ != nullptr && window_ != nullptr;
      const bool recent_commit =
          can_pace && last_frame_commit_time_.has_value() &&
          (now - *last_frame_commit_time_) < (registered_runtime_->VsyncPacer().RefreshIntervalSeconds() * 0.5);
      if (can_pace && (pace_to_vsync || vsync_requested_ || recent_commit)) {
        if (!vsync_requested_) {
          const WPARAM token = ++vsync_generation_;
          vsync_requested_ = true;
          registered_runtime_->VsyncPacer().Request(window_, token, last_frame_commit_time_);
        }
        return;
      }
      if (window_ != nullptr) {
        render_message_posted_ = PostMessageW(window_, kRenderMessage, 0, 0) != FALSE;
      }
      return;
    }

    if (render_message_posted_ || vsync_requested_) {
      return;
    }
    if (timer_armed_ && timer_deadline_.has_value() && *timer_deadline_ <= deadline) {
      return;
    }
    CancelFrameTimer();
    const double milliseconds = std::ceil(delay_seconds * 1000.0);
    const double bounded = std::clamp(milliseconds, 1.0, static_cast<double>(std::numeric_limits<UINT>::max()));
    timer_armed_ = SetTimer(window_, kFrameTimer, static_cast<UINT>(bounded), nullptr) != 0;
    if (timer_armed_) {
      timer_deadline_ = deadline;
    } else if (!render_message_posted_) {
      render_message_posted_ = PostMessageW(window_, kRenderMessage, 0, 0) != FALSE;
    }
  }

  double Now() const noexcept override {
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
  }

  void SetPointerCursor(PointerCursorKind kind) override {
    pointer_cursor_kind_ = kind;
    if (mouse_tracking_area_ == MouseTrackingArea::Client) {
      ApplyPointerCursor();
    }
  }

  bool BeginApplicationDrag(std::shared_ptr<WindowDrag> drag) override {
    if (!window_ || !file_drop_ || pending_drag_ || transport_drag_) return false;
    if (!PostMessageW(window_, kApplicationDragMessage, 0, 0)) return false;
    pending_drag_ = std::move(drag);
    return true;
  }

  FontMetrics Metrics(const Font& font) override {
    return renderer_.Metrics(font);
  }

  TextRunMetrics MeasureRun(std::string_view text, const TextStyle& style, const TextShapingOptions& options) override {
    return renderer_.MeasureRun(text, style, options);
  }

  Result<Bitmap, SnapshotError> CaptureClientFrame(const RenderFrame& frame, Size, float scale) override {
    using Capture = Result<Bitmap, SnapshotError>;
    if (capture_revision_ != frame.revision || !frame_coordinator_.CanReadPaintedFrame() || scale != DpiScale()) {
      return Capture::Failure(SnapshotError::Unavailable);
    }
    if (RenderSceneHasPlatformViews(frame.scene.root)) return Capture::Failure(SnapshotError::UnsupportedContent);
    auto bitmap = renderer_.ReadScene(scale);
    return bitmap.HasValue() ? Capture::Success(std::move(bitmap)) : Capture::Failure(SnapshotError::BackendFailure);
  }

  TextLayoutMetrics MeasureText(const huxerui::AttributedText& text, const TextStyle& style, float max_width,
      const TextLayoutOptions& options) override {
    return renderer_.MeasureText(text, style, max_width, options);
  }

  std::unique_ptr<TextLayoutBackend> CreatePlatformTextLayout(
      const huxerui::AttributedText& text, const TextStyle& style,
      float max_width, const TextLayoutOptions& options) override {
    return renderer_.CreatePlatformTextLayout(text, style, max_width, options);
  }

  PlatformTextInput* TextInput() noexcept override {
    return &text_input_;
  }

  std::shared_ptr<FilePickerTransport> CreateFilePickerTransport() override {
    return CreateWin32FilePickerTransport([this] { return window_; }, ui_dispatcher_.Bind());
  }

  void RequestWindowCommand(WindowCommand command) override {
    if (window_ == nullptr) {
      return;
    }
    PostMessageW(window_, kWindowCommandMessage, static_cast<WPARAM>(command), 0);
  }

  WindowNativeCapabilities NativeWindowCapabilities() const override {
    return {.transparent_surface = true, .utility_presentation = true,
            .geometry = true, .native_move = true};
  }

  WindowRequestResult RequestWindowMove() override {
    if (input_blocked_ || windowed_placement_) return WindowRequestResult::Rejected;
    // SC_MOVE is queued so native capture cancellation cannot dismantle an in-flight gesture callback.
    return PostMessageW(window_, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0)
               ? WindowRequestResult::Submitted : WindowRequestResult::Rejected;
  }

  std::optional<Rect> WindowWorkArea() const override {
    MONITORINFO monitor{sizeof(MONITORINFO)};
    if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) return std::nullopt;
    const float scale = DpiScale();
    return Rect{monitor.rcWork.left / scale, monitor.rcWork.top / scale,
                (monitor.rcWork.right - monitor.rcWork.left) / scale,
                (monitor.rcWork.bottom - monitor.rcWork.top) / scale};
  }

  void ApplyWindowOwnership(UiWindow* owner) override {
    if (window_ == nullptr) {
      return;
    }
    HWND owner_window = nullptr;
    if (owner != nullptr) {
      owner_window = static_cast<WindowsUiWindow*>(owner)->window_;
    }
    static_cast<void>(
        SetWindowLongPtrW(window_, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(owner_window))
    );
  }

  void ApplyWindowModalState(bool modal, bool blocked) override {
    static_cast<void>(modal);
    if (window_ == nullptr || blocked == input_blocked_) {
      return;
    }
    if (blocked) {
      CancelTouchpadScroll(true);
      enabled_before_input_block_ = IsWindowEnabled(window_) != FALSE;
      if (enabled_before_input_block_) {
        static_cast<void>(EnableWindow(window_, FALSE));
      }
      input_blocked_ = true;
      return;
    }
    if (enabled_before_input_block_) {
      static_cast<void>(EnableWindow(window_, TRUE));
    }
    enabled_before_input_block_ = true;
    input_blocked_ = false;
  }

  bool SetWindowAlwaysOnTop(bool enabled) override {
    return window_ && SetWindowPos(window_, enabled ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }

  bool SetWindowPointerPassThrough(bool enabled) override {
    if (!window_ || (enabled && transport_drag_)) return false;
    const LONG_PTR previous = GetWindowLongPtrW(window_, GWL_EXSTYLE);
    const auto flags = static_cast<LONG_PTR>(pointer_pass_through_style);
    const LONG_PTR style = enabled ? previous | flags : previous & ~flags;
    if (style == previous) return true;
    if (!SetWindowStyle(style, GWL_EXSTYLE)) return false;

    // The layered input style can use full opacity with either of the renderer's swap chains.
    constexpr UINT frame_change = SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER;
    if ((enabled && !SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA)) ||
        !SetWindowPos(window_, nullptr, 0, 0, 0, 0, frame_change)) {
      HUXERUI_DISCARD(SetWindowStyle(previous, GWL_EXSTYLE));
      if (!enabled) HUXERUI_DISCARD(SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA));
      return false;
    }
    if (enabled) CancelPointer();
    return true;
  }

  void RequestFullscreen(bool fullscreen) override {
    if (window_ != nullptr) PostMessageW(window_, kFullscreenMessage, fullscreen, 0);
  }

  bool SetWindowTitle(std::string_view title) override {
    if (window_ == nullptr) return false;
    return SetWindowTextW(window_, Utf8ToWide(title).c_str()) != FALSE;
  }

  bool SetWindowClientSize(Size size) override {
    if (window_ == nullptr || IsZoomed(window_) || IsIconic(window_) || windowed_placement_.has_value()) {
      return false;
    }
    const float scale = DpiScale();
    RECT frame{
        0,
        0,
        std::max(1L, static_cast<LONG>(std::lround(static_cast<double>(size.width) * scale))),
        std::max(1L, static_cast<LONG>(std::lround(static_cast<double>(size.height) * scale))),
    };
    if (!custom_chrome_ && !borderless_ &&
        !win32_api_.AdjustWindowRectForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_STYLE)), FALSE,
                                           static_cast<DWORD>(GetWindowLongPtrW(window_, GWL_EXSTYLE)),
                                           static_cast<UINT>(std::max(dpi_, 1.0F)))) {
      return false;
    }
    return SetWindowPos(window_, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
  }

  bool SetWindowMinimumSize(std::optional<Size> size) override {
    if (window_ == nullptr) return false;
    minimum_size_ = size;
    EnforceCurrentSizeLimits();
    return true;
  }

  bool SetWindowMaximumSize(std::optional<Size> size) override {
    if (window_ == nullptr) return false;
    maximum_size_ = size;
    EnforceCurrentSizeLimits();
    return true;
  }

  bool SetWindowResizable(bool resizable) override {
    if (window_ == nullptr) return false;
    resizable_ = resizable;
    constexpr LONG_PTR resize_flags = WS_THICKFRAME | WS_MAXIMIZEBOX;
    if (windowed_placement_.has_value()) {
      if (resizable) {
        windowed_placement_->style |= resize_flags;
      } else {
        windowed_placement_->style &= ~resize_flags;
      }
      return true;
    }
    const LONG_PTR current_style = GetWindowLongPtrW(window_, GWL_STYLE);
    const LONG_PTR updated_style = resizable ? (current_style | resize_flags) : (current_style & ~resize_flags);
    if (updated_style != current_style) {
      if (!SetWindowStyle(updated_style)) return false;
      constexpr UINT frame_change = SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE;
      if (!SetWindowPos(window_, nullptr, 0, 0, 0, 0, frame_change)) {
        HUXERUI_DISCARD(SetWindowStyle(current_style));
        return false;
      }
    }
    return true;
  }

  bool SetWindowPosition(Point position) override {
    if (window_ == nullptr || IsZoomed(window_) || IsIconic(window_) || windowed_placement_.has_value()) {
      return false;
    }
    const auto& mappings = static_cast<WindowsRuntime&>(ApplicationRuntime()).DisplayMappings();
    const POINT physical = Win32LogicalPointToPhysical(position, mappings);
    return SetWindowPos(window_, nullptr, physical.x, physical.y, 0, 0,
                        SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
  }

  bool CenterWindow() override {
    if (window_ == nullptr || IsZoomed(window_) || IsIconic(window_) || windowed_placement_.has_value()) {
      return false;
    }
    RECT window_rect{};
    if (!GetWindowRect(window_, &window_rect)) return false;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
      return false;
    }
    const LONG width = window_rect.right - window_rect.left;
    const LONG height = window_rect.bottom - window_rect.top;
    const LONG x = monitor.rcWork.left + ((monitor.rcWork.right - monitor.rcWork.left) - width) / 2;
    const LONG y = monitor.rcWork.top + ((monitor.rcWork.bottom - monitor.rcWork.top) - height) / 2;
    return SetWindowPos(window_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE;
  }

  void SyncWindowPosition() {
    if (!IsInitialized() || window_ == nullptr || IsIconic(window_)) {
      return;
    }
    RECT window_rect{};
    if (GetWindowRect(window_, &window_rect)) {
      const auto& mappings = static_cast<WindowsRuntime&>(ApplicationRuntime()).DisplayMappings();
      UiWindow::UpdateWindowPosition(Win32PhysicalPointToLogical({window_rect.left, window_rect.top}, mappings));
    }
  }

  void SyncWindowDisplay(bool force = false) {
    if (!IsInitialized() || window_ == nullptr) {
      return;
    }
    const HMONITOR monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
    if (!force && monitor == current_monitor_) {
      return;
    }
    current_monitor_ = monitor;
    const auto& mappings = static_cast<WindowsRuntime&>(ApplicationRuntime()).DisplayMappings();
    std::optional<DisplayInfo> current_display;
    if (monitor != nullptr) {
      MONITORINFOEXW info{};
      info.cbSize = sizeof(info);
      if (GetMonitorInfoW(monitor, &info)) {
        const std::string device_id = WideToUtf8(info.szDevice);
        for (const Win32DisplayMapping& mapping : mappings) {
          if (mapping.logical.id == device_id) {
            current_display = mapping.logical;
            break;
          }
        }
      }
    }
    if (!current_display.has_value() && !mappings.empty()) {
      current_display = mappings.front().logical;
    }
    UiWindow::UpdateWindowDisplay(std::move(current_display));
  }

  ResourceConfiguration Configuration() const {
    ResourceConfiguration configuration = static_cast<WindowsRuntime&>(ApplicationRuntime()).Configuration();
    configuration.display_scale =
        static_cast<float>(window_ != nullptr ? win32_api_.WindowDpi(window_) : win32_api_.SystemDpi()) / kDipsPerInch;
    return configuration;
  }

private:
  friend class WindowsRuntime;

  struct WindowedPlacement {
    LONG_PTR style;
    WINDOWPLACEMENT placement;
  };

  void UpdateApplicationLifecycleState(ApplicationLifecycleState lifecycle_state) {
    if (IsInitialized()) {
      if (lifecycle_state != ApplicationLifecycleState::Background) {
        UpdateSystemThemeBrightness(QuerySystemThemeBrightness());
      }
      switch (lifecycle_state) {
      case ApplicationLifecycleState::Active:
        UiWindow::UpdateWindowLifecycleState(WindowLifecycleState::Active);
        break;
      case ApplicationLifecycleState::Inactive:
        UiWindow::UpdateWindowLifecycleState(WindowLifecycleState::Inactive);
        break;
      case ApplicationLifecycleState::Background:
        UiWindow::UpdateWindowLifecycleState(WindowLifecycleState::Background);
        break;
      }
      static_cast<WindowsRuntime&>(ApplicationRuntime()).UpdateLifecycleState();
    }
  }

  void CreateApplicationWindow(Runtime& application, ViewFactory content, const WindowOptions& options) {
    const auto& display_mappings = static_cast<WindowsRuntime&>(application).DisplayMappings();
    UINT target_dpi = win32_api_.SystemDpi();
    std::optional<POINT> initial_physical_position;
    std::optional<RECT> center_work_area;
    if (options.initial_position.has_value()) {
      const POINT physical = Win32LogicalPointToPhysical(*options.initial_position, display_mappings);
      initial_physical_position = physical;
      if (const HMONITOR monitor = MonitorFromPoint(physical, MONITOR_DEFAULTTONEAREST)) {
        target_dpi = win32_api_.MonitorDpi(monitor);
      }
    } else if (options.center_on_open) {
      if (const HMONITOR primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY)) {
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(primary, &info)) {
          center_work_area = info.rcWork;
          target_dpi = win32_api_.MonitorDpi(primary);
        }
      }
    }
    dpi_ = static_cast<float>(std::max(target_dpi, 1U));
    const float scale = DpiScale();
    utility_window_ = options.presentation == WindowPresentation::Utility;
    transparent_surface_ = options.transparent_surface;
    custom_chrome_ = !utility_window_ && options.chrome_mode == WindowChromeMode::Custom;
    borderless_ = options.chrome_mode == WindowChromeMode::None;
    transparent_background_ = options.transparent_background;
    activatable_ = options.activatable;
    resizable_ = options.resizable;
    renderer_.SetTransparentSurface(transparent_surface_);
    custom_title_bar_height_ = options.title_bar_height;
    minimum_size_ = options.minimum_size;
    maximum_size_ = options.maximum_size;
    const Size initial_size = ResolveInitialWindowSize(options);
    ValidateTransparentSize(static_cast<double>(initial_size.width) * scale,
                            static_cast<double>(initial_size.height) * scale);
    RECT frame{
        0,
        0,
        std::max(1L, static_cast<LONG>(std::lround(initial_size.width * scale))),
        std::max(1L, static_cast<LONG>(std::lround(initial_size.height * scale))),
    };
    DWORD style = utility_window_ ? WS_POPUP
        : borderless_ ? WS_POPUP | WS_THICKFRAME | WS_MAXIMIZEBOX : WS_OVERLAPPEDWINDOW;
    if (!resizable_ || utility_window_) style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    DWORD extended_style = (utility_window_ ? WS_EX_TOOLWINDOW : 0) |
                           (transparent_surface_ ? WS_EX_LAYERED : 0);
    if (!activatable_) extended_style |= WS_EX_NOACTIVATE;
    if (options.topmost || options.always_on_top) extended_style |= WS_EX_TOPMOST;
    if (transparent_background_) extended_style |= no_redirection_bitmap_style;
    if (options.pointer_pass_through) extended_style |= pointer_pass_through_style;
    if (!utility_window_ && !custom_chrome_ && !borderless_ &&
        !win32_api_.AdjustWindowRectForDpi(&frame, style, FALSE, extended_style, static_cast<UINT>(dpi_))) {
      throw std::runtime_error("HuxerUI could not calculate the Windows window size");
    }

    const int frame_width = frame.right - frame.left;
    const int frame_height = frame.bottom - frame.top;
    int create_x = CW_USEDEFAULT;
    int create_y = CW_USEDEFAULT;
    if (initial_physical_position.has_value()) {
      create_x = initial_physical_position->x;
      create_y = initial_physical_position->y;
    } else if (center_work_area.has_value()) {
      create_x = center_work_area->left + ((center_work_area->right - center_work_area->left) - frame_width) / 2;
      create_y = center_work_area->top + ((center_work_area->bottom - center_work_area->top) - frame_height) / 2;
    }

    const std::wstring title = Utf8ToWide(options.title);
    window_ = CreateWindowExW(
        extended_style,
        window_class_name_.c_str(),
        title.c_str(),
        style,
        create_x,
        create_y,
        frame_width,
        frame_height,
        nullptr,
        nullptr,
        instance_,
        this
    );
    if (initialization_failure_) std::rethrow_exception(initialization_failure_);
    if (window_ == nullptr) {
      throw std::runtime_error("HuxerUI could not create its Windows application window");
    }
    static_cast<WindowsRuntime&>(application).ApplyWindowIcons(window_);
    if (options.pointer_pass_through && !SetLayeredWindowAttributes(window_, 0, 255, LWA_ALPHA)) {
      throw std::runtime_error("HuxerUI could not enable Windows window pointer pass-through");
    }
    dpi_ = static_cast<float>(win32_api_.WindowDpi(window_));
    auto configuration = application.Resources()->Configuration();
    configuration.display_scale = DpiScale();
    accessibility_.SetUiWindow(this);
    text_input_.SetUiWindow(this);
    platform_views_ =
        std::make_unique<Win32PlatformViews>(instance_, window_, InternalAccess::ApplicationRegistry(application), *this,
                                             [this](HWND source, UINT message, WPARAM w_param, LPARAM l_param) {
                                               return HandleOverlayMessage(source, message, w_param, l_param);
                                             });
    file_drop_ = std::make_unique<Win32FileDrop>(window_, *this, [this] { return DpiScale(); });
    InitializeWindow(application, std::move(content), options, configuration);
    if (custom_chrome_) {
      first_nc_calc_ = false;
      if (!SetWindowPos(
              window_,
              nullptr,
              0,
              0,
              0,
              0,
              SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER
          )) {
        throw std::runtime_error("HuxerUI could not apply its custom Windows frame");
      }
      // Older Windows SDKs lack the DWM corner preference constants.
      constexpr DWORD dwm_corner_preference = 33; // DWMWA_WINDOW_CORNER_PREFERENCE = 33
      constexpr DWORD round_corners = 2; // DWMWCP_ROUND = 2
      HUXERUI_DISCARD(DwmSetWindowAttribute(window_, dwm_corner_preference, &round_corners, sizeof(round_corners)));
    }
    dpi_ = static_cast<float>(win32_api_.WindowDpi(window_));
    if (options.initial_position) {
      POINT client{0, 0};
      RECT bounds{};
      if (!ClientToScreen(window_, &client) || !GetWindowRect(window_, &bounds)) {
        throw std::runtime_error("HuxerUI could not read its Windows client origin");
      }
      const int x = ResolveWindowPositionCoordinate(
          static_cast<double>(options.initial_position->x) * DpiScale() + bounds.left - client.x,
          std::numeric_limits<int>::min() + 1, std::numeric_limits<int>::max());
      const int y = ResolveWindowPositionCoordinate(
          static_cast<double>(options.initial_position->y) * DpiScale() + bounds.top - client.y,
          std::numeric_limits<int>::min() + 1, std::numeric_limits<int>::max());
      if (!SetWindowPos(window_, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER)) {
        throw std::runtime_error("HuxerUI could not position its Windows client area");
      }
    }
    accessibility_.SetDpiScale(DpiScale());
    HUXERUI_DISCARD(direct_manipulation_.Initialize(
        window_,
        [this](const TransformInputEvent& event) { DispatchDirectManipulationTransform(event); },
        [this](const ScrollInputEvent& event) { DispatchDirectManipulationScroll(event); },
        [this] {
          if (IsInitialized() && window_ != nullptr) {
            RequestFrameAt(Now());
          }
        },
        [this] { return DpiScale(); },
        [this] { return CurrentCursorClientPoint(); }
    ));
  }

  void Cleanup() noexcept {
    CancelFrameTimer();
    CancelVsyncRequest();
    if (registered_runtime_ != nullptr) {
      registered_runtime_->UnregisterUiWindow(this);
      registered_runtime_ = nullptr;
    }
    system_theme_.Stop();
    Retire();
    CancelTouchpadScroll(false);
    direct_manipulation_.Shutdown();
    file_drop_.reset();
    text_input_.Reset();
    committed_frame_ = nullptr;
    accessibility_.Reset();
    if (platform_views_) {
      platform_views_->Shutdown();
      platform_views_.reset();
    }
    if (window_ != nullptr) {
      HUXERUI_DISCARD(DestroyWindow(window_));
      window_ = nullptr;
    }
    renderer_.Discard();
    instance_ = nullptr;
  }

  float DpiScale() const noexcept {
    return std::max(dpi_, 1.0F) / kDipsPerInch;
  }

  void ValidateTransparentSize(double width, double height) const {
    if (transparent_surface_ && (width > 4096.0 || height > 4096.0 || width * height > 16000000.0)) {
      throw std::invalid_argument("HuxerUI Windows transparent size exceeds its pixel budget");
    }
  }

  int SystemMetric(int index) const noexcept {
    return win32_api_.SystemMetricForDpi(index, static_cast<UINT>(std::max(dpi_, 1.0F)));
  }

  int ResizeBorderX() const noexcept {
    return std::max(1, SystemMetric(SM_CXSIZEFRAME) + SystemMetric(SM_CXPADDEDBORDER));
  }

  int ResizeBorderY() const noexcept {
    return std::max(1, SystemMetric(SM_CYSIZEFRAME) + SystemMetric(SM_CXPADDEDBORDER));
  }

  std::optional<WindowTitleBarMetrics> QueryTitleBarMetrics(Size viewport) const noexcept {
    if (!custom_chrome_ || windowed_placement_) {
      return std::nullopt;
    }
    const float scale = DpiScale();
    const float button_width = ResolveWin32CaptionButtonWidth(static_cast<float>(SystemMetric(SM_CXSIZE)) / scale);
    return ConstrainWin32TitleBarMetrics(
        WindowTitleBarMetrics{
            .height = std::max(custom_title_bar_height_, static_cast<float>(SystemMetric(SM_CYSIZE)) / scale),
            .right_inset = button_width * 3.0F,
            .maximized = IsZoomed(window_) != FALSE,
        },
        viewport
    );
  }

  void UpdateRuntimeViewport() {
    if (!IsInitialized() || window_ == nullptr) {
      return;
    }
    RECT client{};
    GetClientRect(window_, &client);
    const float scale = DpiScale();
    const Size viewport{
        static_cast<float>(client.right - client.left) / scale,
        static_cast<float>(client.bottom - client.top) / scale,
    };
    UiWindow::SetWindowMetrics({
        .viewport = viewport,
        .title_bar = QueryTitleBarMetrics(viewport),
    });
  }

  void EnforceCurrentSizeLimits() {
    if (window_ == nullptr || IsZoomed(window_) || IsIconic(window_) || windowed_placement_.has_value()) {
      return;
    }
    RECT client{};
    if (!GetClientRect(window_, &client)) return;
    const float scale = DpiScale();
    Size current{
        static_cast<float>(client.right - client.left) / scale,
        static_cast<float>(client.bottom - client.top) / scale,
    };
    Size target = current;
    if (maximum_size_.has_value()) {
      target.width = std::min(target.width, maximum_size_->width);
      target.height = std::min(target.height, maximum_size_->height);
    }
    if (minimum_size_.has_value()) {
      target.width = std::max(target.width, minimum_size_->width);
      target.height = std::max(target.height, minimum_size_->height);
    }
    if (std::abs(target.width - current.width) > 0.5F || std::abs(target.height - current.height) > 0.5F) {
      HUXERUI_DISCARD(SetWindowClientSize(target));
    }
  }

  void FlushDeferredFrame() {
    if (const std::optional<double> deadline = frame_coordinator_.TakeDeferred(window_ != nullptr)) {
      ScheduleFrame(*deadline, true);
    }
  }

  bool InvalidateFullWindow() {
    const bool invalidated = window_ != nullptr && InvalidateRect(window_, nullptr, FALSE) != FALSE;
    if (invalidated) {
      frame_coordinator_.MarkPaintPending();
    }
    return invalidated;
  }

  bool InvalidateDamage(const DamageRegion& damage) {
    RECT client{};
    GetClientRect(window_, &client);
    const Win32DamageRegion resolved = ResolveWin32Damage(damage, DpiScale(), client);
    if (resolved.full) {
      return InvalidateFullWindow();
    }
    bool invalidated = false;
    for (const RECT& rect : resolved.rects) {
      invalidated = InvalidateRect(window_, &rect, FALSE) != FALSE || invalidated;
    }
    if (invalidated) {
      frame_coordinator_.MarkPaintPending();
    }
    return invalidated;
  }

  void ScheduleDirectManipulationPoll() {
    if (!IsInitialized() || window_ == nullptr) {
      return;
    }
    const double now = Now();
    if (!direct_manipulation_.NeedsPolling(now)) {
      return;
    }
    if (!transparent_surface_ && frame_coordinator_.PaintPending()) {
      RequestFrameAt(now);
    } else {
      RequestFrameAt(now + kDirectManipulationIdlePollSeconds);
    }
  }

  void CommitFrameAndInvalidate() {
    if (IsInitialized() && window_ != nullptr) {
      const double now = Now();
      if (direct_manipulation_.NeedsPolling(now)) {
        struct PollScope {
          bool& active;
          ~PollScope() { active = false; }
        };
        polling_direct_manipulation_ = true;
        const PollScope poll_scope{polling_direct_manipulation_};
        direct_manipulation_.Poll(now);
        if (!IsInitialized() || window_ == nullptr) {
          return;
        }
      }
    }
    frame_coordinator_.Commit([&] {
      CancelVsyncRequest();
      last_frame_commit_time_ = Now();
      const auto previous_revision = committed_frame_ ? committed_frame_->revision : 0;
      const FrameCommit& commit = BuildFrameOrErrorPage([](const char* message) noexcept {
        try {
          const std::wstring line = Utf8ToWide(message) + L'\n';
          OutputDebugStringW(line.c_str());
        } catch (...) {
          OutputDebugStringW(L"HuxerUI could not log the composition diagnostic\n");
        }
      });
      committed_frame_ = &commit.render_frame;
      const bool has_platform_views =
          platform_views_ && platform_views_->Commit(*committed_frame_, DpiScale(), PlatformViewInputBounds());
      const bool composition_changed = has_platform_views && renderer_.EnablePlatformComposition(window_);
      accessibility_.Commit(commit.semantic_frame, has_platform_views ? platform_views_.get() : nullptr);
      if (transparent_surface_) {
        // A layered window has no visible surface until its first publication, so WM_PAINT cannot drive that frame.
        frame_coordinator_.BeginPaint();
        RECT client{};
        GetClientRect(window_, &client);
        const auto result = renderer_.Render(window_, dpi_, *committed_frame_, client);
        if (result == Win32RenderResult::Retry || result == Win32RenderResult::Recreate) {
          RequestFrameAt(Now() + 1.0 / 60.0);
        }
        if (commit.next_frame_deadline) RequestFrameAt(*commit.next_frame_deadline);
        if (const auto deadline = frame_coordinator_.EndPaint(window_ != nullptr)) ScheduleFrame(*deadline);
        return;
      }
      if (composition_changed || frame_coordinator_.PaintInterrupted()) {
        HUXERUI_DISCARD(InvalidateFullWindow());
      } else {
        HUXERUI_DISCARD(InvalidateDamage(committed_frame_->damage));
      }
      const auto& damage = committed_frame_->damage;
      if (!frame_coordinator_.PaintPending() && previous_revision && capture_revision_ == previous_revision &&
          !has_platform_views && !damage.full && damage.rects.empty()) {
        capture_revision_ = committed_frame_->revision;
      }
      if (commit.next_frame_deadline.has_value()) {
        RequestFrameAt(*commit.next_frame_deadline);
      }
    });
    FlushDeferredFrame();
    ScheduleDirectManipulationPoll();
  }

  Point ClientPoint(HWND source, LPARAM position) const noexcept {
    POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (source != window_) {
      MapWindowPoints(source, window_, &point, 1);
    }
    const float scale = DpiScale();
    return {
        static_cast<float>(point.x) / scale,
        static_cast<float>(point.y) / scale,
    };
  }

  Point ScreenPoint(LPARAM position) const noexcept {
    POINT point{
        GET_X_LPARAM(position),
        GET_Y_LPARAM(position),
    };
    ScreenToClient(window_, &point);
    const float scale = DpiScale();
    return {
        static_cast<float>(point.x) / scale,
        static_cast<float>(point.y) / scale,
    };
  }

  Point CurrentCursorClientPoint() const noexcept {
    POINT cursor{};
    if (window_ != nullptr && GetCursorPos(&cursor) != FALSE && ScreenToClient(window_, &cursor) != FALSE) {
      const float scale = DpiScale();
      return {
          static_cast<float>(cursor.x) / scale,
          static_cast<float>(cursor.y) / scale,
      };
    }
    return last_pointer_position_;
  }
  LRESULT ResizeHitTest(LPARAM position) const noexcept {
    if (!resizable_ || window_ == nullptr || windowed_placement_ || IsZoomed(window_)) {
      return HTCLIENT;
    }
    RECT bounds{};
    if (!GetWindowRect(window_, &bounds)) {
      return HTCLIENT;
    }
    const LONG x = GET_X_LPARAM(position);
    const LONG y = GET_Y_LPARAM(position);
    const bool left = x < bounds.left + ResizeBorderX();
    const bool right = x >= bounds.right - ResizeBorderX();
    const bool top = y < bounds.top + ResizeBorderY();
    const bool bottom = y >= bounds.bottom - ResizeBorderY();
    if (top && left) {
      return HTTOPLEFT;
    }
    if (top && right) {
      return HTTOPRIGHT;
    }
    if (bottom && left) {
      return HTBOTTOMLEFT;
    }
    if (bottom && right) {
      return HTBOTTOMRIGHT;
    }
    if (left) {
      return HTLEFT;
    }
    if (right) {
      return HTRIGHT;
    }
    if (top) {
      return HTTOP;
    }
    if (bottom) {
      return HTBOTTOM;
    }
    return HTCLIENT;
  }

  std::optional<LRESULT> CaptionControlHitTest(LPARAM position) const noexcept {
    RECT client{};
    if (!GetClientRect(window_, &client)) {
      return std::nullopt;
    }
    const float scale = DpiScale();
    const Size viewport{
        static_cast<float>(client.right - client.left) / scale,
        static_cast<float>(client.bottom - client.top) / scale,
    };
    const std::optional<WindowTitleBarMetrics> metrics = QueryTitleBarMetrics(viewport);
    if (!metrics.has_value()) {
      return std::nullopt;
    }
    const Point point = ScreenPoint(position);
    const float client_width = viewport.width;
    const float button_width = metrics->right_inset / 3.0F;
    const float controls_left = client_width - metrics->right_inset;
    if (point.y < 0.0F || point.y >= metrics->height || point.x < controls_left || point.x >= client_width) {
      return std::nullopt;
    }
    const float maximize_left = controls_left + button_width;
    const float maximize_right = maximize_left + button_width;
    return resizable_ && point.x >= maximize_left && point.x < maximize_right ? HTMAXBUTTON : HTCLIENT;
  }

  std::optional<RECT> PlatformViewInputBounds() const noexcept {
    if (!custom_chrome_) return std::nullopt;
    RECT client{};
    if (!GetClientRect(window_, &client)) return client;
    const float scale = DpiScale();
    const auto title_bar = QueryTitleBarMetrics(
        {static_cast<float>(client.right) / scale, static_cast<float>(client.bottom) / scale});
    if (resizable_ && !IsZoomed(window_)) {
      const int horizontal = ResizeBorderX();
      const int vertical = ResizeBorderY();
      client.left += horizontal;
      client.right -= horizontal;
      client.top += vertical;
      client.bottom -= vertical;
    }
    if (title_bar) {
      client.top = std::max(client.top, static_cast<LONG>(std::ceil(title_bar->height * scale)));
    }
    return client;
  }

  void SendPointer(PointerEventType type, Point position, PointerButton changed_button = PointerButton::None,
                   PointerButton pressed_buttons = PointerButton::None) {
    if (transport_drag_) return;
    last_pointer_position_ = position;
    // Disabling or re-enabling this window (modal blocking), destroying a capturing window, or other capture
    // changes can synchronously deliver WM_CANCELMODE or WM_CAPTURECHANGED while a pointer event is still being
    // dispatched. Delivering that nested cancellation immediately would re-enter the shared pointer interaction
    // and end the active session while the outer dispatch still references it, so defer the cancellation until
    // the outer dispatch returns.
    if (type == PointerEventType::Cancel && dispatching_pointer_event_) {
      pointer_cancel_deferred_ = true;
      return;
    }
    const bool outermost = !dispatching_pointer_event_;
    dispatching_pointer_event_ = true;
    try {
      UiWindow::HandlePointerEvent({
          type,
          0,
          position,
          PointerDeviceKind::Mouse,
          changed_button,
          pressed_buttons,
          CurrentKeyModifiers(),
      });
    } catch (...) {
      dispatching_pointer_event_ = false;
      throw;
    }
    dispatching_pointer_event_ = false;
    if (outermost && pointer_cancel_deferred_) {
      pointer_cancel_deferred_ = false;
      SendPointer(PointerEventType::Cancel, last_pointer_position_);
    }
  }

  void CancelPointer() {
    if (!IsInitialized()) {
      return;
    }
    if (transport_drag_) return;
    CancelTouchpadScroll(true);
    SendPointer(PointerEventType::Cancel, last_pointer_position_);
    pointer_down_ = false;
    if (const HWND captured = GetCapture(); captured == window_ || IsChild(window_, captured)) {
      ReleaseCapture();
    }
  }

  bool FallbackTouchpadActive() const noexcept {
    return fallback_touchpad_horizontal_active_ || fallback_touchpad_vertical_active_;
  }

  void CancelFallbackTouchpad(bool notify_cancel) noexcept {
    if (window_ != nullptr) {
      KillTimer(window_, kTouchpadHorizontalScrollTimer);
      KillTimer(window_, kTouchpadVerticalScrollTimer);
    }
    const bool was_active = FallbackTouchpadActive();
    fallback_touchpad_horizontal_active_ = false;
    fallback_touchpad_vertical_active_ = false;
    if (notify_cancel && was_active && IsInitialized()) {
      try {
        static_cast<void>(UiWindow::HandleScrollInput({
            touchpad_last_position_, 0.0F, 0.0F, {}, ScrollInputKind::Touchpad, ScrollInputPhase::Cancel,
        }));
      } catch (...) {
        if (IsInitialized() && !initializing_) {
          static_cast<WindowsRuntime&>(ApplicationRuntime()).ReportFailure(std::current_exception());
        }
      }
    }
  }

  void CancelTouchpadScroll(bool notify_cancel) noexcept {
    direct_manipulation_.Cancel(notify_cancel);
    CancelFallbackTouchpad(notify_cancel);
  }

  void DispatchDirectManipulationTransform(const TransformInputEvent& event) noexcept {
    if (!IsInitialized() || window_ == nullptr) {
      return;
    }
    if (event.phase != TransformInputPhase::Cancel && (input_blocked_ || transport_drag_)) {
      return;
    }
    ExecutionGuard guard(InternalAccess::WindowExecution(*this));
    try {
      static_cast<void>(UiWindow::HandleTransformInput(event));
    } catch (...) {
      if (IsInitialized() && !initializing_) {
        static_cast<WindowsRuntime&>(ApplicationRuntime()).ReportFailure(std::current_exception());
      }
    }
  }

  void DispatchDirectManipulationScroll(const ScrollInputEvent& event) noexcept {
    if (!IsInitialized() || window_ == nullptr) {
      return;
    }
    const bool is_cancel = event.kind == ScrollInputKind::Touchpad && event.phase == ScrollInputPhase::Cancel;
    if (!is_cancel && (input_blocked_ || transport_drag_)) {
      return;
    }
    ExecutionGuard guard(InternalAccess::WindowExecution(*this));
    try {
      static_cast<void>(UiWindow::HandleScrollInput(event));
    } catch (...) {
      if (IsInitialized() && !initializing_) {
        static_cast<WindowsRuntime&>(ApplicationRuntime()).ReportFailure(std::current_exception());
      }
    }
  }

  void TrackMouse(MouseTrackingArea area, HWND tracked_window) {
    if (mouse_tracking_area_ == area && mouse_tracking_window_ == tracked_window) {
      return;
    }
    if (mouse_tracking_area_ != MouseTrackingArea::None) {
      TRACKMOUSEEVENT cancellation{
          sizeof(TRACKMOUSEEVENT),
          static_cast<DWORD>(TME_CANCEL | (mouse_tracking_area_ == MouseTrackingArea::NonClient ? TME_NONCLIENT : 0U)),
          mouse_tracking_window_,
          HOVER_DEFAULT,
      };
      HUXERUI_DISCARD(TrackMouseEvent(&cancellation));
    }
    TRACKMOUSEEVENT tracking{
        sizeof(TRACKMOUSEEVENT),
        static_cast<DWORD>(TME_LEAVE | (area == MouseTrackingArea::NonClient ? TME_NONCLIENT : 0U)),
        tracked_window,
        HOVER_DEFAULT,
    };
    mouse_tracking_area_ = TrackMouseEvent(&tracking) != FALSE ? area : MouseTrackingArea::None;
    mouse_tracking_window_ = mouse_tracking_area_ == MouseTrackingArea::None ? nullptr : tracked_window;
  }

  std::optional<LRESULT> HandleWheelInput(LPARAM position, WPARAM parameter, bool horizontal) {
    if (!IsInitialized() || window_ == nullptr) {
      return std::nullopt;
    }
    const int raw_delta = GET_WHEEL_DELTA_WPARAM(parameter);
    if (raw_delta == 0) {
      return std::nullopt;
    }
    const KeyModifiers modifiers = CurrentKeyModifiers();
    const std::optional<DWORD> device_type = win32_api_.CurrentInputMessageDeviceType();
    const bool from_touchpad = device_type.has_value() && *device_type == kInputMessageDeviceTouchpad;
    const bool from_mouse = device_type.has_value() && *device_type == kInputMessageDeviceMouse;
    if (from_touchpad && !modifiers.control && direct_manipulation_.SuppressesTouchpadWheel(Now())) {
      return 0;
    }
    if ((!from_touchpad || modifiers.control) && direct_manipulation_.IsActive()) {
      direct_manipulation_.Cancel(true);
    }

    const Point point = ScreenPoint(position);
    const bool axis_active = horizontal ? fallback_touchpad_horizontal_active_ : fallback_touchpad_vertical_active_;
    const Win32WheelFallback resolved =
        ResolveWin32WheelFallback(raw_delta, from_touchpad, from_mouse, axis_active, modifiers.control);
    const bool precise = resolved.kind == ScrollInputKind::Touchpad;
    if (!precise) {
      // UiWindow cancels any open touchpad gesture when discrete wheel input arrives; clear matching Win32 timers.
      CancelFallbackTouchpad(false);
    } else {
      if (!FallbackTouchpadActive()) {
        static_cast<void>(UiWindow::HandleScrollInput({
            point, 0.0F, 0.0F, modifiers, ScrollInputKind::Touchpad, ScrollInputPhase::Begin,
        }));
      }
      if (horizontal) {
        fallback_touchpad_horizontal_active_ = true;
      } else {
        fallback_touchpad_vertical_active_ = true;
      }
    }

    const Point consumed = UiWindow::HandleScrollInput({
        point,
        horizontal ? resolved.delta : 0.0F,
        horizontal ? 0.0F : -resolved.delta,
        modifiers,
        resolved.kind,
        ScrollInputPhase::Update,
    });
    if (precise) {
      touchpad_last_position_ = point;
      const UINT_PTR timer = horizontal ? kTouchpadHorizontalScrollTimer : kTouchpadVerticalScrollTimer;
      if (SetTimer(window_, timer, kTouchpadScrollIdleMs, nullptr) == 0) {
        CancelFallbackTouchpad(false);
        static_cast<void>(UiWindow::HandleScrollInput({
            point, 0.0F, 0.0F, {}, ScrollInputKind::Touchpad, ScrollInputPhase::End,
        }));
      }
    }
    return consumed.x != 0.0F || consumed.y != 0.0F ? std::optional<LRESULT>{0} : std::nullopt;
  }

  std::optional<LRESULT> HandleClientPointerMessage(HWND source, UINT message, WPARAM w_param, LPARAM l_param) {
    switch (message) {
    case WM_MOUSEACTIVATE:
      if (!activatable_) return MA_NOACTIVATE;
      return std::nullopt;
#ifdef WM_POINTERACTIVATE
    case WM_POINTERACTIVATE:
      if (!activatable_) return PA_NOACTIVATE;
      return std::nullopt;
#endif
    case WM_CANCELMODE:
      CancelPointer();
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      if (direct_manipulation_.IsActive() || FallbackTouchpadActive()) CancelTouchpadScroll(true);
      if (activatable_) SetFocus(window_);
      SetCapture(source);
      pointer_down_ = true;
      SendPointer(PointerEventType::Down, ClientPoint(source, l_param), SemanticMouseButton(true),
                  MouseButtons(w_param));
      return 0;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONDBLCLK:
      if (direct_manipulation_.IsActive() || FallbackTouchpadActive()) CancelTouchpadScroll(true);
      if (activatable_) SetFocus(window_);
      SetCapture(source);
      pointer_down_ = true;
      SendPointer(PointerEventType::Down, ClientPoint(source, l_param), SemanticMouseButton(false),
                  MouseButtons(w_param));
      return 0;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK:
      if (direct_manipulation_.IsActive() || FallbackTouchpadActive()) CancelTouchpadScroll(true);
      if (activatable_) SetFocus(window_);
      SetCapture(source);
      pointer_down_ = true;
      SendPointer(PointerEventType::Down, ClientPoint(source, l_param), PointerButton::Middle,
                  MouseButtons(w_param));
      return 0;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONDBLCLK: {
      if (direct_manipulation_.IsActive() || FallbackTouchpadActive()) CancelTouchpadScroll(true);
      if (activatable_) SetFocus(window_);
      SetCapture(source);
      pointer_down_ = true;
      const PointerButton button = GET_XBUTTON_WPARAM(w_param) == XBUTTON1 ? PointerButton::Back
                                                                           : PointerButton::Forward;
      SendPointer(PointerEventType::Down, ClientPoint(source, l_param), button,
                  MouseButtons(GET_KEYSTATE_WPARAM(w_param)));
      return 0;
    }
    case WM_MOUSEMOVE:
      TrackMouse(MouseTrackingArea::Client, source);
      SendPointer(PointerEventType::Move, ClientPoint(source, l_param), PointerButton::None, MouseButtons(w_param));
      return 0;
    case WM_LBUTTONUP:
      SendPointer(PointerEventType::Up, ClientPoint(source, l_param), SemanticMouseButton(true),
                  MouseButtons(w_param));
      pointer_down_ = MouseButtons(w_param) != PointerButton::None;
      if (!pointer_down_ && GetCapture() == source) {
        ReleaseCapture();
      }
      return 0;
    case WM_RBUTTONUP:
      SendPointer(PointerEventType::Up, ClientPoint(source, l_param), SemanticMouseButton(false),
                  MouseButtons(w_param));
      pointer_down_ = MouseButtons(w_param) != PointerButton::None;
      if (!pointer_down_ && GetCapture() == source) {
        ReleaseCapture();
      }
      return 0;
    case WM_MBUTTONUP:
      SendPointer(PointerEventType::Up, ClientPoint(source, l_param), PointerButton::Middle,
                  MouseButtons(w_param));
      pointer_down_ = MouseButtons(w_param) != PointerButton::None;
      if (!pointer_down_ && GetCapture() == source) {
        ReleaseCapture();
      }
      return 0;
    case WM_XBUTTONUP: {
      const PointerButton button = GET_XBUTTON_WPARAM(w_param) == XBUTTON1 ? PointerButton::Back
                                                                           : PointerButton::Forward;
      const PointerButton buttons = MouseButtons(GET_KEYSTATE_WPARAM(w_param));
      SendPointer(PointerEventType::Up, ClientPoint(source, l_param), button, buttons);
      pointer_down_ = buttons != PointerButton::None;
      if (!pointer_down_ && GetCapture() == source) {
        ReleaseCapture();
      }
      return TRUE;
    }
    case WM_MOUSELEAVE:
      mouse_tracking_area_ = MouseTrackingArea::None;
      mouse_tracking_window_ = nullptr;
      if (!pointer_down_) {
        SendPointer(PointerEventType::Cancel, last_pointer_position_);
      }
      return 0;
    case WM_CAPTURECHANGED:
      if (pointer_down_ && reinterpret_cast<HWND>(l_param) != source) {
        SendPointer(PointerEventType::Cancel, last_pointer_position_);
        pointer_down_ = false;
      }
      return 0;
    case kDmPointerHitTestMessage: {
      if (!IsInitialized() || !direct_manipulation_.IsInitialized() || input_blocked_ || transport_drag_ ||
          CurrentKeyModifiers().control ||
          InternalAccess::HitTestPlatformView(*this, CurrentCursorClientPoint()).has_value()) {
        return std::nullopt;
      }
      const UINT32 pointer_id = static_cast<UINT32>(LOWORD(w_param));
      const std::optional<DWORD> pointer_type = win32_api_.PointerType(pointer_id);
      if (pointer_type.has_value() && *pointer_type == kPointerInputTypeTouchpad &&
          direct_manipulation_.SetContact(pointer_id, Now())) {
        CancelFallbackTouchpad(true);
        RequestFrameAt(Now());
        return 0;
      }
      return std::nullopt;
    }
    case WM_MOUSEWHEEL: {
      return HandleWheelInput(l_param, w_param, false);
    }
    case WM_MOUSEHWHEEL: {
      return HandleWheelInput(l_param, w_param, true);
    }
    default:
      return std::nullopt;
    }
  }

  LRESULT HandleOverlayMessage(HWND source, UINT message, WPARAM w_param, LPARAM l_param) {
    ExecutionGuard guard(InternalAccess::WindowExecution(*this));
    if (message == WM_NCHITTEST) {
      if ((!custom_chrome_ && !borderless_) || windowed_placement_) {
        return HTCLIENT;
      }
      if (const std::optional<LRESULT> caption_control = CaptionControlHitTest(l_param)) {
        return *caption_control;
      }
      if (const LRESULT resize = ResizeHitTest(l_param); resize != HTCLIENT) {
        return resize;
      }
      return IsInitialized() && UiWindow::IsWindowDragRegion(ScreenPoint(l_param)) ? HTCAPTION : HTCLIENT;
    }
    if (message == WM_SETCURSOR && LOWORD(l_param) == HTCLIENT) {
      ApplyPointerCursor();
      return TRUE;
    }
    if (const std::optional<LRESULT> handled = HandleClientPointerMessage(source, message, w_param, l_param)) {
      return *handled;
    }
    return DefWindowProcW(source, message, w_param, l_param);
  }

  void ExecuteWindowCommand(WindowCommand command) {
    // Keep the saved windowed placement until SetFullscreen(false) restores it.
    if (windowed_placement_ && (command == WindowCommand::Maximize || command == WindowCommand::Restore ||
                               command == WindowCommand::ToggleMaximize)) {
      return;
    }
    switch (command) {
    case WindowCommand::Minimize:
      ShowWindow(window_, SW_MINIMIZE);
      break;
    case WindowCommand::Maximize:
      ShowWindow(window_, SW_MAXIMIZE);
      break;
    case WindowCommand::Restore:
      ShowWindow(window_, SW_RESTORE);
      break;
    case WindowCommand::ToggleMaximize:
      ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE);
      break;
    case WindowCommand::EnterFullscreen:
      ApplyFullscreen(true);
      break;
    case WindowCommand::ExitFullscreen:
      ApplyFullscreen(false);
      break;
    case WindowCommand::Close:
      performing_close_ = true;
      SendMessageW(window_, WM_CLOSE, 0, 0);
      break;
    case WindowCommand::Show:
      ShowWindow(window_, SW_SHOWNA);
      break;
    case WindowCommand::Hide:
      ShowWindow(window_, SW_HIDE);
      break;
    case WindowCommand::Activate:
      ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
      SetForegroundWindow(window_);
      break;
    }
  }

  bool SetWindowStyle(LONG_PTR style, int index = GWL_STYLE) {
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(window_, index, style) != 0 || GetLastError() == ERROR_SUCCESS;
  }

  bool RestoreWindowedPlacement(const WindowedPlacement& saved) {
    // Let SetWindowPlacement apply the show state so User32 recalculates the maximized frame.
    constexpr LONG_PTR show_state = WS_MAXIMIZE | WS_MINIMIZE;
    const LONG_PTR current_style = GetWindowLongPtrW(window_, GWL_STYLE);
    return SetWindowStyle((saved.style & ~show_state) | (current_style & show_state)) &&
           SetWindowPlacement(window_, &saved.placement);
  }

  void ApplyFullscreen(bool fullscreen) {
    if (fullscreen == windowed_placement_.has_value()) return;
    constexpr UINT frame_change = SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOZORDER | SWP_NOACTIVATE;
    if (fullscreen) {
      if (IsIconic(window_)) return;
      WindowedPlacement saved{GetWindowLongPtrW(window_, GWL_STYLE), {}};
      saved.placement.length = sizeof(saved.placement);
      MONITORINFO monitor{};
      monitor.cbSize = sizeof(monitor);
      if (!GetWindowPlacement(window_, &saved.placement) ||
          !GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return;
      }
      windowed_placement_ = saved;
      const RECT& bounds = monitor.rcMonitor;
      if (!SetWindowStyle(saved.style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE)) ||
          !SetWindowPos(window_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                        bounds.bottom - bounds.top, frame_change)) {
        windowed_placement_.reset();
        RestoreWindowedPlacement(saved);
        SetWindowPos(window_, nullptr, 0, 0, 0, 0, frame_change | SWP_NOMOVE | SWP_NOSIZE);
      }
    } else {
      const WindowedPlacement saved = *windowed_placement_;
      const LONG_PTR fullscreen_style = GetWindowLongPtrW(window_, GWL_STYLE);
      windowed_placement_.reset();
      if (!RestoreWindowedPlacement(saved)) {
        windowed_placement_ = saved;
        SetWindowStyle(fullscreen_style);
      }
      SetWindowPos(window_, nullptr, 0, 0, 0, 0, frame_change | SWP_NOMOVE | SWP_NOSIZE);
    }
    UpdateRuntimeViewport();
    UpdateFullscreen(windowed_placement_.has_value());
    UpdateWindowMaximized(!windowed_placement_.has_value() && IsZoomed(window_) != FALSE);
  }

  bool SendKey(KeyEventType type, WPARAM virtual_key, LPARAM key_data) {
    const KeyEvent event{
        type,
        TranslateKey(virtual_key, key_data),
        type == KeyEventType::Down && !text_input_.Active() ? TranslateKeyText(virtual_key, key_data) : std::string{},
        CurrentKeyModifiers(),
        type == KeyEventType::Down && (static_cast<std::uintptr_t>(key_data) & (1ULL << 30U)) != 0,
    };
    return UiWindow::HandleKeyEvent(event) || HandleFullscreenShortcut(event);
  }

  LRESULT HandleMessage(HWND window, UINT message, WPARAM w_param, LPARAM l_param) {
    if (message == kApplicationDragMessage) {
      const auto drag = std::exchange(pending_drag_, {});
      if (!drag || !drag->Active()) return 0;
      const bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
      if (!(GetAsyncKeyState(swapped ? VK_RBUTTON : VK_LBUTTON) & 0x8000)) {
        drag->Finish(false);
        return 0;
      }
      transport_drag_ = true;
      pointer_down_ = false;
      if (GetCapture() == window) ReleaseCapture();
      try {
        RunWin32ApplicationDrag(drag, swapped);
      } catch (...) {
        transport_drag_ = false;
        throw;
      }
      transport_drag_ = false;
      return 0;
    }
    if (!IsInitialized() && message != WM_NCCREATE && message != WM_CREATE && message != WM_DESTROY &&
        message != WM_NCCALCSIZE && message != WM_GETMINMAXINFO && message != WM_NCDESTROY) {
      return message == WM_CLOSE ? 0 : DefWindowProcW(window, message, w_param, l_param);
    }
    if (windowed_placement_ && message == WM_NCCALCSIZE) return 0;
    if ((custom_chrome_ || borderless_) && message == WM_NCCALCSIZE) {
      // User32 must observe the first captioned-window calculation before the client takes ownership of the frame.
      if (custom_chrome_ && first_nc_calc_) {
        first_nc_calc_ = false;
        return DefWindowProcW(window, message, w_param, l_param);
      }
      if (!windowed_placement_ && IsZoomed(window)) {
        RECT* client = w_param == FALSE ? reinterpret_cast<RECT*>(l_param)
                                        : &reinterpret_cast<NCCALCSIZE_PARAMS*>(l_param)->rgrc[0];
        *client = InsetWin32MaximizedClientRect(*client, ResizeBorderX(), ResizeBorderY());
      }
      return 0;
    }
    if (const std::optional<LRESULT> handled = HandleClientPointerMessage(window, message, w_param, l_param)) {
      return *handled;
    }
    switch (message) {
    case WM_SETCURSOR:
      if (LOWORD(l_param) == HTCLIENT) {
        ApplyPointerCursor();
        return TRUE;
      }
      break;
    case WM_GETMINMAXINFO: {
      const LRESULT result = DefWindowProcW(window, message, w_param, l_param);
      if ((!minimum_size_.has_value() && !maximum_size_.has_value()) || windowed_placement_) {
        return result;
      }
      const UINT dpi = std::max(1U, win32_api_.WindowDpi(window));
      SIZE frame_extent{};
      if (!utility_window_ && !custom_chrome_ && !borderless_) {
        RECT frame{};
        if (win32_api_.AdjustWindowRectForDpi(&frame, static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE)), FALSE,
                                            static_cast<DWORD>(GetWindowLongPtrW(window, GWL_EXSTYLE)), dpi)) {
          frame_extent = {frame.right - frame.left, frame.bottom - frame.top};
        }
      }
      const float scale = static_cast<float>(dpi) / kDipsPerInch;
      auto* limits = reinterpret_cast<MINMAXINFO*>(l_param);
      if (minimum_size_.has_value()) {
        limits->ptMinTrackSize =
            ResolveWin32MinimumTrackSize(*minimum_size_, scale, frame_extent, limits->ptMinTrackSize);
      }
      if (maximum_size_.has_value()) {
        limits->ptMaxTrackSize = ResolveWin32MaximumTrackSize(
            *maximum_size_, scale, frame_extent, limits->ptMinTrackSize, limits->ptMaxTrackSize);
      }
      return result;
    }
    case WM_NCHITTEST:
      if (utility_window_) return HTCLIENT;
      if (windowed_placement_) return HTCLIENT;
      if (custom_chrome_ || borderless_) {
        if (const std::optional<LRESULT> caption_control = CaptionControlHitTest(l_param)) {
          return *caption_control;
        }
        const LRESULT resize = ResizeHitTest(l_param);
        if (resize != HTCLIENT) {
          return resize;
        }
        const Point position = ScreenPoint(l_param);
        return IsInitialized() && UiWindow::IsWindowDragRegion(position) ? HTCAPTION : HTCLIENT;
      }
      break;
    case WM_CREATE:
      dpi_ = static_cast<float>(win32_api_.WindowDpi(window));
      accessibility_.SetDpiScale(DpiScale());
      text_input_.SetWindow(window);
      text_input_.SetDpiScale(DpiScale());
      return 0;
    case WM_DESTROY:
      CancelTouchpadScroll(false);
      CancelFrameTimer();
      CancelVsyncRequest();
      direct_manipulation_.Shutdown();
      file_drop_.reset();
      text_input_.SetWindow(nullptr);
      accessibility_.Reset();
      if (platform_views_) {
        platform_views_->Shutdown();
      }
      window_ = nullptr;
      committed_frame_ = nullptr;
      if (IsInitialized()) CloseWindow();
      return 0;
    case WM_CLOSE:
      if (!performing_close_ && IsInitialized() && UiWindow::HandleWindowRequest(WindowCommand::Close)) {
        return 0;
      }
      performing_close_ = false;
      if (IsInitialized()) CloseWindow();
      return 0;
    case WM_SYSCOMMAND:
      if ((w_param & 0xFFF0U) == SC_MOVE) {
        if (input_blocked_ || windowed_placement_) return 0;
        CancelPointer();
      }
      if ((w_param & 0xFFF0U) == SC_MINIMIZE && IsInitialized() &&
          UiWindow::HandleWindowRequest(WindowCommand::Minimize)) {
        return 0;
      }
      break;
    case WM_ERASEBKGND:
      return 1;
    case WM_ACTIVATE:
      if (IsIconic(window) || LOWORD(w_param) == WA_INACTIVE) {
        CancelTouchpadScroll(true);
      }
      UpdateApplicationLifecycleState(
          IsIconic(window)                 ? ApplicationLifecycleState::Background
          : LOWORD(w_param) == WA_INACTIVE ? ApplicationLifecycleState::Inactive
                                           : ApplicationLifecycleState::Active
      );
      break;
    case WM_SIZE:
      capture_revision_ = 0;
      renderer_.Resize(window_, dpi_);
      if (platform_views_) {
        platform_views_->Resize();
      }
      UpdateWindowMinimized(w_param == SIZE_MINIMIZED);
      UpdateWindowMaximized(w_param == SIZE_MAXIMIZED && !windowed_placement_.has_value());
      if (w_param == SIZE_MINIMIZED) {
        CancelTouchpadScroll(true);
        UpdateApplicationLifecycleState(ApplicationLifecycleState::Background);
        return 0;
      }
      direct_manipulation_.Resize(window_);
      UpdateApplicationLifecycleState(
          GetActiveWindow() == window ? ApplicationLifecycleState::Active : ApplicationLifecycleState::Inactive
      );
      UpdateRuntimeViewport();
      SyncWindowPosition();
      SyncWindowDisplay();
      RequestFrameAt(Now());
      return 0;
    case WM_MOVE:
      if (IsInitialized()) {
        SyncWindowPosition();
        SyncWindowDisplay();
      }
      return 0;
    case WM_DPICHANGED: {
      capture_revision_ = 0;
      dpi_ = static_cast<float>(HIWORD(w_param));
      accessibility_.SetDpiScale(DpiScale());
      text_input_.SetDpiScale(DpiScale());
      renderer_.DpiChanged(window_, dpi_);
      static_cast<WindowsRuntime&>(ApplicationRuntime()).RefreshDisplays();
      const auto* suggested = reinterpret_cast<const RECT*>(l_param);
      SetWindowPos(
          window,
          nullptr,
          suggested->left,
          suggested->top,
          suggested->right - suggested->left,
          suggested->bottom - suggested->top,
          SWP_NOACTIVATE | SWP_NOZORDER
      );
      direct_manipulation_.Resize(window_);
      if (platform_views_) {
        platform_views_->Resize();
      }
      UpdateRuntimeViewport();
      UiWindow::UpdateResourceConfiguration(Configuration());
      RequestFrameAt(Now());
      return 0;
    }
    case WM_THEMECHANGED:
      if (IsInitialized()) UpdateSystemThemeBrightness(QuerySystemThemeBrightness());
      if (custom_chrome_) {
        UpdateRuntimeViewport();
        RequestFrameAt(Now());
        return 0;
      }
      break;
    case WM_SETTINGCHANGE:
      if (IsInitialized()) UpdateSystemThemeBrightness(QuerySystemThemeBrightness());
      renderer_.UpdateTextLocale();
      UiWindow::UpdateResourceConfiguration(Configuration());
      return 0;
    case WM_DISPLAYCHANGE:
      renderer_.ResetDeviceResources();
      RequestFrameAt(Now());
      return 0;
    case WM_GETOBJECT:
      if (static_cast<LONG>(l_param) == UiaRootObjectId) {
        return accessibility_.HandleGetObject(w_param, l_param);
      }
      break;
    case Win32Accessibility::action_message:
      return accessibility_.HandleActionMessage(l_param);
    case WM_PAINT: {
      if (frame_coordinator_.DeferPaintIfCommitting()) {
        ValidateRect(window, nullptr);
        return 0;
      }
      if (transparent_surface_) {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        EndPaint(window, &paint);
        RequestFrameAt(Now());
        return 0;
      }
      frame_coordinator_.BeginPaint();
      if (committed_frame_ == nullptr ||
          (frame_coordinator_.FrameBuildPending() && !frame_coordinator_.PaintPending())) {
        CommitFrameAndInvalidate();
      } else {
        UpdateRuntimeViewport();
      }
      // A window without a redirection bitmap can have an empty GDI paint clip even with pending damage.
      RECT update_rect{};
      if (transparent_background_) GetUpdateRect(window, &update_rect, FALSE);
      PAINTSTRUCT paint{};
      BeginPaint(window, &paint);
      const RECT& paint_rect = transparent_background_ ? update_rect : paint.rcPaint;
      const auto render_result = committed_frame_ != nullptr
          ? renderer_.Render(window_, dpi_, *committed_frame_, paint_rect) : Win32RenderResult::Skipped;
      if (render_result == Win32RenderResult::Retry || render_result == Win32RenderResult::Recreate) {
        capture_revision_ = 0;
        InvalidateFullWindow();
      }
      EndPaint(window, &paint);
      if (render_result == Win32RenderResult::Presented) capture_revision_ = committed_frame_->revision;
      if (render_result == Win32RenderResult::Presented && platform_views_) {
        platform_views_->DidPresent();
      }
      if (const std::optional<double> deadline = frame_coordinator_.EndPaint(window_ != nullptr)) {
        ScheduleFrame(*deadline, true);
      }
      return 0;
    }
    case kRenderMessage:
      render_message_posted_ = false;
      if (frame_coordinator_.FrameBuildPending()) {
        CommitFrameAndInvalidate();
      }
      return 0;
    case kVsyncMessage:
      if (w_param != vsync_generation_) {
        return 0;
      }
      vsync_requested_ = false;
      if (frame_coordinator_.FrameBuildPending()) {
        CommitFrameAndInvalidate();
      }
      return 0;
    case kWindowCommandMessage:
      ExecuteWindowCommand(static_cast<WindowCommand>(w_param));
      return 0;
    case kFullscreenMessage:
      ApplyFullscreen(w_param != 0);
      return 0;
    case WM_TIMER:
      if (w_param == kTouchpadHorizontalScrollTimer) {
        KillTimer(window, kTouchpadHorizontalScrollTimer);
        if (fallback_touchpad_horizontal_active_) {
          // End horizontal gestures on their own timeout so lingering vertical inertia cannot hold Pager open.
          KillTimer(window, kTouchpadVerticalScrollTimer);
          fallback_touchpad_horizontal_active_ = false;
          fallback_touchpad_vertical_active_ = false;
          static_cast<void>(UiWindow::HandleScrollInput({
              touchpad_last_position_, 0.0F, 0.0F, {}, ScrollInputKind::Touchpad, ScrollInputPhase::End,
          }));
        }
        return 0;
      }
      if (w_param == kTouchpadVerticalScrollTimer) {
        KillTimer(window, kTouchpadVerticalScrollTimer);
        if (fallback_touchpad_vertical_active_) {
          fallback_touchpad_vertical_active_ = false;
          if (!fallback_touchpad_horizontal_active_) {
            static_cast<void>(UiWindow::HandleScrollInput({
                touchpad_last_position_, 0.0F, 0.0F, {}, ScrollInputKind::Touchpad, ScrollInputPhase::End,
            }));
          }
        }
        return 0;
      }
      if (w_param == kFrameTimer) {
        KillTimer(window, kFrameTimer);
        timer_armed_ = false;
        timer_deadline_.reset();
        if (frame_coordinator_.FrameBuildPending()) {
          CommitFrameAndInvalidate();
        }
        return 0;
      }
      break;
    case WM_NCMOUSEMOVE:
      if (custom_chrome_) {
        TrackMouse(MouseTrackingArea::NonClient, window);
        SendPointer(PointerEventType::Move, ScreenPoint(l_param));
      }
      return DefWindowProcW(window, message, w_param, l_param);
    case WM_NCMOUSELEAVE:
      if (mouse_tracking_area_ == MouseTrackingArea::NonClient) {
        mouse_tracking_area_ = MouseTrackingArea::None;
        mouse_tracking_window_ = nullptr;
        if (!pointer_down_) {
          SendPointer(PointerEventType::Cancel, last_pointer_position_);
        }
      }
      return DefWindowProcW(window, message, w_param, l_param);
    case WM_NCLBUTTONDOWN:
      if (custom_chrome_ && w_param == HTMAXBUTTON) {
        if (activatable_) SetFocus(window);
        SetCapture(window);
        pointer_down_ = true;
        SendPointer(PointerEventType::Down, ScreenPoint(l_param));
        return 0;
      }
      break;
    case WM_NCLBUTTONUP:
      if (custom_chrome_ && w_param == HTMAXBUTTON && pointer_down_) {
        SendPointer(PointerEventType::Up, ScreenPoint(l_param));
        pointer_down_ = false;
        if (GetCapture() == window) {
          ReleaseCapture();
        }
        return 0;
      }
      break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      text_input_.ClearPendingResult();
      const bool ime_key = message == WM_KEYDOWN && text_input_.Active() &&
                           (w_param == VK_PROCESSKEY || text_input_.Composing());
      if (!ime_key && SendKey(KeyEventType::Down, w_param, l_param)) {
        return 0;
      }
      // Translate only unhandled presses so a consumed shortcut cannot enqueue WM_CHAR or WM_SYSCHAR.
      MSG key_message{};
      key_message.hwnd = window;
      key_message.message = message;
      key_message.wParam = w_param;
      key_message.lParam = l_param;
      TranslateMessage(&key_message);
      return DefWindowProcW(window, message, w_param, l_param);
    }
    case WM_KEYUP:
    case WM_SYSKEYUP:
      if (message == WM_KEYUP && text_input_.Active() && (w_param == VK_PROCESSKEY || text_input_.Composing())) {
        return DefWindowProcW(window, message, w_param, l_param);
      }
      if (SendKey(KeyEventType::Up, w_param, l_param)) {
        return 0;
      }
      return DefWindowProcW(window, message, w_param, l_param);
    case WM_CHAR:
      return text_input_.CommitCharacter(static_cast<wchar_t>(w_param))
                 ? 0
                 : DefWindowProcW(window, message, w_param, l_param);
    case WM_IME_STARTCOMPOSITION:
      return text_input_.BeginComposition() ? 0 : DefWindowProcW(window, message, w_param, l_param);
    case WM_IME_COMPOSITION:
      return text_input_.UpdateComposition(l_param) ? 0 : DefWindowProcW(window, message, w_param, l_param);
    case WM_IME_ENDCOMPOSITION:
      return text_input_.EndComposition() ? 0 : DefWindowProcW(window, message, w_param, l_param);
    case WM_IME_CHAR:
      if (text_input_.Active()) {
        HUXERUI_DISCARD(text_input_.SuppressCharacter(static_cast<wchar_t>(w_param)));
        return 0;
      }
      break;
    default:
      break;
    }
    return DefWindowProcW(window, message, w_param, l_param);
  }

  static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM w_param, LPARAM l_param) {
    WindowsUiWindow* ui_window = reinterpret_cast<WindowsUiWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
      const auto* create = reinterpret_cast<const CREATESTRUCTW*>(l_param);
      ui_window = static_cast<WindowsUiWindow*>(create->lpCreateParams);
      ui_window->window_ = window;
      ui_window->accessibility_.SetWindow(window);
      ui_window->text_input_.SetWindow(window);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ui_window));
    }
    if (ui_window == nullptr) {
      return DefWindowProcW(window, message, w_param, l_param);
    }

    ExecutionGuard guard(InternalAccess::WindowExecution(*ui_window));
    try {
      return ui_window->HandleMessage(window, message, w_param, l_param);
    } catch (...) {
      if (ui_window->IsInitialized() && !ui_window->initializing_) {
        static_cast<WindowsRuntime&>(ui_window->ApplicationRuntime()).ReportFailure(std::current_exception());
      } else {
        if (!ui_window->initialization_failure_) ui_window->initialization_failure_ = std::current_exception();
        if (message == WM_CREATE) return -1;
      }
      return 0;
    }
  }

  void ApplyPointerCursor() const {
    SetCursor(LoadCursorW(nullptr, Win32PointerCursorResource(pointer_cursor_kind_)));
  }

  HINSTANCE instance_ = nullptr;
  HWND window_ = nullptr;
  WindowsRuntime* registered_runtime_ = nullptr;
  HMONITOR current_monitor_ = nullptr;
  float dpi_ = kDipsPerInch;
  std::optional<WindowedPlacement> windowed_placement_;
  bool custom_chrome_ = false;
  bool utility_window_ = false;
  bool transparent_surface_ = false;
  bool borderless_ = false;
  bool transparent_background_ = false;
  bool activatable_ = true;
  bool resizable_ = true;
  float custom_title_bar_height_ = 0.0F;
  std::optional<Size> minimum_size_;
  std::optional<Size> maximum_size_;
  bool first_nc_calc_ = true;
  bool render_message_posted_ = false;
  bool vsync_requested_ = false;
  WPARAM vsync_generation_ = 0;
  bool timer_armed_ = false;
  std::optional<double> last_frame_commit_time_;
  FrameCoordinator frame_coordinator_;
  MouseTrackingArea mouse_tracking_area_ = MouseTrackingArea::None;
  PointerCursorKind pointer_cursor_kind_ = PointerCursorKind::Default;
  HWND mouse_tracking_window_ = nullptr;
  bool pointer_down_ = false;
  bool polling_direct_manipulation_ = false;
  bool fallback_touchpad_horizontal_active_ = false;
  bool fallback_touchpad_vertical_active_ = false;
  bool dispatching_pointer_event_ = false;
  bool pointer_cancel_deferred_ = false;
  bool transport_drag_ = false;
  std::shared_ptr<WindowDrag> pending_drag_;
  bool performing_close_ = false;
  bool input_blocked_ = false;
  bool enabled_before_input_block_ = true;
  Point last_pointer_position_;
  Point touchpad_last_position_;
  Win32Accessibility accessibility_;
  Win32TextInput text_input_;
  std::exception_ptr initialization_failure_;
  bool initializing_ = true;
  std::optional<double> timer_deadline_;
  const RenderFrame* committed_frame_ = nullptr;
  std::uint64_t capture_revision_ = 0;
  Win32UiThreadDispatcher& ui_dispatcher_;
  std::wstring window_class_name_;
  Win32Api win32_api_;
  Win32DirectManipulation direct_manipulation_;
  Win32SystemTheme system_theme_;
  Win32Renderer renderer_;
  std::unique_ptr<Win32PlatformViews> platform_views_;
  std::unique_ptr<Win32FileDrop> file_drop_;
};

void WindowsRuntime::RefreshDisplays() {
  display_mappings_ = QueryWin32DisplayMappings(win32_api_);
  if (!IsInitialized()) return;
  Runtime::UpdateDisplays(QueryDisplays());
  const std::vector<WindowsUiWindow*> windows = live_windows_;
  for (WindowsUiWindow* window : windows) {
    if (window != nullptr && window->IsInitialized()) {
      ExecutionGuard guard(InternalAccess::WindowExecution(*window));
      window->SyncWindowDisplay(true);
      window->SyncWindowPosition();
    }
  }
}

std::unique_ptr<UiWindow> WindowsRuntime::CreateUiWindow(ViewFactory content, const WindowOptions& options) {
  if (!ui_class_registered_) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    window_icon_ = LoadApplicationIcon(instance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    window_small_icon_ = LoadApplicationIcon(instance, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
    try {
#if HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID
      if (!window_icon_ || !window_small_icon_) {
        throw std::runtime_error("HuxerUI could not load its Windows application icon resource");
      }
#endif
      WindowsUiWindow::RegisterWindowClass(ui_window_class_, window_icon_, window_small_icon_);
    } catch (...) {
      if (window_icon_) DestroyIcon(std::exchange(window_icon_, nullptr));
      if (window_small_icon_) DestroyIcon(std::exchange(window_small_icon_, nullptr));
      throw;
    }
    ui_class_registered_ = true;
  }
  auto window = std::make_unique<WindowsUiWindow>(dispatcher_, ui_window_class_);
  window->Initialize(*this, std::move(content), options);
  if (on_window_ready_) {
    auto ready = std::move(on_window_ready_);
    ready(dispatcher_.Bind(), window->Window());
  }
  window->FinishInitialization();
  return window;
}

int WindowsRuntime::Run() {
  MSG message{};
  int result = 0;
  while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
    WindowsUiWindow::Dispatch(message, ui_window_class_);
  }
  if (failure_) std::rethrow_exception(failure_);
  if (result < 0) throw std::runtime_error("HuxerUI Windows message loop failed");
  return static_cast<int>(message.wParam);
}

int RunWin32PlatformApplication(const Application& application, Win32WindowReady on_window_ready) {
  Win32StartupInput startup = CurrentWin32StartupInput();
  const std::wstring window_class_name = Win32ApplicationWindowClassName();
  // Keep the single-instance lock alive past WindowsRuntime teardown so the facilities window unregisters first.
  Win32SingleInstanceLock single_instance_lock;
  const auto acquire_single_instance = [&](const std::vector<std::wstring>& forward_arguments, bool allow_launch) {
    const std::wstring mutex_name = Win32SingleInstanceMutexName(window_class_name);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (true) {
      if (single_instance_lock.TryAcquire(mutex_name)) {
        return true;
      }
      if (TryForwardWin32ApplicationActivation(window_class_name, forward_arguments, allow_launch)) {
        return false;
      }
      if (std::chrono::steady_clock::now() >= deadline) {
        return false;
      }
      Sleep(25);
    }
  };
  if (application.options.single_instance && !startup.notification_server) {
    if (!acquire_single_instance(startup.arguments, true)) {
      return 0;
    }
  } else if (!application.options.single_instance && !std::holds_alternative<LaunchActivation>(startup.activation) &&
             TryForwardWin32ApplicationActivation(window_class_name, startup.arguments)) {
    return 0;
  }
  Win32COMApartment com_apartment;
  Win32UiThreadDispatcher ui_dispatcher;
  Win32LocalNotificationHost notifications(ui_dispatcher.Bind());
  std::optional<NotificationActivation> notification;
  if (startup.notification_server) {
    notification = notifications.WaitForActivation();
    if (!notification) {
      return 1;
    }
    const ResolvedLocalNotification resolved{.identifier = notification->identifier,
                                             .data = EncodeLocalNotificationData(notification->data)};
    const std::vector<std::wstring> arguments{std::wstring(win32_notification_payload_flag),
                                              EncodeWin32NotificationActivation(resolved)};
    if (application.options.single_instance) {
      if (!acquire_single_instance(arguments, false)) {
        return 0;
      }
    } else if (TryForwardWin32ApplicationActivation(window_class_name, arguments)) {
      return 0;
    }
    startup.activation = LaunchActivation{};
  }
  WindowsRuntime application_runtime(ui_dispatcher, notifications.Transport(), std::move(on_window_ready));
  application_runtime.Start(application, std::move(startup.activation));
  notifications.SetActivationHandler(
      [&application_runtime](NotificationActivation activation) { application_runtime.HandleApplicationActivation(std::move(activation)); });
  if (notification) {
    application_runtime.HandleApplicationActivation(std::move(*notification));
  }
  try {
    ui_dispatcher.Start();
    if (application.options.create_initial_window) {
      UseApplication().OpenWindow(application.root_factory, application.options.window);
    }
    const int result = application_runtime.Run();
    notifications.SetActivationHandler({});
    return result;
  } catch (...) {
    notifications.SetActivationHandler({});
    throw;
  }
}

int RunPlatformApplication(const Application& application) {
  return RunWin32PlatformApplication(application);
}

} // namespace huxerui::detail

namespace huxerui::windows {

HWND NativeWindow(UiWindow& window) {
  static_cast<void>(huxerui::detail::CurrentApplicationRuntime());
  auto* native = dynamic_cast<huxerui::detail::WindowsUiWindow*>(&window);
  return native ? native->BorrowNativeWindow() : nullptr;
}

HWND GetPlatformWindow(const WindowHandle& window) {
  auto* attachment =
      dynamic_cast<huxerui::detail::WindowsUiWindow*>(huxerui::detail::WindowService::AttachedWindow(window));
  return attachment ? attachment->Window() : nullptr;
}

} // namespace huxerui::windows
