#include <windows.h>
#include <msiquery.h>
#include <objbase.h>
#include <msxml.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <dutil.h>
#include <dictutil.h>
#include <BootstrapperApplicationBase.h>
#include <BootstrapperApplication.h>
#include <balutil.h>
#include <strutil.h>
#include <huxerui/app.h>
#include <huxerui/state.h>
#include <huxerui/windows/installer.h>

#include "win32_application_runner.h"
#include "windows_installer_files_in_use.h"
#include "windows_installer_launch.h"

namespace huxerui::detail {

namespace {

using Microsoft::WRL::ComPtr;

std::string WideToUtf8(const wchar_t* value) {
  if (value == nullptr || *value == L'\0') {
    return {};
  }
  const int size = WideCharToMultiByte(CP_UTF8, 0, value, -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) {
    return {};
  }
  std::string result(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, value, -1, result.data(), size, nullptr, nullptr);
  result.pop_back();
  return result;
}

std::string ErrorMessage(HRESULT result) {
  wchar_t* message = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
      static_cast<DWORD>(result), 0, reinterpret_cast<wchar_t*>(&message), 0, nullptr);
  std::string text = length == 0 ? "Windows installation engine operation failed" : WideToUtf8(message);
  if (message != nullptr) {
    LocalFree(message);
  }
  while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) {
    text.pop_back();
  }
  return text;
}

DWORD InstallerExitCode(HRESULT result, BOOTSTRAPPER_APPLY_RESTART restart = BOOTSTRAPPER_APPLY_RESTART_NONE) {
  if (restart == BOOTSTRAPPER_APPLY_RESTART_INITIATED) {
    return SUCCEEDED(result) ? ERROR_SUCCESS_REBOOT_INITIATED : ERROR_FAIL_REBOOT_INITIATED;
  }
  if (restart == BOOTSTRAPPER_APPLY_RESTART_REQUIRED) {
    return SUCCEEDED(result) ? ERROR_SUCCESS_REBOOT_REQUIRED : ERROR_FAIL_REBOOT_REQUIRED;
  }
  if (HRESULT_SEVERITY(result) == SEVERITY_ERROR && HRESULT_FACILITY(result) == FACILITY_WIN32) {
    return HRESULT_CODE(result);
  }
  return static_cast<DWORD>(result);
}

std::optional<std::filesystem::path> ChooseInstallerDestination(HWND owner, const std::filesystem::path& initial) {
  ComPtr<IFileOpenDialog> dialog;
  HRESULT result = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
  if (FAILED(result)) {
    throw std::runtime_error("HuxerUI Windows installer could not create the destination picker: " +
                             ErrorMessage(result));
  }
  FILEOPENDIALOGOPTIONS options = 0;
  result = dialog->GetOptions(&options);
  if (SUCCEEDED(result)) {
    result = dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
  }
  if (FAILED(result)) {
    throw std::runtime_error("HuxerUI Windows installer could not configure the destination picker: " +
                             ErrorMessage(result));
  }
  if (!initial.empty()) {
    ComPtr<IShellItem> initial_folder;
    if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr, IID_PPV_ARGS(&initial_folder)))) {
      dialog->SetFolder(initial_folder.Get());
    }
  }
  result = dialog->Show(owner);
  if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
    return std::nullopt;
  }
  if (FAILED(result)) {
    throw std::runtime_error("HuxerUI Windows installer could not show the destination picker: " +
                             ErrorMessage(result));
  }
  ComPtr<IShellItem> selected_folder;
  result = dialog->GetResult(&selected_folder);
  PWSTR selected_path = nullptr;
  if (SUCCEEDED(result)) {
    result = selected_folder->GetDisplayName(SIGDN_FILESYSPATH, &selected_path);
  }
  std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> released_path(selected_path, &CoTaskMemFree);
  if (FAILED(result) || selected_path == nullptr || *selected_path == L'\0') {
    throw std::runtime_error("HuxerUI Windows installer could not read the selected destination: " +
                             ErrorMessage(FAILED(result) ? result : E_UNEXPECTED));
  }
  return std::filesystem::path(selected_path);
}

bool IsCurrentProcessElevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return false;
  }
  struct TokenCloser {
    HANDLE handle;
    ~TokenCloser() {
      if (handle != nullptr) {
        CloseHandle(handle);
      }
    }
  } closer{token};
  TOKEN_ELEVATION elevation{};
  DWORD size = 0;
  if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)) {
    return false;
  }
  return elevation.TokenIsElevated != 0;
}

bool TryLaunchWithShellToken(const std::filesystem::path& executable, const std::filesystem::path& working_directory,
                             std::wstring& command_line, STARTUPINFOW& startup_info,
                             PROCESS_INFORMATION& process_info) {
  const HWND shell_window = GetShellWindow();
  if (shell_window == nullptr) {
    return false;
  }
  DWORD shell_pid = 0;
  GetWindowThreadProcessId(shell_window, &shell_pid);
  if (shell_pid == 0) {
    return false;
  }
  HANDLE shell_process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, shell_pid);
  if (shell_process == nullptr) {
    return false;
  }
  HANDLE shell_token = nullptr;
  const bool opened = OpenProcessToken(shell_process, TOKEN_DUPLICATE, &shell_token) != FALSE;
  CloseHandle(shell_process);
  if (!opened || shell_token == nullptr) {
    return false;
  }
  HANDLE primary_token = nullptr;
  const bool duplicated =
      DuplicateTokenEx(shell_token,
                       TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT |
                           TOKEN_ADJUST_SESSIONID,
                       nullptr, SecurityImpersonation, TokenPrimary, &primary_token) != FALSE;
  CloseHandle(shell_token);
  if (!duplicated || primary_token == nullptr) {
    return false;
  }
  const bool created =
      CreateProcessWithTokenW(primary_token, 0, executable.c_str(), command_line.data(), CREATE_DEFAULT_ERROR_MODE,
                              nullptr, working_directory.c_str(), &startup_info, &process_info) != FALSE;
  CloseHandle(primary_token);
  return created;
}

void LaunchInstalledExecutable(const std::filesystem::path& executable,
                               const std::filesystem::path& working_directory) {
  std::error_code fs_error;
  if (!std::filesystem::is_regular_file(executable, fs_error)) {
    throw std::runtime_error("HuxerUI Windows installer could not find the installed executable");
  }
  std::wstring command_line = L"\"" + executable.wstring() + L"\"";
  STARTUPINFOW startup_info{};
  startup_info.cb = sizeof(startup_info);
  PROCESS_INFORMATION process_info{};
  bool launched = false;
  if (IsCurrentProcessElevated()) {
    launched = TryLaunchWithShellToken(executable, working_directory, command_line, startup_info, process_info);
  }
  if (!launched) {
    launched = CreateProcessW(executable.c_str(), command_line.data(), nullptr, nullptr, FALSE,
                              CREATE_DEFAULT_ERROR_MODE, nullptr, working_directory.c_str(), &startup_info,
                              &process_info) != FALSE;
  }
  if (launched) {
    CloseHandle(process_info.hThread);
    CloseHandle(process_info.hProcess);
    return;
  }
  const DWORD error = GetLastError();
  if (error == ERROR_ELEVATION_REQUIRED) {
    SHELLEXECUTEINFOW execute_info{};
    execute_info.cbSize = sizeof(execute_info);
    execute_info.fMask = SEE_MASK_FLAG_NO_UI;
    execute_info.lpVerb = L"open";
    execute_info.lpFile = executable.c_str();
    execute_info.lpDirectory = working_directory.c_str();
    execute_info.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&execute_info)) {
      return;
    }
    throw std::runtime_error("HuxerUI Windows installer could not launch the installed application: " +
                             ErrorMessage(HRESULT_FROM_WIN32(GetLastError())));
  }
  throw std::runtime_error("HuxerUI Windows installer could not launch the installed application: " +
                           ErrorMessage(HRESULT_FROM_WIN32(error)));
}

