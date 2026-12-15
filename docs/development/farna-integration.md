# Downstream integration

`FarnaHerry/HuxerUI` uses `farna/main` as the downstream integration branch. The initial integration was taken from
acgu's framework checkout on 2026-10-06, without switching or modifying that application's working tree.
The dedicated local maintenance clone is `/home/farna/dev/cpp/mcpp/HuxerUI-fork`.
Repository-wide maintenance rules live in [AGENTS.md](../../AGENTS.md).
Before treating a fork commit as an upstream contribution, check the [Upstream Coverage Registry](upstream-coverage.md); it records behavior already present in `upstream/main` and items confirmed to remain fork-only.

## Upstream anchor direction

Upstream `1b227315` unified `FocusTarget` and presentation anchors through `ViewHandle`, so anchor lifetime is owned by that handle instead of per-node mount identity.
The fork's `bd8fb056` layer-anchor transfer fix was removed during merge `c2f099c1`; it should not be proposed separately because PR [#163](https://github.com/HuxerUI/HuxerUI/pull/163) was closed unmerged.
`TestAnchoredPresentationFollowsViewHandleAcrossReplacement` covers popup replacement against the unified handle.

## Closed upstream pull requests

The maintainer closed these fork PRs; almost every one landed as an independent implementation, usually without a review comment.
The fork tracks those upstream commits, so the corresponding preparation branches are retired; the exceptions are noted per row.

| PR | Disposition | Upstream evidence |
|---|---|---|
| #170 | Partial: custom-chrome corner rounding and PlatformView input region adopted; icon resource not adopted; activation target already existed | `bdd0987b`, `38eb34dc` |
| #164 | Fixed through the profiling default and the mcpp source exclusion | `9b8f5d05`, `3abaa77b` |
| #163 | Superseded by the unified mounted view target | `1b227315` |
| #154 | Superseded by the public `TextLayout` API | `1949e84e` |
| #153 | Closed without an equivalent implementation; the fork removed `TextField::TextStyles` | none |
| #151 | Fixed with the `CreateUiWindow` name instead of the proposed `CreateApplicationWindow` | `e613b515` |
| #150 | Pager, drag-preview, and virtual-subtree fixes landed before closing; the remaining items were already covered | `784f99a6`, `711a9eae`, `9f90e005` |
| #135 | Replaced by per-window system appearance | `5523172a` |
| #193 | Closed by the maintainer without a review comment; implemented independently | `b235b074` |
| #218 | Closed by the maintainer without a review comment; upstream adopted Cairo image-surface and shaped text-run caching | `7035dcae` |
| #229 | Closed by the maintainer without a review comment; upstream adopted empty-damage GTK redraw skipping and `PlatformView` change tracking | `36b49d52` |
| #234 | Closed by the maintainer without a review comment; upstream unified streaming HTTP requests/responses with `custom_method`, `HttpProxy` (`System`, `Direct`, `http://`), and `HttpRedirectPolicy` (without SOCKS/SOCKS5 proxies or Android raw-Socket WebDAV verb fallback) | `0780c244` |

PRs #149 and #148 were closed by the fork after #150 absorbed them; #141 was later implemented upstream as `e0f49ceb`.
PRs #139, #140, #138, and #118 were closed by the fork without an upstream equivalent.

## Upstreamed fork pull requests

