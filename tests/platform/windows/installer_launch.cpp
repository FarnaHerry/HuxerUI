#include <catch2/catch_amalgamated.hpp>

#include <filesystem>
#include <stdexcept>

#include "windows_installer_launch.h"

TEST_CASE("Installer launch target resolves relative executables inside installation folder") {
  const std::filesystem::path root(L"C:\\Program Files\\Example App");
  CHECK(huxerui::detail::ResolveInstallerLaunchTarget(root, L"example_app.exe") ==
        std::filesystem::path(L"C:\\Program Files\\Example App\\example_app.exe"));
  CHECK(huxerui::detail::ResolveInstallerLaunchTarget(root, L"bin\\example_app.exe") ==
        std::filesystem::path(L"C:\\Program Files\\Example App\\bin\\example_app.exe"));
  CHECK(huxerui::detail::ResolveInstallerLaunchTarget(root, L"bin\\..\\example_app.exe") ==
        std::filesystem::path(L"C:\\Program Files\\Example App\\example_app.exe"));
}

TEST_CASE("Installer launch target rejects empty, absolute, rooted, or escaping paths") {
  const std::filesystem::path root(L"C:\\Program Files\\Example App");
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L""), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"."), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"..\\example_app.exe"), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"bin\\..\\..\\example_app.exe"),
                  std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"\\example_app.exe"), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"C:\\example_app.exe"), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(root, L"bin\\"), std::invalid_argument);
  CHECK_THROWS_AS(huxerui::detail::ResolveInstallerLaunchTarget(L"relative\\folder", L"example_app.exe"),
                  std::runtime_error);
}