std::optional<windows::InstallerPromptChoice> PromptChoice(int value) {
  switch (value) {
  case IDOK:
    return windows::InstallerPromptChoice::Ok;
  case IDCANCEL:
    return windows::InstallerPromptChoice::Cancel;
  case IDABORT:
    return windows::InstallerPromptChoice::Abort;
  case IDRETRY:
    return windows::InstallerPromptChoice::Retry;
  case IDTRYAGAIN:
    return windows::InstallerPromptChoice::TryAgain;
  case IDIGNORE:
    return windows::InstallerPromptChoice::Ignore;
  case IDYES:
    return windows::InstallerPromptChoice::Yes;
  case IDNO:
    return windows::InstallerPromptChoice::No;
  case IDCONTINUE:
    return windows::InstallerPromptChoice::Continue;
  default:
    return std::nullopt;
  }
}

int NativePromptChoice(windows::InstallerPromptChoice choice) {
  switch (choice) {
  case windows::InstallerPromptChoice::Ok:
    return IDOK;
  case windows::InstallerPromptChoice::Cancel:
    return IDCANCEL;
  case windows::InstallerPromptChoice::Abort:
    return IDABORT;
  case windows::InstallerPromptChoice::Retry:
    return IDRETRY;
  case windows::InstallerPromptChoice::TryAgain:
    return IDTRYAGAIN;
  case windows::InstallerPromptChoice::Ignore:
    return IDIGNORE;
  case windows::InstallerPromptChoice::Yes:
    return IDYES;
  case windows::InstallerPromptChoice::No:
    return IDNO;
  case windows::InstallerPromptChoice::Continue:
    return IDCONTINUE;
  }
  return IDCANCEL;
}

std::vector<windows::InstallerPromptChoice> PromptChoices(DWORD hint) {
  switch (hint & MB_TYPEMASK) {
  case MB_OK:
    return {windows::InstallerPromptChoice::Ok};
  case MB_OKCANCEL:
    return {windows::InstallerPromptChoice::Ok, windows::InstallerPromptChoice::Cancel};
  case MB_ABORTRETRYIGNORE:
    return {windows::InstallerPromptChoice::Abort, windows::InstallerPromptChoice::Retry,
            windows::InstallerPromptChoice::Ignore};
  case MB_YESNOCANCEL:
    return {windows::InstallerPromptChoice::Yes, windows::InstallerPromptChoice::No,
            windows::InstallerPromptChoice::Cancel};
  case MB_YESNO:
    return {windows::InstallerPromptChoice::Yes, windows::InstallerPromptChoice::No};
  case MB_RETRYCANCEL:
    return {windows::InstallerPromptChoice::Retry, windows::InstallerPromptChoice::Cancel};
  case MB_CANCELTRYCONTINUE:
    return {windows::InstallerPromptChoice::Cancel, windows::InstallerPromptChoice::TryAgain,
            windows::InstallerPromptChoice::Continue};
  default:
    return {windows::InstallerPromptChoice::Cancel};
  }
}

// Burn numeric versions may omit trailing zero fields. Invalid and overflowing fields must not
// escape an engine callback as exceptions or be mistaken for an equal version.
std::optional<int> InstallerCompareVersions(std::string_view candidate, std::string_view current) {
  const auto parse = [](std::string_view text, std::array<unsigned long long, 4>& fields) {
    for (std::size_t index = 0; index < fields.size(); ++index) {
      const std::size_t end = text.find('.');
      const std::string_view field = text.substr(0, end);
      if (field.empty()) {
        return false;
      }
      const auto result = std::from_chars(field.data(), field.data() + field.size(), fields[index]);
      if (result.ec != std::errc{} || result.ptr != field.data() + field.size()) {
        return false;
      }
      if (end == std::string_view::npos) {
        return true;
      }
      text.remove_prefix(end + 1);
    }
    return false;
  };
  std::array<unsigned long long, 4> left{};
  std::array<unsigned long long, 4> right{};
  if (!parse(candidate, left) || !parse(current, right)) {
    return std::nullopt;
  }
  return left < right ? -1 : left > right ? 1 : 0;
}

// Maps a detected package state to the observable product state. PRESENT means the detected
// ProductCode belongs to this exact release build, so it reports SameVersion. A superseded package
// during a commanded run still owns a live registration that must be removed — the related bundle
// asked to uninstall itself detects its own MSI as superseded while the newer MSI is being
// installed — so only interactive runs are gated behind NewerVersion.
windows::InstallerProductState
InstallerProductStateForPackage(BOOTSTRAPPER_PACKAGE_STATE package_state, bool preempts) {
  switch (package_state) {
  case BOOTSTRAPPER_PACKAGE_STATE_PRESENT:
    return windows::InstallerProductState::SameVersion;
  case BOOTSTRAPPER_PACKAGE_STATE_ABSENT:
    return windows::InstallerProductState::Absent;
  case BOOTSTRAPPER_PACKAGE_STATE_OBSOLETE:
  case BOOTSTRAPPER_PACKAGE_STATE_SUPERSEDED:
    return preempts ? windows::InstallerProductState::Present : windows::InstallerProductState::NewerVersion;
  default:
    return windows::InstallerProductState::Unknown;
  }
}

// A commanded repair reinstalls the detected registration; it applies to this exact build
// (SameVersion) and to a different, older registration (Present) alike.
bool InstallerRepairIsMeaningful(windows::InstallerProductState product) {
  return product == windows::InstallerProductState::Present ||
         product == windows::InstallerProductState::SameVersion;
}

bool InstallerUninstallIsMeaningful(windows::InstallerProductState product, bool bundle_registered) {
  // The bundle registration can survive removal of its MSI.
  return InstallerRepairIsMeaningful(product) || bundle_registered;
}

std::optional<windows::InstallerAction> InstallerCommandedAction(BOOTSTRAPPER_ACTION action,
                                                                 BOOTSTRAPPER_DISPLAY display,
                                                                 BOOTSTRAPPER_RELATION_TYPE relation) {
  const bool automatic_display = display == BOOTSTRAPPER_DISPLAY_NONE || display == BOOTSTRAPPER_DISPLAY_PASSIVE;
  // Burn also calls the old bundle in embedded mode when restoring it after a failed upgrade.
  const bool embedded_upgrade = display == BOOTSTRAPPER_DISPLAY_EMBEDDED && relation == BOOTSTRAPPER_RELATION_UPGRADE;
  if (!automatic_display && !embedded_upgrade) {
    return std::nullopt;
  }

  switch (action) {
  case BOOTSTRAPPER_ACTION_INSTALL:
    return windows::InstallerAction::Install;
  case BOOTSTRAPPER_ACTION_UNINSTALL:
  case BOOTSTRAPPER_ACTION_UNSAFE_UNINSTALL:
    return windows::InstallerAction::Uninstall;
  case BOOTSTRAPPER_ACTION_REPAIR:
    return windows::InstallerAction::Repair;
  default:
    return std::nullopt;
  }
}

// The hidden window gives Burn an owner during quiet and embedded runs.
class InstallerNativeWindow {
public:
  InstallerNativeWindow()
      : window_(CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"HuxerUI installer", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr)) {}

  ~InstallerNativeWindow() {
    if (window_ != nullptr) {
      DestroyWindow(window_);
    }
  }

  InstallerNativeWindow(const InstallerNativeWindow&) = delete;
  InstallerNativeWindow& operator=(const InstallerNativeWindow&) = delete;

  [[nodiscard]] HWND Handle() const { return window_; }

  [[nodiscard]] DWORD Run() const {
    MSG message{};
    for (;;) {
      const BOOL result = GetMessageW(&message, nullptr, 0, 0);
      if (result == -1) {
        return GetLastError();
      }
      if (result == 0 || (message.hwnd == window_ && message.message == exit_message)) {
        return static_cast<DWORD>(message.wParam);
      }
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }

  [[nodiscard]] static bool RequestExit(HWND window, DWORD exit_code) {
    return PostMessageW(window, exit_message, exit_code, 0) != FALSE;
  }

private:
  static constexpr UINT exit_message = WM_APP + 1;
  HWND window_ = nullptr;
};

class HuxerUIBootstrapperApplication;

std::mutex& CurrentInstallerMutex() {
  static std::mutex mutex;
  return mutex;
}

