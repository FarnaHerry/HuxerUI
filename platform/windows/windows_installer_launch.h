#pragma once

#include <filesystem>
#include <stdexcept>

namespace huxerui::detail {

/// Resolves a relative installed executable path inside an absolute installation folder.
inline std::filesystem::path ResolveInstallerLaunchTarget(const std::filesystem::path& install_folder,
                                                          const std::filesystem::path& executable) {
  if (executable.empty() || executable.is_absolute() || executable.has_root_name() || executable.has_root_directory()) {
    throw std::invalid_argument("HuxerUI Windows installer launch executable must be a relative path");
  }
  const std::filesystem::path normalized = executable.lexically_normal();
  if (normalized.empty() || normalized == L"." || !normalized.has_filename() || normalized.filename().empty() ||
      normalized.filename() == L"." || normalized.filename() == L".." || *normalized.begin() == L"..") {
    throw std::invalid_argument("HuxerUI Windows installer launch executable must stay inside the installation folder");
  }
  if (install_folder.empty() || !install_folder.is_absolute()) {
    throw std::runtime_error("HuxerUI Windows installer installation folder must resolve to an absolute path");
  }
  return (install_folder / normalized).lexically_normal();
}

} // namespace huxerui::detail