| PR | Upstream commit | Result |
|---|---|---|
| #174 | `d407f566` | Disabled containers accept programmatic controller scrolls, including `ScrollToItem`, while user-driven sources and focus reveal stay blocked. |
| #175 | `df5f4ba0` | `ScrollView::FillViewport()` exposes the existing fill-viewport measurement policy; the public header and guide document bounded and unbounded axes. |
| #182 | `acfb154b` | Disabling direct drag during an active Pager gesture settles on the controlled page instead of the outgoing displayed page, for both `Dragging` and `AwaitingCommit`. |
| #192 | `bf186b86` | The runtime dependency scan takes the staging root as an argument, hashes only bundled copies for same-name conflicts, and still requires external copies to be system dependencies during final verification. |
| #207 | `f52ce2e0` | `ComboBox` reopens explicitly dismissed suggestions on a confirmed tap on the focused editor while ignoring drags across the editor. |
| #208 | `6bce44ee` | `HUXERUI_HOST_TOOLS_STATIC_RUNTIME` gates static libstdc++/libgcc linking for Linux standalone `hcg` and `hrc` builds (default `ON`). |
| #209 | `fd508479` | `RefreshBoxStyle::move_content_on_pull` (default `true`) allows keeping content stationary while only the circular indicator tracks the pull and refresh hold. |
| #212 | `5533aef8` | Android gradient brush draws keep paint alpha opaque so gradient stop alpha controls translucency. |
| #213 | `e7a35b69` | Unkeyed sibling reconciliation indexes mounted siblings independently of skipped empty `View` placeholders. |
| #214 | `179cf421` | Secondary clicks and context-menu queries use a dedicated `BuildContextMenuRoute` so context-menu-only views do not intercept primary clicks or wheel input. |
| #216 | `d16fa699` | Linux GTK4 scroll input preserves smooth surface deltas and keeps the existing `40.0F`-DIP wheel step. |
| #221 | `9aca06fc` | Large backdrop Gaussian blurs downsample through a separable pyramid across Android, Linux, and Windows to prevent grid aliasing. |
| #222 | `43f6079f` | Native Linux mcpp builds with the host sysroot (`/`) resolve distribution GTK 4 packages through host `pkg-config` while default xlings builds remain isolated. |
| #236 | `a49c2c3b` | `build.mcpp` publishes xlings Linux payload shared-library directories through `mcpp::runtime_search_dir()` so artifacts satisfy ELF runtime closure checks without `subos/default/lib` symlinks. |
| #238 | `d307c6f1` | Single-line `TextField` lays out unbounded from physical left across LTR/RTL (without inspecting masked secret text), applying non-overflow alignment and horizontal scroll in `TextOrigin`. |