std::weak_ptr<WindowsInstallerSession>& CurrentInstaller() {
  static std::weak_ptr<WindowsInstallerSession> installer;
  return installer;
}

} // namespace

class WindowsInstallerSession final : public std::enable_shared_from_this<WindowsInstallerSession> {
public:
  WindowsInstallerSession()
      : status_cell_(std::make_shared<StateCell<windows::InstallerStatus>>(windows::InstallerStatus{})) {}

  [[nodiscard]] windows::InstallerStatus Status() const {
    ObserveState(status_cell_);
    return status_cell_->value;
  }

  void Bind(HuxerUIBootstrapperApplication& application, UiThreadDispatcher dispatcher, HWND window) {
    if (!dispatcher || window == nullptr) {
      throw std::logic_error("HuxerUI Windows installer requires an attached UI dispatcher and window");
    }
    bool run_commanded = false;
    bool close_window = false;
    {
      std::lock_guard lock(mutex_);
      application_ = &application;
      dispatcher_ = std::move(dispatcher);
      window_ = window;
      run_commanded = pending_commanded_action_;
      pending_commanded_action_ = false;
      close_window = close_pending_;
      close_pending_ = false;
    }
    SchedulePublish();
    if (run_commanded) {
      RunCommandedAction();
    } else if (close_window) {
      CloseInstallerWindow();
    }
  }

  void BindHeadless(HuxerUIBootstrapperApplication& application, HWND window) {
    std::lock_guard lock(mutex_);
    application_ = &application;
    window_ = window;
  }

  void Install(windows::InstallerInstallOptions options);
  [[nodiscard]] std::optional<std::filesystem::path> ChooseDestination(const std::filesystem::path& initial) const;
  void Repair();
  void Uninstall();

  // Captures the engine command once at application creation, before detection starts.
  void SetCommand(const BOOTSTRAPPER_COMMAND& command) {
    command_action_ = command.action;
    command_display_ = command.display;
    command_relation_ = command.relationType;
  }

  [[nodiscard]] bool CommandPreemptsInteraction() const {
    return RunsHeadless() || command_display_ == BOOTSTRAPPER_DISPLAY_PASSIVE;
  }

  [[nodiscard]] bool RunsHeadless() const {
    return command_display_ == BOOTSTRAPPER_DISPLAY_EMBEDDED || command_display_ == BOOTSTRAPPER_DISPLAY_NONE;
  }

  [[nodiscard]] bool RunsEmbedded() const {
    return command_display_ == BOOTSTRAPPER_DISPLAY_EMBEDDED;
  }

  void Cancel();
  void Launch(const std::filesystem::path& executable) const;

  void SetDefaults(std::filesystem::path destination, bool create_desktop_shortcut) {
    Mutate([destination = std::move(destination), create_desktop_shortcut](windows::InstallerStatus& status) mutable {
      status.default_destination = std::move(destination);
      status.default_create_desktop_shortcut = create_desktop_shortcut;
    });
  }

  void Respond(std::uint64_t prompt_id, windows::InstallerPromptChoice choice) {
    {
      std::lock_guard lock(mutex_);
      if (ui_closed_ || !status_.prompt || status_.prompt->id != prompt_id ||
          std::find(status_.prompt->choices.begin(), status_.prompt->choices.end(), choice) ==
              status_.prompt->choices.end()) {
        return;
      }
      if (status_.prompt->kind != windows::InstallerPromptKind::Restart) {
        prompt_response_ = choice;
        prompt_condition_.notify_all();
        return;
      }
      restart_confirmed_ = choice == windows::InstallerPromptChoice::Yes;
      status_.prompt.reset();
    }
    SchedulePublish();
    CloseInstallerWindow();
  }

  void Detecting(BOOTSTRAPPER_REGISTRATION_TYPE registration_type) {
    // Written once before package detection starts and read-only afterwards.
    bundle_registered_ = registration_type != BOOTSTRAPPER_REGISTRATION_TYPE_NONE;
    related_version_comparison_.reset();
    Mutate([](windows::InstallerStatus& status) {
      status.phase = windows::InstallerPhase::Detecting;
      status.product = windows::InstallerProductState::Unknown;
      status.failure.reset();
    });
  }

  void PackageDetected(HRESULT result, BOOTSTRAPPER_PACKAGE_STATE package_state) {
    if (FAILED(result)) {
      Fail(result);
      return;
    }
    const bool preempts = CommandPreemptsInteraction();
    Mutate([package_state, preempts](windows::InstallerStatus& status) {
      if (status.product == windows::InstallerProductState::NewerVersion) {
        return;
      }
      const windows::InstallerProductState detected = InstallerProductStateForPackage(package_state, preempts);
      if (detected != windows::InstallerProductState::Unknown) {
        status.product = detected;
      }
    });
  }

  void DetectionComplete(HRESULT result) {
    if (FAILED(result)) {
      Fail(result);
      return;
    }
    Mutate([comparison = related_version_comparison_](windows::InstallerStatus& status) {
      using windows::InstallerProductState;
      if (comparison && status.product != InstallerProductState::NewerVersion) {
        if (*comparison > 0) {
          status.product = InstallerProductState::NewerVersion;
        } else if (*comparison == 0) {
          status.product = InstallerProductState::SameVersion;
        } else if (status.product == InstallerProductState::Unknown || status.product == InstallerProductState::Absent) {
          status.product = InstallerProductState::Present;
        }
      }
      status.phase = windows::InstallerPhase::Ready;
      status.progress = 0.0F;
    });
    RunCommandedAction();
  }

  void RelatedBundleDetected(BOOTSTRAPPER_RELATION_TYPE relation, std::string_view version) {
    if (relation != BOOTSTRAPPER_RELATION_UPGRADE) {
      return;
    }
    const auto comparison = InstallerCompareVersions(version, bundle_version_);
    // Automatic upgrade steps act on this bundle's own registration.
    if (!comparison || (CommandPreemptsInteraction() && *comparison >= 0)) {
      return;
    }
    if (!related_version_comparison_ || *comparison > *related_version_comparison_) {
      related_version_comparison_ = comparison;
    }
  }

  // Written once by OnCreate before the engine starts detecting; read on the engine thread only.
  void SetBundleVersion(std::string version) {
    bundle_version_ = std::move(version);
  }

  void ApplyStarted(DWORD phases) {
    Mutate([this, phases](windows::InstallerStatus& status) {
      apply_phases_ = phases;
      cache_progress_ = 0;
      execute_progress_ = 0;
      detailed_progress_reported_ = false;
      status.phase = cancel_requested_ ? windows::InstallerPhase::Canceling : windows::InstallerPhase::Applying;
      status.progress = 0.0F;
      status.current_package.clear();
      status.failure.reset();
    });
  }

  DWORD UpdateCacheProgress(DWORD overall_percentage) {
    return UpdateDetailedProgress(cache_progress_, overall_percentage);
  }

  DWORD UpdateExecuteProgress(DWORD overall_percentage) {
    return UpdateDetailedProgress(execute_progress_, overall_percentage);
  }

  void FallbackProgress(DWORD overall_percentage) {
    std::lock_guard lock(mutex_);
    if (detailed_progress_reported_) {
      return;
    }
    const DWORD clamped = std::min<DWORD>(overall_percentage, 100);
    const float normalized = static_cast<float>(clamped) / 100.0F;
    if (status_.progress != normalized) {
      status_.progress = normalized;
      SchedulePublishLocked();
    }
  }

  [[nodiscard]] std::optional<DWORD> DetailedProgressPercent() const {
    std::lock_guard lock(mutex_);
    if (!detailed_progress_reported_) {
      return std::nullopt;
    }
    return CombinedProgressPercentLocked();
  }

  void PackageStarted(const wchar_t* package) {
    std::string name = WideToUtf8(package);
    std::lock_guard lock(mutex_);
    if (status_.current_package != name) {
      status_.current_package = std::move(name);
      SchedulePublishLocked();
    }
  }

  void ApplyComplete(HRESULT result, BOOTSTRAPPER_APPLY_RESTART restart, bool allow_restart_prompt) {
    const DWORD exit_code = InstallerExitCode(result, restart);
    {
      std::lock_guard lock(mutex_);
      status_.prompt.reset();
      status_.current_package.clear();
      status_.restart = restart == BOOTSTRAPPER_APPLY_RESTART_NONE ? windows::InstallerRestart::None
                                                                   : windows::InstallerRestart::Required;
      restart_exit_code_ = restart == BOOTSTRAPPER_APPLY_RESTART_NONE ? std::nullopt : std::optional{exit_code};
      if (result == HRESULT_FROM_WIN32(ERROR_INSTALL_USEREXIT)) {
        status_.phase = windows::InstallerPhase::Canceled;
        status_.failure.reset();
      } else if (FAILED(result)) {
        SetFailureLocked(result, ErrorMessage(result));
      } else {
        status_.phase = windows::InstallerPhase::Completed;
        status_.progress = 1.0F;
        status_.failure.reset();
        if (restart == BOOTSTRAPPER_APPLY_RESTART_REQUIRED && allow_restart_prompt && !ui_closed_ &&
            command_display_ == BOOTSTRAPPER_DISPLAY_FULL && command_relation_ == BOOTSTRAPPER_RELATION_NONE) {
          using windows::InstallerPromptChoice;
          status_.prompt = windows::InstallerPrompt{
              next_prompt_id_++,
              windows::InstallerPromptKind::Restart,
              {},
              {InstallerPromptChoice::No, InstallerPromptChoice::Yes},
              InstallerPromptChoice::No,
          };
        }
      }
      prompt_response_ = windows::InstallerPromptChoice::Cancel;
      prompt_condition_.notify_all();
    }
    SchedulePublish();
    FinishRun(exit_code);
  }

  int Ask(windows::InstallerPromptKind kind, std::string message, std::vector<windows::InstallerPromptChoice> choices,
          std::optional<windows::InstallerPromptChoice> recommended) {
    std::unique_lock lock(mutex_);
    const std::uint64_t id = next_prompt_id_++;
    status_.prompt = windows::InstallerPrompt{id, kind, std::move(message), std::move(choices), recommended};
    prompt_response_.reset();
    SchedulePublishLocked();
    prompt_condition_.wait(lock, [this] { return prompt_response_.has_value() || cancel_requested_ || ui_closed_; });
    const windows::InstallerPromptChoice response = prompt_response_.value_or(windows::InstallerPromptChoice::Cancel);
    prompt_response_.reset();
    status_.prompt.reset();
    SchedulePublishLocked();
    return NativePromptChoice(response);
  }

  void PlanComplete(HRESULT result);

  void UiExited(DWORD exit_code) {
    bool active = false;
    DWORD engine_exit_code = exit_code;
    {
      std::lock_guard lock(mutex_);
      ui_closed_ = true;
      window_ = nullptr;
      active = status_.phase == windows::InstallerPhase::Planning ||
               status_.phase == windows::InstallerPhase::Applying ||
               status_.phase == windows::InstallerPhase::Canceling;
      if (active) {
        cancel_requested_ = true;
        status_.phase = windows::InstallerPhase::Canceling;
      } else if (restart_exit_code_) {
        engine_exit_code = *restart_exit_code_;
      } else if (status_.phase == windows::InstallerPhase::Failed && status_.failure) {
        engine_exit_code = InstallerExitCode(static_cast<HRESULT>(status_.failure->code));
      } else if (status_.phase == windows::InstallerPhase::Canceled) {
        engine_exit_code = ERROR_INSTALL_USEREXIT;
      }
      prompt_response_ = windows::InstallerPromptChoice::Cancel;
      prompt_condition_.notify_all();
    }
    if (active) {
      Cancel();
    } else {
      Quit(engine_exit_code);
    }
  }

  [[nodiscard]] bool UiLoopExited() const {
    std::lock_guard lock(mutex_);
    return ui_closed_;
  }

  bool RestartConfirmed() const {
    std::lock_guard lock(mutex_);
    return restart_confirmed_;
  }

  void Fail(HRESULT result, std::string message = {}) {
    {
      std::lock_guard lock(mutex_);
      if (message.empty()) {
        message = ErrorMessage(result);
      }
      SetFailureLocked(result, std::move(message));
    }
    SchedulePublish();
    FinishRun(InstallerExitCode(result));
  }

private:
  void Start(windows::InstallerAction action, windows::InstallerInstallOptions options);
  void Quit(DWORD exit_code);

  void FinishRun(DWORD exit_code) {
    if (RunsHeadless() || UiLoopExited()) {
      Quit(exit_code);
    } else if (CommandPreemptsInteraction()) {
      CloseInstallerWindow();
    }
  }

  // Close on the UI thread so UiExited can quit Burn after the window loop returns.
  void CloseInstallerWindow() {
    UiThreadDispatcher dispatcher;
    HWND window = nullptr;
    {
      std::lock_guard lock(mutex_);
      if (ui_closed_) {
        // The UI thread already exited and UiExited performed the engine quit; the window handle
        // must not be messaged anymore.
        return;
      }
      if (!dispatcher_ || window_ == nullptr) {
        close_pending_ = true;
        return;
      }
      dispatcher = dispatcher_;
      window = window_;
    }
    if (dispatcher && window != nullptr) {
      dispatcher([window] { SendMessageW(window, WM_CLOSE, 0, 0); });
    }
  }

  // Starts the commanded action after detection when the engine command leaves no user to click.
  // Repair of an absent product and uninstall of a product with no registration left have nothing
  // to do, so the run ends quietly instead of parking an unreachable page.
  void RunCommandedAction() {
    if (!CommandPreemptsInteraction()) {
      return;
    }
    {
      std::lock_guard lock(mutex_);
      if (!RunsHeadless() && (application_ == nullptr || window_ == nullptr)) {
        pending_commanded_action_ = true;
        return;
      }
      pending_commanded_action_ = false;
    }
    const std::optional<windows::InstallerAction> action =
        InstallerCommandedAction(command_action_, command_display_, command_relation_);
    if (!action) {
      Fail(E_NOTIMPL, "HuxerUI Windows installer does not support this automatic action");
      return;
    }
    windows::InstallerProductState product = windows::InstallerProductState::Unknown;
    {
      std::lock_guard lock(mutex_);
      product = status_.product;
    }
    if (*action == windows::InstallerAction::Repair && !InstallerRepairIsMeaningful(product)) {
      FinishRun(0);
      return;
    }
    if (*action == windows::InstallerAction::Uninstall &&
        !InstallerUninstallIsMeaningful(product, bundle_registered_)) {
      FinishRun(0);
      return;
    }
    try {
      Start(*action, {});
    } catch (const std::logic_error& error) {
      Fail(E_FAIL, error.what());
    }
  }

  template <class Function> void Mutate(Function&& mutation) {
    {
      std::lock_guard lock(mutex_);
      std::forward<Function>(mutation)(status_);
    }
    SchedulePublish();
  }

  void SetFailureLocked(HRESULT result, std::string message) {
    status_.phase = windows::InstallerPhase::Failed;
    status_.failure = windows::InstallerFailure{static_cast<std::uint32_t>(result), std::move(message)};
  }

  void SchedulePublish() {
    std::lock_guard lock(mutex_);
    SchedulePublishLocked();
  }

  void SchedulePublishLocked() {
    if (publish_scheduled_ || !dispatcher_) {
      return;
    }
    publish_scheduled_ = true;
    const std::weak_ptr<WindowsInstallerSession> weak = weak_from_this();
    dispatcher_([weak] {
      if (const std::shared_ptr<WindowsInstallerSession> session = weak.lock()) {
        session->PublishOnUiThread();
      }
    });
  }

  /// Copies the latest locked installer status into observable State on the application thread.
  void PublishOnUiThread() {
    windows::InstallerStatus status;
    {
      std::lock_guard lock(mutex_);
      publish_scheduled_ = false;
      status = status_;
    }
    status_cell_->value = std::move(status);
    ++status_cell_->version;
    NotifyState(status_cell_);
  }

  // Match WixStandardBootstrapperApplication's 30% cache / 70% execute split when both phases run.
  static constexpr DWORD kCacheProgressWeight = 30;
  static constexpr DWORD kExecuteProgressWeight = 100 - kCacheProgressWeight;