The coverage registry records all merged PRs as covered. Upstream `c343f363` is integrated into `farna/main` (2026-12-09), adopting PRs #212, #213, #214, #216, #221, and #222 along with upstream's Linux rendering updates (`36b49d52` and `7035dcae`) and dropping the fork's superseded GSK render-node caching, native GPU primitives, fractional-Y translation split, and `120.0F` Linux wheel step override.
Upstream `3fa4296a` (0.6.0) is integrated into `farna/main` (2026-12-11), adopting offscreen rendering and window snapshots (`e62db56f`) and the unified streaming HTTP client (`0780c244`) verbatim while removing the fork's superseded `HttpRequest::shared_body`, `SendStreamAsync`, `proxy_mode`/`proxy_url`, and PR #234 HTTP transport changes.
Upstream `30c54ab4` (`v0.6.1`, 2026-12-12) is integrated into `farna/main`, adopting `MenuBar` / macOS application menus (`4ec5c94a`, `3dd5333c`), runtime test and documentation reorganization (`05614011`), `[[nodiscard]]` style normalization (`e12a4f4c`), SDK build/installer updates, and refreshed prebuilt host tools while retaining fork-only window relationships, utility geometry/placement, touchpad `Pager` tests (moved into [tests/runtime/pager.cpp](../../tests/runtime/pager.cpp)), and GTK `PlatformView` docs.
Upstream `e042914e` (2026-12-12) is integrated into `farna/main`, adopting desktop trackpad `TransformGesture` pinch/rotate (`e9dc5af8`), the Win32 DirectManipulation `IsEqualIID` fix (`be6c05f9`, already present in the fork's unified implementation), and Apple `MetalTexture` top-left flip / sRGB + linear sRGB color-space fixes (`e2ead675`, `e042914e`), while unifying Win32 `Win32DirectManipulation` across scaling transforms and `Touchpad` / `Wheel` scroll streams.
Upstream `b13379a6` (`0.6.2+`, 2026-12-13) is integrated into `farna/main` (including `origin/farna/main` merges up to `d9c63677`), adopting `PaintSequence` -> `Drawing` (`539c2b87`), `0.6.2` release metadata and refreshed Windows host tools (`c2c5083c`, `494e2f3e`), and `Bitmap::Render()` (`b13379a6`), while confirming HTTP and Android networking remain verbatim aligned with upstream (clients handle complex Android HTTP requests directly with OkHttp).
Upstream `06900e76` (`v0.7.0`, 2026-12-13) is integrated into `farna/main`, adopting PR #236 (`a49c2c3b` runtime search dirs for Linux xlings payloads while retaining fork-only `x11` probing), refreshed branding/icons (`3730c01c`), `0.7.0` release metadata (`54d5ce9b`), and refreshed host tools (`06900e76`).

Upstream `3bec6a5a` (2026-12-13) is integrated into `farna/main`, adopting Linux AppImage runtime dependency bundling fixes (`73434a06`) and clarified Linux distribution/validation documentation (`3bec6a5a`).

Upstream `d38b2b70` (`v0.7.1`, 2026-12-14) is integrated into `farna/main`, adopting the macOS custom title-bar drag-region double-click fix (`d469de3b`, retaining fork-only `input_blocked_` and `CaptureWindowDragEvent` guards in [platform/macos/appkit_adapter.mm](../../platform/macos/appkit_adapter.mm)) and `0.7.1` release version metadata (`d38b2b70`).

Upstream `0abfc186` (2026-12-15) is integrated into `farna/main`, adopting desktop system global shortcuts (`2b97a42b`), updated README/localized README documentation (`1f43b857`, `24ce7912`, `1ac9051c`), and official library catalog skill documentation (`0abfc186`).

Upstream `bc6d2e34` (2026-12-15) is integrated into `farna/main`, adopting bundled platform SDK installers (`ffd2e1de`), streamlined CMake app/library/resource/template helpers (`39ee4aab`, retaining fork-only `_HUXERUI_APP_FRAMEWORK_TARGET_OVERRIDE` static-CRT optimization in [cmake/HuxerUIWindowsInstaller.cmake](../../cmake/HuxerUIWindowsInstaller.cmake)), PR #238 (`d307c6f1`, adopting upstream's secure-direction hardening verbatim), Windows 7 compatibility STL fixes (`b42b8763`), and updated README/ecosystem docs (`aeccccc0`, `bc6d2e34`).

## Upstreamed installer work

Upstream `adea3ba8` (authored by FarnaHerry) supersedes the fork's installer upgrade and unattended-run work.
It is a single-parent squash commit, and none of the fork commits (`929ebde9`, `8c2eae59`, `884b8a59`, `c0949cc5`, `9333c98b`, `abd07a3f`, and the installer hunk of `42f0069d`) are ancestors, so this is an upstream rewrite rather than a merged branch.
The rewrite inlines the command policy and hidden owner window, tightens preemption to headless, passive, and failed-upgrade embedded runs, keeps full-display `/uninstall` and `/repair` behind confirmation, and preserves restart exit codes; `b2ae8e8f` adds the restart prompt.
Merge `8eb3adfc` therefore removed `installer_command_policy.h`, `installer_native_window.h`, their platform test, the SDK header installs, and the test-only WiX wiring.
The fork keeps one residual policy: engine error prompts never offer `Ignore` (`3517ea29`).

## Initial inventory

The upstream baseline is `0c5126235d43c2b703166bcc00781b850f2d1c39`. The starting acgu HEAD is
`dce2a08bcecd9d9da254891944979aa21cbab02e`, which retains these five downstream commits:

| Commit | Behavior |
| --- | --- |
| `f38d5ec` | Linux custom-chrome resize targets and directional cursors |
| `16323d5` | Pull refresh can keep content in place |
| `0b6400c` | Cancel pull translation when content stays in place |
| `794c038` | Reuse unchanged paragraph measurements |
| `dce2a08` | Skip redundant loose measurement for grow children |

`329d75e` preserves acgu's 25 modified and three new framework files as one snapshot commit. These cover native
desktop fullscreen, the GTK4 PlatformView host, immutable shared HTTP request bodies, windowless lifecycle
control, and Pager distance/velocity thresholds. It is a preservation commit, not a claim that each file is an
independent fix. The follow-up integration adds focused public-header, HTTP ownership and lifecycle checks,
and makes the Linux native test target link libepoxy explicitly for shared-only builds.

Pager release thresholds remain the only deliberate interaction tuning. The upstream author plans to expose configuration for them; the [Upstream Coverage Registry](upstream-coverage.md) records the current fork defaults and the replacement point.

Android's whole-host default focus highlight is disabled in `HuxerUIView` on API 26 and later. Keyboard and touch-mode
focus remain enabled. This moves the split-screen brightness correction into the framework for all consumers.
The application-side workaround can be removed after a consumer adopts and verifies this revision.

Clash-Flux's five framework patches are integrated after review against the same official baseline:

- Drag previews follow the original grab point without popover flipping or viewport clamping.
- Pager retargeting preserves the departing peer when a non-adjacent transition returns to its source and clears stale drag targets.
- Hidden virtual pages retain pending measurement without invalidating visible ancestors on every frame.
- Linux window Show and Activate request a frame, Hide releases pending paint, and frame callbacks avoid destroyed drawing widgets.
- WindowTitleBar uses brace initialization for Objective-C++ compiler compatibility.

The Linux changes retain the integration's PlatformView commit and exception handling rather than replacing the adapter with the older application snapshot.
Historical feature branches have not been merged wholesale. Lib-MediaPlayer, Lib-WebView, Lib-Camera, Lib-Charts and Lib-SQLite remain separate repositories with their own revisions and application patches.

apitab's three framework patches were audited against this integration: the WindowTitleBar brace initialization and the Linux resize hit areas were already covered.
The remaining host-tools patch is carried here as the `HUXERUI_HOST_TOOLS_STATIC_RUNTIME` option in both standalone tool projects; it defaults to ON and preserves upstream's static libstdc++/libgcc linking, and is set to OFF on development hosts without a static libstdc++.
apitab's SweetEditor and SweetLine patches belong to those separate repositories and are not part of this fork.
They are integrated in the `FarnaHerry/Lib-CodeEditor` fork instead (upstream renamed `huxerui-sweetedit` to `Lib-CodeEditor`), whose `farna/main` carries the CodeEditor component changes and the two vendored-core patches under `3dparty/patches/`; the local maintenance clone is `/home/farna/dev/cpp/mcpp/HuxerUI-libs/Lib-CodeEditor`.

## Validation

The Clash-Flux integration passes the incremental Linux Debug runtime and standalone-header builds, the Linux Release framework build, and all four common CTest suites, including 953 runtime cases.
Focused regressions cover non-adjacent Pager reversal without a geometry jump, preview grab offsets beyond viewport edges, and hidden virtual-page measurement resuming on selection.

On 2026-11-15, the `c67c42c2` integration passed Linux Debug compilation and the full Debug CTest run passed 36 of 37 suites.
The remaining failure is the documented `HuxerUILinuxTests` bidi caret Y mismatch (`0` versus `5`); it is a host limitation, not waived or weakened by the integration.
`HuxerUIRuntimeDependencyTests` now passes.
macOS, Windows, and iOS native execution was not verified for this merge on this Linux host.

On 2026-10-07, direct ADB instrumentation passed **126 assertions** on OnePlus PJE110 / Android 16.
The actual host focus check requires native HuxerUI because constructing HuxerUIView loads JNI. The test APK used
matching ARM64 libhuxerui.so and libc++_shared.so from an application built against revision `b12080c`;
see [Building](building.md) for `huxeruiRuntimeTestJniDirectory`. Main-thread setup errors now report through
Instrumentation instead of terminating its process. Gradle's connected test task still requires uncached UTP plugins;
the device package was installed and its Instrumentation runner invoked directly.
An isolated acgu Android build against this core revision and pinned extension forks also installed successfully.
Video playback, landscape fullscreen, database/session preservation and camera preview were checked. Four split-screen
focus switches kept the application background at #F1F1F3 and display brightness at 2454; the independent host assertion
confirms the framework fix even though the application's previous focus workaround remains for its old dependency pin.
Native Windows, macOS, iOS and Web execution has not been verified on this Linux host.

## Upstream contribution validation

A platform change is ready for an upstream pull request only after the fork has built and exercised it on the affected platform.
Windows changes need a Windows build and the relevant native test, Linux changes need the Linux build, and Apple-platform changes need macOS with Xcode.
Host-independent generators and fixture tests are supporting evidence, not a substitute for the platform run.
When the required platform is unavailable, keep the patch in a fork-only branch, record it in the [Upstream Coverage Registry](upstream-coverage.md), and do not open the pull request until the platform run exists.

The maintainer closed PR [#193](https://github.com/HuxerUI/HuxerUI/pull/193) on 2026-11-18 without a review comment and then implemented the same numeric DWM attribute independently as `b235b074`, which merge `3fa29a3c` adopted; the fork closed PR [#194](https://github.com/HuxerUI/HuxerUI/pull/194) the same day after confirming that its response-file fixture tests could not validate the Xcode shell link.
The fork has no Apple hardware or Xcode, so Apple-platform proposals wait for that access.
The iOS patch remains in `farna/main` and should not be resubmitted without the missing evidence.

## Application adoption

Use an independent framework clone for each application and pin a verified full commit SHA in both local build
configuration and CI. Do not point multiple builds at a mutable maintenance checkout. Check any existing automatic
patch application before migrating; a patch already covered by the integration must not be applied twice.
Use the same source revision for Android Java and native code, with an explicit `--source` argument in SDK CLI builds.

Upstream `main` and the downstream integration can move independently. A new upstream release does not automatically
change applications' pins; advance them after building and testing the application against the new integration.

## Branch cleanup

On 2026-10-07, the remote branches `codex/mcpp-cli-support` and `feat/linux-resize-hitarea` were deleted.
The first tracks upstream PR #120, which is merged; the second's commits are all ancestors of `farna/main`.
The remote default reference now points to `main`. The open performance branches, the open system-color-scheme
branch, and the window-caption-controls WIP remain available for their ongoing work.

On 2026-11-11, the merge of upstream `9ae9cb0d` retired the remaining upstream-preparation branches whose content upstream now owns.
Deleted remote branches and their coverage:

- `fix/patchelf-runtime-safety`: upstream `b51f7139` (#165) has the same rejection and pinned archives.
- `perf/layout-loose-measure`: upstream measures bounded grow children only once.
- `fix/presentation-layer-anchor-transfer`: superseded by upstream `1b227315`; PR [#163](https://github.com/HuxerUI/HuxerUI/pull/163) was closed unmerged.
- `fix/windows-native-window-polish`: the corner preference and input-overlay region are covered by `bdd0987b` and `38eb34dc`, and the activation target was restored from upstream in `af8b6462`.
- `codex/paragraph-layout` and `codex/upstream-paragraph-layout`: upstream `1949e84e` owns the paragraph layout surface.
- `codex/upstream-text-field-styles`: already merged into `farna/main`.
- `fix/mcpp-disabled-profiling`: upstream `3abaa77b` excludes the profiling source from the mcpp glob.
- `codex/fix-win32-window-factory`: upstream `e613b515` renamed the factory to `CreateUiWindow`.
- `feat/system-color-scheme`: upstream `5523172a` provides per-window system appearance.

The local branches `fix/patchelf-runtime-safety`, `fix/presentation-layer-anchor-transfer`, and `feat/linux-resize-hitarea` were deleted with their prunable worktrees.
`fix/windows-native-window-polish` remains checked out in `/home/farna/dev/cpp/mcpp/HuxerUI-upstream-win32`; removing that worktree drops the branch.
`codex/fix-win32-window-factory` also remains checked out in its Codex worktree while the remote branch is gone.
The performance, window-caption-controls, and multi-window feature branches remain available for ongoing work.

On 2026-11-13, after upstream `adea3ba8` covered the installer work, the following branches and clean preparation worktrees were deleted:

- `fix/windows-installer-runs` (remote tip `9def0481`; upstream rewrite `adea3ba8` and `b2ae8e8f`) with `/home/farna/dev/cpp/mcpp/HuxerUI-upstream-installer`.
- `codex/fix-win32-window-factory` (`c81042d7`) with its Codex worktree; upstream `e613b515` renamed the factory.
- `fix/windows-native-window-polish` (`cd7d44a7`) with `/home/farna/dev/cpp/mcpp/HuxerUI-upstream-win32`; covered by `bdd0987b`, `38eb34dc`, and `af8b6462`.
- `codex/linux-glass-native` (`c1cce090`) and `codex/macos-multi-window-preview` (`ad73d2b7`) with their clean Codex worktrees.
- `codex/application-scoped-drag`, `codex/linux-floating-windows`, `codex/linux-liquid-glass-opt`, `codex/macos-floating-windows`, `feat/disabled-scroll-programmatic`, and `feat/multi-window`, all merged into `farna/main`.

The remote branches `codex/macos-floating-windows`, `feat/disabled-scroll-programmatic`, and `fix/windows-installer-runs` were deleted.
The remote `fix/windows-installer-runs` tip `9def0481` carried `4f53e7f4`, `6d854e48`, and `9def0481` beyond the local preparation branch; upstream's squash `adea3ba8` owns that behavior.

`feat/scroll-fill-viewport` keeps its worktree at `/home/farna/dev/cpp/mcpp/HuxerUI-upstream-fill-viewport` because it has uncommitted work.
`farna/upstream-2026-10`, `farna/worktree-snapshot-20261018`, `probe/ui-perf`, `origin/perf/text-measurement-memo`, and `origin/wip/window-caption-controls` remain available.

On 2026-11-18, after upstream `b235b074` and merge `3fa29a3c` covered the numeric DWM corner attribute, `fix/windows-dwm-corner-sdk-portability` (`1d95ffc8`) and its worktree `HuxerUI-upstream-dwm-corner` were removed, and the remote branch was deleted.
PR [#193](https://github.com/HuxerUI/HuxerUI/pull/193) was closed unmerged.
The same day, the remaining superseded preparation branches and their worktrees were removed with their remote branches:

- `fix/macos-quit-modal-loop` (`ed7b0094`, worktree `HuxerUI-upstream-macos-quit`); upstream `d9c430fc` owns the quit behavior. Its `tests/platform/macos/quit_native.mm` was not carried into `farna/main` and is not recoverable after this cleanup.
- `fix/pager-disable-drag` (`f63c1479`, worktree `HuxerUI-upstream-pager`); upstream `acfb154b` is the identical change integrated through `d5c66a42`.
- `fix/staged-runtime-dependency-conflicts` (`ab461a3d`, worktree `HuxerUI-upstream-runtime-deps`); upstream `bf186b86` rewrote the fix and merge `6f730fd6` adopted it.

`fix/ios-app-link-response` (`11b7fed6`) keeps its worktree because the response-file implementation stays fork-only until macOS and Xcode are available.

On 2026-12-09, after merging `upstream/main` (`c343f363`), the six merged PR branches (`fix/android-gradient-brush-alpha`, `fix/runtime-empty-view-reconcile`, `fix/runtime-context-menu-route`, `fix/linux-scroll-input`, `fix/backdrop-gaussian-blur-pyramid`, and `feat/mcpp-linux-system-sysroot`) and the two closed Linux performance PR branches (`pr/linux-renderer-scroll-perf` and `perf/linux-gsk-incremental-rendering`, along with its clean worktree `HuxerUI-upstream-linux-gsk-perf`) were deleted locally and on `origin`, and stale prunable worktree entries were pruned.
`feat/window-relationship` (open PR [#217](https://github.com/HuxerUI/HuxerUI/pull/217)) and `probe/ui-perf` remain available.

On 2026-12-15, after merging `upstream/main` (`bc6d2e34`), the merged PR branches `fix/mcpp-linux-runtime-search-dir` (PR [#236](https://github.com/HuxerUI/HuxerUI/pull/236), worktree `HuxerUI-upstream-mcpp-rpath`) and `fix/text-field-aligned-horizontal-scroll` (PR [#238](https://github.com/HuxerUI/HuxerUI/pull/238), worktree `HuxerUI-upstream-text-field-scroll`) were removed locally and on `origin`, the closed PR [#231](https://github.com/HuxerUI/HuxerUI/pull/231) remote branch `perf/windows-installer-startup` was deleted on `origin`, and stale prunable worktree entries were pruned.
`feat/window-relationship` (open PR [#217](https://github.com/HuxerUI/HuxerUI/pull/217)), `fix/unix-sdk-install-symlink` (open PR [#237](https://github.com/HuxerUI/HuxerUI/pull/237), worktree `HuxerUI-upstream-sdk-install`), and `probe/ui-perf` remain available.

## llm-switch patch intake

On 2026-10-07, llm-switch's CI-applied checkout patches were folded into the fork:

- `bcead3f` carries `cmake/patches/huxerui-windows-icon.patch`: the Win32 window class and `WM_SETICON` load the
  icon resource named by `HUXERUI_WINDOWS_APPLICATION_ICON_RESOURCE_ID` (default `0` keeps upstream behavior).
  Consumers pass the macro at compile time instead of patching the checkout.
- The Objective-C++ P0960 compatibility fix (`huxerui-macos-p0960.patch`) was already covered by the Clash-Flux
  WindowTitleBar brace-initialization change and needed no further action.
- The llm-switch UI performance probe (`huxerui-ui-perf-probe.patch`) lives on the `probe/ui-perf` branch rather
  than `farna/main`, keeping production builds free of the instrumentation. It applies against the same revision
  and stays inert unless `LLMSWITCH_PROBE_CLICK` is set.

The Windows icon change is compiled only by the Windows adapter and could not be built or run on this Linux host;
it is a straight port of the patch llm-switch CI already applies and validates on Windows.

## Multi-window development

The multi-window API follows upstream's explicit content factories: `ApplicationHandle::OpenWindow(content, options)` creates a Runtime-owned window through the platform `CreateUiWindow` factory.
Applications retain `WindowHandle` values and attach business metadata to their own models or factory captures.
[Multi-Window Design](../design/multi-window.md) defines the ownership, per-window state, windowless startup, and last-window close policy.
The downstream extensions retain windowless startup, floating utility presentation, and window relationships.
Cross-window drag uses upstream's `BeginApplicationDrag` transport; the fork removed its duplicate `WindowDrag` implementation during the `c67c42c2` merge.

[Window Relationship Design](../design/window-relationship.md) defines ownership, modality, and child-first cascade through the same Runtime maintenance path.
Windows and Linux implement native window creation; macOS remains a preview requiring its own CI and interactive validation.
Android, iOS, and Web retain platform-driven attachments without programmatic top-level creation.
[Developing Multi-Window](multi-window.md) lists host validation commands, behavioral notes, and the porting checklist.

## Deferred upstream ownership

Upstream `aece3744` (`feat(rendering): add cross-platform backdrop filters (#206)`) landed cross-platform `Backdrop`, `BackdropFilter`, `BackdropShader`, and `DrawBackdropCommand` across all six rendering backends, with liquid-glass materials moving to an external library.
The `aece3744` merge into `farna/main` (2026-12-03) adopted upstream's backdrop pipeline and removed the fork's superseded built-in backdrop/liquid-glass stack (`include/huxerui/effects.h`, `LiquidGlass`, `GlassGroup`, `BackdropBlur`, `BackdropEffect`, `examples/liquid_glass`, component `backdrop_effect` theme fields, and fork-only glass renderers, tests, and docs).