  DWORD UpdateDetailedProgress(DWORD& phase_progress, DWORD overall_percentage) {
    std::lock_guard lock(mutex_);
    detailed_progress_reported_ = true;
    phase_progress = std::min<DWORD>(overall_percentage, 100);
    const float normalized = CombinedProgressLocked();
    if (status_.progress != normalized) {
      status_.progress = normalized;
      SchedulePublishLocked();
    }
    return CombinedProgressPercentLocked();
  }

  [[nodiscard]] float CombinedProgressLocked() const {
    const DWORD cache = std::min<DWORD>(cache_progress_, 100);
    const DWORD execute = std::min<DWORD>(execute_progress_, 100);
    if (apply_phases_ >= 2) {
      return (static_cast<float>(cache) * static_cast<float>(kCacheProgressWeight) +
              static_cast<float>(execute) * static_cast<float>(kExecuteProgressWeight)) /
             10000.0F;
    }
    return static_cast<float>(std::min<DWORD>(cache + execute, 100)) / 100.0F;
  }

  [[nodiscard]] DWORD CombinedProgressPercentLocked() const {
    const DWORD cache = std::min<DWORD>(cache_progress_, 100);
    const DWORD execute = std::min<DWORD>(execute_progress_, 100);
    if (apply_phases_ >= 2) {
      return (cache * kCacheProgressWeight + execute * kExecuteProgressWeight + 50) / 100;
    }
    return std::min<DWORD>(cache + execute, 100);
  }

  mutable std::mutex mutex_;
  std::condition_variable prompt_condition_;
  windows::InstallerStatus status_;
  DWORD apply_phases_ = 0;
  DWORD cache_progress_ = 0;
  DWORD execute_progress_ = 0;
  bool detailed_progress_reported_ = false;
  std::optional<DWORD> restart_exit_code_;
  bool restart_confirmed_ = false;
  // Written once by SetCommand before the engine starts detecting and read-only afterwards, so
  // the helpers above intentionally skip the mutex. bundle_registered_ is likewise written once
  // by Detecting before package detection starts.
  BOOTSTRAPPER_ACTION command_action_ = BOOTSTRAPPER_ACTION_UNKNOWN;
  BOOTSTRAPPER_DISPLAY command_display_ = BOOTSTRAPPER_DISPLAY_UNKNOWN;
  BOOTSTRAPPER_RELATION_TYPE command_relation_ = BOOTSTRAPPER_RELATION_NONE;
  bool bundle_registered_ = false;
  // Detection inputs written by engine-thread callbacks and read by DetectionComplete on the same
  // thread, so they need no mutex under Burn's single detection thread.
  std::string bundle_version_;
  std::optional<int> related_version_comparison_;
  std::shared_ptr<StateCell<windows::InstallerStatus>> status_cell_;
  UiThreadDispatcher dispatcher_;
  HuxerUIBootstrapperApplication* application_ = nullptr;
  HWND window_ = nullptr;
  std::optional<windows::InstallerPromptChoice> prompt_response_;
  std::uint64_t next_prompt_id_ = 1;
  bool publish_scheduled_ = false;
  bool pending_commanded_action_ = false;
  bool close_pending_ = false;
  bool cancel_requested_ = false;
  bool ui_closed_ = false;
  // Set by the first delivered engine quit so terminal paths racing with the UI exit cannot
  // request duplicate quits.
  bool engine_quit_started_ = false;
};

namespace {

class HuxerUIBootstrapperApplication final : public CBootstrapperApplicationBase {
public:
  explicit HuxerUIBootstrapperApplication(std::shared_ptr<WindowsInstallerSession> session)
      : session_(std::move(session)) {}

  STDMETHODIMP OnCreate(IBootstrapperEngine* pEngine, BOOTSTRAPPER_COMMAND* pCommand) override {
    if (pCommand != nullptr) {
      session_->SetCommand(*pCommand);
    }
    const HRESULT created = CBootstrapperApplicationBase::OnCreate(pEngine, pCommand);
    if (SUCCEEDED(created)) {
      session_->SetBundleVersion(EngineVariableString(L"WixBundleVersion"));
      LONGLONG auto_close = 0;
      auto_close_applications_ =
          SUCCEEDED(m_pEngine->GetVariableNumeric(L"HuxerUIAutoCloseApplications", &auto_close)) && auto_close == 1;
    }
    return created;
  }

  STDMETHODIMP OnStartup() override {
    AddRef();
    ui_thread_ = CreateThread(nullptr, 0, session_->RunsHeadless() ? RunHeadless : RunUi, this, 0, nullptr);
    if (ui_thread_ == nullptr) {
      const HRESULT result = HRESULT_FROM_WIN32(GetLastError());
      Release();
      return result;
    }
    return S_OK;
  }

  STDMETHODIMP OnShutdown(BOOTSTRAPPER_SHUTDOWN_ACTION* action) override {
    if (ui_thread_ != nullptr) {
      // UiExited calls Engine::Quit after the window loop returns. Burn can synchronously enter
      // OnShutdown from that call, while the UI thread is still inside Quit. Waiting for the
      // thread here then waits for the very call that cannot return until OnShutdown finishes.
      // The UI loop is already gone in this case; RunUi keeps this BA alive across Quit.
      if (!session_->UiLoopExited()) {
        WaitForSingleObject(ui_thread_, INFINITE);
      }
      CloseHandle(ui_thread_);
      ui_thread_ = nullptr;
    }
    *action = session_->RestartConfirmed() ? BOOTSTRAPPER_SHUTDOWN_ACTION_RESTART : BOOTSTRAPPER_SHUTDOWN_ACTION_NONE;
    return S_OK;
  }

  STDMETHODIMP OnDetectBegin(BOOL cached, BOOTSTRAPPER_REGISTRATION_TYPE registration_type, DWORD packages,
                             BOOL* cancel) override {
    session_->Detecting(registration_type);
    return CBootstrapperApplicationBase::OnDetectBegin(cached, registration_type, packages, cancel);
  }

  STDMETHODIMP OnDetectPackageComplete(const wchar_t* package, HRESULT result, BOOTSTRAPPER_PACKAGE_STATE state,
                                        BOOL cached) override {
    session_->PackageDetected(result, state);
    return CBootstrapperApplicationBase::OnDetectPackageComplete(package, result, state, cached);
  }

  STDMETHODIMP OnDetectRelatedBundle(const wchar_t* bundle, BOOTSTRAPPER_RELATION_TYPE relation,
                                     const wchar_t* tag, BOOL per_machine, const wchar_t* version,
                                     BOOL missing_from_cache, BOOL* cancel) override {
    session_->RelatedBundleDetected(relation, WideToUtf8(version));
    return CBootstrapperApplicationBase::OnDetectRelatedBundle(bundle, relation, tag, per_machine, version,
                                                               missing_from_cache, cancel);
  }

  STDMETHODIMP OnDetectComplete(HRESULT result, BOOL eligible_for_cleanup) override {
    session_->DetectionComplete(result);
    return CBootstrapperApplicationBase::OnDetectComplete(result, eligible_for_cleanup);
  }

  STDMETHODIMP OnPlanComplete(HRESULT result) override {
    session_->PlanComplete(result);
    return CBootstrapperApplicationBase::OnPlanComplete(result);
  }

  STDMETHODIMP OnApplyBegin(DWORD phases, BOOL* cancel) override {
    auto_close_attempted_ = false;
    session_->ApplyStarted(phases);
    return CBootstrapperApplicationBase::OnApplyBegin(phases, cancel);
  }

  STDMETHODIMP OnProgress(DWORD progress, DWORD overall_progress, BOOL* cancel) override {
    session_->FallbackProgress(overall_progress);
    if (session_->RunsEmbedded()) {
      if (const std::optional<DWORD> combined = session_->DetailedProgressPercent()) {
        return SendEmbeddedProgressUpdate(*combined, *combined, cancel);
      }
    }
    return CBootstrapperApplicationBase::OnProgress(progress, overall_progress, cancel);
  }

  STDMETHODIMP OnCachePackageBegin(const wchar_t* package, DWORD payloads, DWORD64 size, BOOL vital,
                                   BOOL* cancel) override {
    if (package != nullptr && *package != L'\0') {
      session_->PackageStarted(package);
    }
    return CBootstrapperApplicationBase::OnCachePackageBegin(package, payloads, size, vital, cancel);
  }

  STDMETHODIMP OnCacheAcquireProgress(const wchar_t* package_or_container, const wchar_t* payload, DWORD64 progress,
                                      DWORD64 total, DWORD overall_percentage, BOOL* cancel) override {
    const DWORD combined = session_->UpdateCacheProgress(overall_percentage);
    if (session_->RunsEmbedded()) {
      return SendEmbeddedProgressUpdate(std::min<DWORD>(overall_percentage, 100), combined, cancel);
    }
    return CBootstrapperApplicationBase::OnCacheAcquireProgress(package_or_container, payload, progress, total,
                                                                overall_percentage, cancel);
  }

  STDMETHODIMP OnCacheContainerOrPayloadVerifyProgress(const wchar_t* package_or_container, const wchar_t* payload,
                                                       DWORD64 progress, DWORD64 total, DWORD overall_percentage,
                                                       BOOL* cancel) override {
    const DWORD combined = session_->UpdateCacheProgress(overall_percentage);
    if (session_->RunsEmbedded()) {
      return SendEmbeddedProgressUpdate(std::min<DWORD>(overall_percentage, 100), combined, cancel);
    }
    return CBootstrapperApplicationBase::OnCacheContainerOrPayloadVerifyProgress(
        package_or_container, payload, progress, total, overall_percentage, cancel);
  }

  STDMETHODIMP OnCachePayloadExtractProgress(const wchar_t* package_or_container, const wchar_t* payload,
                                             DWORD64 progress, DWORD64 total, DWORD overall_percentage,
                                             BOOL* cancel) override {
    const DWORD combined = session_->UpdateCacheProgress(overall_percentage);
    if (session_->RunsEmbedded()) {
      return SendEmbeddedProgressUpdate(std::min<DWORD>(overall_percentage, 100), combined, cancel);
    }
    return CBootstrapperApplicationBase::OnCachePayloadExtractProgress(package_or_container, payload, progress, total,
                                                                       overall_percentage, cancel);
  }

  STDMETHODIMP OnCacheVerifyProgress(const wchar_t* package_or_container, const wchar_t* payload, DWORD64 progress,
                                     DWORD64 total, DWORD overall_percentage, BOOTSTRAPPER_CACHE_VERIFY_STEP step,
                                     BOOL* cancel) override {
    const DWORD combined = session_->UpdateCacheProgress(overall_percentage);
    if (session_->RunsEmbedded()) {
      return SendEmbeddedProgressUpdate(std::min<DWORD>(overall_percentage, 100), combined, cancel);
    }
    return CBootstrapperApplicationBase::OnCacheVerifyProgress(package_or_container, payload, progress, total,
                                                               overall_percentage, step, cancel);
  }

  STDMETHODIMP OnCacheComplete(HRESULT result) override {
    session_->UpdateCacheProgress(SUCCEEDED(result) ? 100 : 0);
    return CBootstrapperApplicationBase::OnCacheComplete(result);
  }

  STDMETHODIMP OnExecutePackageBegin(const wchar_t* package, BOOL execute, BOOTSTRAPPER_ACTION_STATE action,
                                      INSTALLUILEVEL ui_level, BOOL disable_external_ui, BOOL* cancel) override {
    session_->PackageStarted(package);
    return CBootstrapperApplicationBase::OnExecutePackageBegin(package, execute, action, ui_level, disable_external_ui,
                                                               cancel);
  }

  STDMETHODIMP OnExecuteProgress(const wchar_t* package, DWORD progress_percentage, DWORD overall_progress_percentage,
                                 BOOL* cancel) override {
    const DWORD combined = session_->UpdateExecuteProgress(overall_progress_percentage);
    if (session_->RunsEmbedded()) {
      return SendEmbeddedProgressUpdate(std::min<DWORD>(progress_percentage, 100), combined, cancel);
    }
    return CBootstrapperApplicationBase::OnExecuteProgress(package, progress_percentage, overall_progress_percentage,
                                                           cancel);
  }

  STDMETHODIMP OnExecuteComplete(HRESULT result) override {
    if (SUCCEEDED(result)) {
      session_->UpdateExecuteProgress(100);
    }
    return CBootstrapperApplicationBase::OnExecuteComplete(result);
  }

  STDMETHODIMP OnError(BOOTSTRAPPER_ERROR_TYPE type, const wchar_t* package, DWORD code, const wchar_t* message,
                       DWORD ui_hint, DWORD data_count, const wchar_t** data, int recommendation,
                       int* result) override {
    int engine_result = recommendation;
    const HRESULT engine_status = CBootstrapperApplicationBase::OnError(
        type, package, code, message, ui_hint, data_count, data, recommendation, &engine_result);
    if (FAILED(engine_status)) {
      return engine_status;
    }
    if (session_->CommandPreemptsInteraction()) {
      // No local user can answer: the base implementation already resolved the response (embedded
      // runs answer through the parent bundle via SendEmbeddedError), so return it deterministically
      // instead of blocking on a prompt nobody can click.
      *result = engine_result;
      return S_OK;
    }
    std::vector<windows::InstallerPromptChoice> choices = PromptChoices(ui_hint);
    // Never offer ignore-and-continue for engine errors: ignoring a failed uninstall or write can
    // leave both the old and new program files behind, which is a direct source of upgrade residue.
    // An error must either retry or abort the complete operation.
    std::erase(choices, windows::InstallerPromptChoice::Ignore);
    std::optional<windows::InstallerPromptChoice> recommended = PromptChoice(recommendation);
    if (recommended && std::find(choices.begin(), choices.end(), *recommended) == choices.end()) {
      recommended.reset();
    }
    *result = session_->Ask(windows::InstallerPromptKind::Error, WideToUtf8(message), choices, recommended);
    return S_OK;
  }

  STDMETHODIMP OnExecuteFilesInUse(const wchar_t* package, DWORD file_count, const wchar_t** files, int recommendation,
                                   BOOTSTRAPPER_FILES_IN_USE_TYPE source, int* result) override {
    const HRESULT engine_status =
        CBootstrapperApplicationBase::OnExecuteFilesInUse(package, file_count, files, recommendation, source, result);
    if (FAILED(engine_status)) {
      return engine_status;
    }
    if (CheckCanceled()) {
      *result = IDCANCEL;
      return S_OK;
    }
    const bool restart_manager = source == BOOTSTRAPPER_FILES_IN_USE_TYPE_MSI_RM;
    if (restart_manager && auto_close_applications_ && !auto_close_attempted_) {
      auto_close_attempted_ = true;
      *result = IDOK;
      return S_OK;
    }
    if (session_->CommandPreemptsInteraction()) {
      // Deterministic noninteractive policy: keep the engine/base resolution (the recommendation,
      // or IDCANCEL once canceled) instead of blocking on a prompt nobody can click.
      return S_OK;
    }
    using windows::InstallerPromptChoice;
    std::vector<InstallerPromptChoice> choices{
        InstallerPromptChoice::Retry,
        InstallerPromptChoice::Ignore,
        InstallerPromptChoice::Cancel,
    };
    if (restart_manager) {
      choices.insert(choices.begin(), InstallerPromptChoice::Ok);
    }
    std::optional<windows::InstallerPromptChoice> recommended = PromptChoice(recommendation);
    if (recommended && std::find(choices.begin(), choices.end(), *recommended) == choices.end()) {
      recommended.reset();
    }
    const bool paired_fields = source == BOOTSTRAPPER_FILES_IN_USE_TYPE_MSI || restart_manager;
    const std::wstring names = InstallerFilesInUseNames(files, file_count, paired_fields);
    *result = session_->Ask(windows::InstallerPromptKind::FilesInUse, WideToUtf8(names.c_str()), std::move(choices),
                            recommended);
    return S_OK;
  }

  STDMETHODIMP OnApplyComplete(HRESULT result, BOOTSTRAPPER_APPLY_RESTART restart,
                               BOOTSTRAPPER_APPLYCOMPLETE_ACTION,
                               BOOTSTRAPPER_APPLYCOMPLETE_ACTION* action) override {
    // The engine callback returns before the user decides whether to restart.
    *action = BOOTSTRAPPER_APPLYCOMPLETE_ACTION_NONE;
    session_->ApplyComplete(result, restart, m_BalInfoCommand.restart != BAL_INFO_RESTART_NEVER);
    return S_OK;
  }

  HRESULT Detect(HWND window) {
    return m_pEngine->Detect(window);
  }

  HRESULT Plan(BOOTSTRAPPER_ACTION action) {
    return m_pEngine->Plan(action);
  }

  HRESULT Apply(HWND window) {
    return m_pEngine->Apply(window);
  }

  std::filesystem::path DefaultDestination() {
    LPWSTR formatted_path = nullptr;
    const HRESULT result = BalFormatStringFromEngine(m_pEngine, L"[InstallFolder]", &formatted_path);
    std::unique_ptr<wchar_t, decltype(&StrFree)> released_path(formatted_path, &StrFree);
    if (FAILED(result) || formatted_path == nullptr || *formatted_path == L'\0') {
      throw std::runtime_error("HuxerUI Windows installer could not resolve the default destination: " +
                               ErrorMessage(FAILED(result) ? result : E_UNEXPECTED));
    }
    std::filesystem::path destination(formatted_path);
    if (!destination.is_absolute()) {
      throw std::runtime_error("HuxerUI Windows installer default destination must resolve to an absolute path");
    }
    return destination;
  }

  bool DefaultCreateDesktopShortcut() {
    LONGLONG value = 0;
    const HRESULT result = m_pEngine->GetVariableNumeric(L"CreateDesktopShortcut", &value);
    if (FAILED(result)) {
      throw std::runtime_error("HuxerUI Windows installer could not resolve the desktop shortcut default: " +
                               ErrorMessage(result));
    }
    return value != 0;
  }

  // Reads one engine string variable with the two-call size probe. A missing variable yields an
  // empty string instead of an error: WixBundleVersion is absent in layout/design runs.
  std::string EngineVariableString(const wchar_t* variable) {
    SIZE_T length = 0;
    const HRESULT probe = m_pEngine->GetVariableString(variable, nullptr, &length);
    if ((FAILED(probe) && probe != E_MOREDATA) || length == 0) {
      return {};
    }
    // Burn reports the character count without the terminating null.
    ++length;
    std::wstring value(length, L'\0');
    if (FAILED(m_pEngine->GetVariableString(variable, value.data(), &length))) {
      return {};
    }
    while (!value.empty() && value.back() == L'\0') {
      value.pop_back();
    }
    return WideToUtf8(value.c_str());
  }

  HRESULT SetInstallFolder(const std::filesystem::path& destination) {
    return m_pEngine->SetVariableString(L"InstallFolder", destination.c_str(), FALSE);
  }

  HRESULT SetCreateDesktopShortcut(bool enabled) {
    return m_pEngine->SetVariableNumeric(L"CreateDesktopShortcut", enabled ? 1 : 0);
  }

  void Cancel() {
    PromptCancel(nullptr, TRUE, nullptr, nullptr);
  }

  void Quit(DWORD exit_code) {
    AddRef();
    m_pEngine->Quit(exit_code);
    Release();
  }

private:
  HRESULT SendEmbeddedProgressUpdate(DWORD progress_percentage, DWORD overall_percentage, BOOL* cancel) {
    int embedded_result = IDNOACTION;
    HRESULT result = m_pEngine->SendEmbeddedProgress(progress_percentage, overall_percentage, &embedded_result);
    if (SUCCEEDED(result)) {
      if (embedded_result == IDERROR) {
        result = E_FAIL;
      } else if (embedded_result == IDCANCEL && cancel != nullptr) {
        *cancel = TRUE;
      }
    }
    if (cancel != nullptr) {
      *cancel |= CheckCanceled();
    }
    return result;
  }

  static DWORD WINAPI RunHeadless(void* context) {
    auto& application = *static_cast<HuxerUIBootstrapperApplication*>(context);
    const std::shared_ptr<WindowsInstallerSession> session = application.session_;
    DWORD exit_code = 0;
    {
      InstallerNativeWindow window;
      const DWORD creation_error = window.Handle() == nullptr ? GetLastError() : ERROR_SUCCESS;
      session->BindHeadless(application, window.Handle());
      if (window.Handle() == nullptr) {
        exit_code = creation_error == ERROR_SUCCESS ? ERROR_INVALID_WINDOW_HANDLE : creation_error;
      } else {
        const HRESULT result = application.Detect(window.Handle());
        if (FAILED(result)) {
          session->Fail(result);
        }
        exit_code = window.Run();
      }
    }
    // Destroy the HWND on its owning thread before Quit can synchronously shut Burn down.
    session->UiExited(exit_code);
    application.Release();
    return exit_code;
  }

  /// Runs the installer application's native UI loop on its dedicated application thread.
  /// @param context Bootstrapper instance kept alive until the UI thread exits.
  /// @return Native UI exit code, also reported to the installer session for shutdown coordination.
  static DWORD WINAPI RunUi(void* context) {
    auto& application = *static_cast<HuxerUIBootstrapperApplication*>(context);
    DWORD exit_code = 1;
    try {
      const HRESULT detect_result = application.Detect(nullptr);
      if (FAILED(detect_result)) {
        application.session_->Fail(detect_result);
      }
      exit_code = static_cast<DWORD>(RunWin32PlatformApplication(
          CurrentApplication(), [&application](UiThreadDispatcher dispatcher, HWND window) {
            std::filesystem::path default_destination = application.DefaultDestination();
            const bool default_create_desktop_shortcut = application.DefaultCreateDesktopShortcut();
            application.session_->SetDefaults(std::move(default_destination), default_create_desktop_shortcut);
            application.session_->Bind(application, std::move(dispatcher), window);
          }));
    } catch (const std::exception& error) {
      application.session_->Fail(E_FAIL, error.what());
    } catch (...) {
      application.session_->Fail(E_FAIL, "HuxerUI Windows installer interface failed");
    }
    // Quit may synchronously run OnShutdown and OnDestroy. Keep both objects alive until it
    // returns; neither the UI thread nor the session may use a destroyed BA during that call.
    const std::shared_ptr<WindowsInstallerSession> session = application.session_;
    session->UiExited(exit_code);
    application.Release();
    return exit_code;
  }

  std::shared_ptr<WindowsInstallerSession> session_;
  HANDLE ui_thread_ = nullptr;
  bool auto_close_applications_ = false;
  bool auto_close_attempted_ = false;
};

} // namespace

std::optional<std::filesystem::path>
WindowsInstallerSession::ChooseDestination(const std::filesystem::path& initial) const {
  HWND window = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (status_.phase != windows::InstallerPhase::Ready) {
      throw std::logic_error("HuxerUI Windows installer destination picker requires a ready session");
    }
    window = window_;
  }
  if (window == nullptr) {
    throw std::logic_error("HuxerUI Windows installer destination picker requires an attached window");
  }
  return ChooseInstallerDestination(window, initial);
}

Task<std::optional<std::filesystem::path>>
ChooseInstallerDestinationTask(std::shared_ptr<WindowsInstallerSession> session, std::filesystem::path initial) {
  co_return session->ChooseDestination(initial);
}

void WindowsInstallerSession::Install(windows::InstallerInstallOptions options) {
  Start(windows::InstallerAction::Install, std::move(options));
}

void WindowsInstallerSession::Repair() {
  Start(windows::InstallerAction::Repair, {});
}

void WindowsInstallerSession::Uninstall() {
  Start(windows::InstallerAction::Uninstall, {});
}

void WindowsInstallerSession::Start(windows::InstallerAction action, windows::InstallerInstallOptions options) {
  HuxerUIBootstrapperApplication* application = nullptr;
  HWND window = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (status_.phase != windows::InstallerPhase::Ready) {
      throw std::logic_error("HuxerUI Windows installer action requires a ready session");
    }
    if (action == windows::InstallerAction::Repair && !InstallerRepairIsMeaningful(status_.product)) {
      throw std::logic_error("HuxerUI Windows installer cannot repair an absent product");
    }
    if (action == windows::InstallerAction::Uninstall &&
        !InstallerUninstallIsMeaningful(status_.product, bundle_registered_)) {
      throw std::logic_error("HuxerUI Windows installer cannot uninstall an absent product");
    }
    application = application_;
    window = window_;
    apply_phases_ = 0;
    cache_progress_ = 0;
    execute_progress_ = 0;
    detailed_progress_reported_ = false;
    status_.phase = windows::InstallerPhase::Planning;
    status_.action = action;
    status_.progress = 0.0F;
    status_.current_package.clear();
    status_.failure.reset();
    cancel_requested_ = false;
  }
  SchedulePublish();
  if (application == nullptr || window == nullptr) {
    Fail(E_UNEXPECTED, "HuxerUI Windows installer engine is not attached");
    return;
  }
  if (options.destination && action == windows::InstallerAction::Install) {
    const HRESULT result = application->SetInstallFolder(*options.destination);
    if (FAILED(result)) {
      Fail(result);
      return;
    }
  }
  if (options.create_desktop_shortcut && action == windows::InstallerAction::Install) {
    const HRESULT result = application->SetCreateDesktopShortcut(*options.create_desktop_shortcut);
    if (FAILED(result)) {
      Fail(result);
      return;
    }
  }
  BOOTSTRAPPER_ACTION native_action = BOOTSTRAPPER_ACTION_INSTALL;
  if (action == windows::InstallerAction::Repair) {
    native_action = BOOTSTRAPPER_ACTION_REPAIR;
  } else if (action == windows::InstallerAction::Uninstall) {
    native_action = BOOTSTRAPPER_ACTION_UNINSTALL;
  }
  const HRESULT result = application->Plan(native_action);
  if (FAILED(result)) {
    Fail(result);
  }
}

void WindowsInstallerSession::PlanComplete(HRESULT result) {
  HuxerUIBootstrapperApplication* application = nullptr;
  HWND window = nullptr;
  bool canceled = false;
  {
    std::lock_guard lock(mutex_);
    application = application_;
    window = window_;
    canceled = result == HRESULT_FROM_WIN32(ERROR_INSTALL_USEREXIT) || (cancel_requested_ && SUCCEEDED(result));
    if (canceled) {
      status_.phase = windows::InstallerPhase::Canceled;
    }
  }
  if (canceled) {
    SchedulePublish();
    FinishRun(ERROR_INSTALL_USEREXIT);
    return;
  }
  if (FAILED(result)) {
    Fail(result);
    return;
  }
  if (application == nullptr || window == nullptr) {
    Fail(E_UNEXPECTED, "HuxerUI Windows installer engine is not attached");
    return;
  }
  const HRESULT apply_result = application->Apply(window);
  if (FAILED(apply_result)) {
    Fail(apply_result);
  }
}

void WindowsInstallerSession::Cancel() {
  HuxerUIBootstrapperApplication* application = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (status_.phase != windows::InstallerPhase::Planning && status_.phase != windows::InstallerPhase::Applying &&
        status_.phase != windows::InstallerPhase::Canceling) {
      return;
    }
    cancel_requested_ = true;
    status_.phase = windows::InstallerPhase::Canceling;
    prompt_response_ = windows::InstallerPromptChoice::Cancel;
    prompt_condition_.notify_all();
    application = application_;
  }
  SchedulePublish();
  if (application != nullptr) {
    application->Cancel();
  }
}

void WindowsInstallerSession::Launch(const std::filesystem::path& executable) const {
  HuxerUIBootstrapperApplication* application = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (status_.phase != windows::InstallerPhase::Completed) {
      throw std::logic_error("HuxerUI Windows installer launch requires a completed operation");
    }
    if (status_.action == windows::InstallerAction::Uninstall) {
      throw std::logic_error("HuxerUI Windows installer cannot launch an uninstalled application");
    }
    if (status_.restart == windows::InstallerRestart::Required) {
      throw std::logic_error("HuxerUI Windows installer cannot launch before the required restart completes");
    }
    if (application_ == nullptr) {
      throw std::logic_error("HuxerUI Windows installer engine is not attached");
    }
    application = application_;
  }
  const std::filesystem::path install_folder = application->DefaultDestination();
  const std::filesystem::path target_path = ResolveInstallerLaunchTarget(install_folder, executable);
  LaunchInstalledExecutable(target_path, install_folder);
}

void WindowsInstallerSession::Quit(DWORD exit_code) {
  HuxerUIBootstrapperApplication* application = nullptr;
  {
    std::lock_guard lock(mutex_);
    if (engine_quit_started_) {
      return;
    }
    application = application_;
    if (application == nullptr) {
      // The engine is not attached yet; RunUi always ends in UiExited, which retries the quit.
      return;
    }
    if (RunsHeadless() && !ui_closed_ && window_ != nullptr) {
      if (InstallerNativeWindow::RequestExit(window_, exit_code)) {
        return;
      }
    }
    engine_quit_started_ = true;
  }
  application->Quit(exit_code);
}

} // namespace huxerui::detail

namespace huxerui::windows {

InstallerStatus InstallerHandle::Status() const {
  return session_->Status();
}

Task<std::optional<std::filesystem::path>>
InstallerHandle::ChooseDestinationAsync(const std::filesystem::path& initial) const {
  if (!initial.empty() && !initial.is_absolute()) {
    throw std::invalid_argument("HuxerUI Windows installer destination picker requires an absolute initial path");
  }
  return detail::ChooseInstallerDestinationTask(session_, initial);
}

void InstallerHandle::Install(InstallerInstallOptions options) const {
  if (options.destination && (options.destination->empty() || !options.destination->is_absolute())) {
    throw std::invalid_argument("HuxerUI Windows installer destination must be an absolute path");
  }
  session_->Install(std::move(options));
}

void InstallerHandle::Repair() const {
  session_->Repair();
}

void InstallerHandle::Uninstall() const {
  session_->Uninstall();
}

void InstallerHandle::Cancel() const {
  session_->Cancel();
}

void InstallerHandle::Launch(const std::filesystem::path& executable) const {
  // Validate the relative executable path before checking session state.
  static_cast<void>(detail::ResolveInstallerLaunchTarget(std::filesystem::path(L"C:\\"), executable));
  session_->Launch(executable);
}

void InstallerHandle::Respond(std::uint64_t prompt_id, InstallerPromptChoice choice) const {
  session_->Respond(prompt_id, choice);
}

InstallerHandle UseInstaller() {
  return InstallerHandle{UseService<detail::WindowsInstallerSession>()};
}

void InstallInstallerSession(WindowContext& root) {
  std::shared_ptr<detail::WindowsInstallerSession> session;
  {
    std::lock_guard lock(detail::CurrentInstallerMutex());
    session = detail::CurrentInstaller().lock();
  }
  if (!session) {
    throw std::logic_error("HuxerUI Windows installer session is not running");
  }
  root.Provide(std::move(session));
}

int RunInstallerApplication() {
  const std::shared_ptr<detail::WindowsInstallerSession> session = std::make_shared<detail::WindowsInstallerSession>();
  {
    std::lock_guard lock(detail::CurrentInstallerMutex());
    if (!detail::CurrentInstaller().expired()) {
      throw std::logic_error("HuxerUI Windows installer session is already running");
    }
    detail::CurrentInstaller() = session;
  }

  auto* application = new detail::HuxerUIBootstrapperApplication(session);
  IBootstrapperApplication* bootstrapper = nullptr;
  HRESULT result = application->QueryInterface(IID_PPV_ARGS(&bootstrapper));
  application->Release();
  if (SUCCEEDED(result)) {
    result = BootstrapperApplicationRun(bootstrapper);
  }
  if (bootstrapper != nullptr) {
    bootstrapper->Release();
  }
  {
    std::lock_guard lock(detail::CurrentInstallerMutex());
    detail::CurrentInstaller().reset();
  }
  return FAILED(result) ? 1 : 0;
}

} // namespace huxerui::windows
