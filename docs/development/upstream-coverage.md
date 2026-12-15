# Upstream Coverage Registry

This registry records fork work that has been compared against `upstream/main`.
Its purpose is to stop repeated audits and accidental re-submission of behavior that upstream already has.

## Baseline

- Upstream remote: `upstream` (`https://github.com/HuxerUI/HuxerUI.git`).
- Fork integration branch: `farna/main`.
- Last merged upstream commit: `bc6d2e34` (`docs(readme): add Android Studio plugin support and update JetBrains links`).
- Last audit date: 2026-12-15.

Line numbers and commit SHAs in this document are evidence at the baseline.
Prefer symbol names and focused diff checks when the baseline moves.

## Classification

- **Covered**: upstream contains equivalent code and tests, or a superseding API.
  Remove the item from upstream PR candidates.
- **Partial**: upstream contains part of the behavior.
  Record exactly which residual remains; do not submit the old fork commit wholesale.
- **Fork-only**: upstream lacks the behavior at the baseline.
  It remains an upstream PR candidate unless the fork decides not to upstream it.

A fork commit remaining in `git log upstream/main..farna/main` does not prove its content is absent.
Upstream may have fixed the same bug independently, or a later upstream refactor may have superseded it.
Check the residual diff and the upstream source, not only the commit list.

A fix is only an upstream candidate when upstream can reach the affected state.
Check the input gating, allowed sources, and public entry points that lead to the behavior, not only whether the symbol exists.
When a fork-only capability creates the state, the fix belongs with that capability rather than in a standalone bug PR.

## Covered by upstream

| Item | Fork evidence | Upstream evidence | Action |
|---|---|---|---|
| `ImageFit::Cover` source rectangle clamp | `0e3e89bb` | `src/runtime/render.cpp` uses `std::min(intrinsic.{width,height}, content / scale)`; the clamp hunk has no residual diff | Drop the fix. Optional: contribute `TestImageCoverFractionalFramesKeepSourceInsideIntrinsicBounds`, which upstream does not have. |
| TextField trailing-caret clipping | `c6ecefc0` | Upstream `src/components/text_field.cpp` has the same caret-width clamp and `TestTextFieldPaintsTheTrailingCaretInsideTheEditorClip` | Drop the fix and its test. |
| Linux custom-chrome resize hit area and directional cursor | `f38d5ec0` | Upstream has resize hit testing, directional cursors and the GTK resize request | Keep the original patch dropped; the narrow-band interaction override is listed below. |
| Android whole-host default focus highlight | `97609cd8` | Upstream `platform/android/huxerui/src/main/java/org/huxerui/HuxerUIView.java` calls `setDefaultFocusHighlightEnabled(false)` on API 26 and later | Drop the patch. |
| Redundant loose measurement of bounded grow children | `dce2a08b`, `c40a2da2` | Upstream `src/components/containers.cpp` already skips a grow child when `main` is bounded and `(!stretch || tight_cross)` | Drop both patches. |
| Pager reverse-transition peer retention | `3e16bf4c` (pager hunk) | Upstream `784f99a6` keeps the previous destination visible when reversing an unfinished transition; the residual fork pager diff is touchpad paging only | Drop the shared fix. |
| Hidden virtual-subtree measurement invalidation | `3e16bf4c` (virtual-layout hunk) | Upstream `9f90e005` retains pending work inside unplaced subtrees; current `PropagateVirtualLayoutInvalidation` matches | Drop the shared fix. |
| Drag preview grab-offset beyond viewport edges | `3e16bf4c` (drag-preview hunk) | Upstream `711a9eae` uses `LayerPlacementKind::Positioned` for preview placement; current fork has no residual `DragPreviewPlacement` difference | Drop the shared fix. |
| Public paragraph layout | `554d9a54`, `TextParagraphLayout`, `TextMeasurer::LayoutText` | Upstream `1949e84e` added `TextLayout` and `TextMeasurer::CreateTextLayout`; the fork API and its module export were removed during merge `a559c788` | Do not reintroduce. The fork's `TextField::TextStyles` was removed separately; `TextField` uses the plain paragraph layout. |
| Runtime multi-window API and platform creation hooks | `d6c13b6c`, `5c6198e8`, `eab74b07`, `0b289005` overlap conceptually | Upstream already declares `ApplicationHandle::OpenWindow`, `Runtime::OpenWindow`, `SupportsMultipleWindows`, and Windows/Linux/macOS `CreateUiWindow` overrides; `examples/multi_window` also exists | Do not propose "add multi-window". Propose only the remaining fork capabilities: relationships, windowless startup, and any richer utility/geometry API the maintainer accepts. Cross-window drag is now upstream. |
| patchelf 0.19 minimum for runtime deployment | `738fe88b` | Upstream `b51f7139` (#165) rejects older patchelf before rewriting staged binaries and pins SDK CI to the verified 0.19.2 archives | Drop the fork-only proposal; keep the merged upstream implementation. |
| Windows DWM corner preference for custom chrome | `85a8ea5e` | Upstream `bdd0987b` requests `DWMWCP_ROUND` through `DWMWA_WINDOW_CORNER_PREFERENCE` after the custom frame is applied | Drop the fork patch; the merged `win32_adapter.cpp` keeps the upstream call with the fork's numeric attribute values so pre-Windows-11 SDK toolchains still compile. |
| Windows PlatformView input-overlay window region | `e6b4ba83` | Upstream `38eb34dc` builds the overlay shield from mounted hit candidates, keeps covering controls shielded, honors custom input bounds, and covers `tests/platform/windows/platform_view.cpp` | Drop the fork patch; upstream's `BuildOverlayRegion` supersedes the container-rectangle holes. |
| Windows single-instance activation target | `c9e3b63f` | Upstream discovers the target through the hidden facilities window with `EnumWindows` in `win32_adapter.cpp`; `af8b6462` restored that path and removed the fork's primary-window marker | Drop the fork patch. |
| Win32 `CreateWindow` macro collision | `c81042d7`, PR #151 | Upstream `e613b515` renamed the Runtime factory to `CreateUiWindow`; the Windows-local `CreateApplicationWindow` helper keeps the macro away | The fork now matches upstream exactly; no separate patch. |
| mcpp compile failure with profiling disabled | `368f3f57`, PR #164 | Upstream `9b8f5d05` defaults source profiling off and `3abaa77b` excludes `src/runtime/profiling.cpp` from the mcpp glob | Drop the fork patch; the merge brings the exclusion and the option default. |
| Host system appearance preference | PR #135 | Upstream `5523172a` adds per-window `UseSystemThemeBrightness()` and `ThemeBrightness`, with native observation on every platform | Use only the upstream API; the fork branch was deleted. |
| Pager, drag-preview, and hidden virtual-subtree fixes from PR #150 | `3e16bf4c` | Upstream `784f99a6`, `711a9eae`, and `9f90e005` landed the same behavior before closing #150 | Drop the shared hunks; only the pager cancel target remains fork-only. |
| Windows installer upgrade, maintenance, unattended, and restart flows | `929ebde9`, `8c2eae59`, `884b8a59`, `c0949cc5`, `9333c98b`, `abd07a3f`, `42f0069d` (installer hunk), plus the `InstallerCommandPolicy` tests | Upstream `adea3ba8` detects installed versions, keeps interactive actions gated by confirmation, completes automatic upgrade uninstall and recovery, preserves restart exit codes, and honors `/norestart`; `b2ae8e8f` adds the restart prompt. The hidden owner window and terminal handling are inline in `windows_installer.cpp` | Drop the fork extraction: `installer_command_policy.h`, `installer_native_window.h`, their platform test, the SDK header installs, and the test-only WiX wiring were removed. Residual fork-only: engine error prompts never offer `Ignore` (`3517ea29`). |
| Programmatic controller scroll on disabled containers | `db693dcd` | Upstream `d407f566` (PR [#174](https://github.com/HuxerUI/HuxerUI/pull/174)) accepts `ScrollSource::Programmatic` on disabled containers and keeps pending item alignment through layout; tests cover single-axis realization refinement, two-axis item movement, and rejected drags | Drop the fork fix; upstream now covers it. |
| `ScrollView::FillViewport` | `12cd2215` | Upstream `df5f4ba0` (PR [#175](https://github.com/HuxerUI/HuxerUI/pull/175)) exposes the existing `ScrollFillViewport` measurement policy for short content, bounded and unbounded axes, horizontal, oversized, and two-axis content | Drop the fork public API; upstream now covers it. |
| Windows fullscreen taskbar coverage | `6ebc6213`, `4b444b19` | Upstream `babf9f2a` implements F11 and `Window::SetFullscreen`, and `ApplyFullscreen()` leaves z-order unchanged. Verified on Windows 11 26300 at `124837c1`: entering fullscreen from the foreground makes the shell hide the taskbar, permanent `HWND_TOPMOST` only occluded the application selected after a focus switch | Drop the fork patch; `ApplyFullscreen()` matches upstream again. Do not re-add unconditional topmost. |
| Pager settles on the controlled page when drag is disabled mid-gesture | `dbc28f3c` | Upstream `acfb154b` (PR [#182](https://github.com/HuxerUI/HuxerUI/pull/182)) targets `behavior_.selected_index` in the disabled-drag branch and adds `Pager returns to the controlled page when dragging is disabled mid-gesture` covering both `Dragging` and `AwaitingCommit` | Integrated through `d5c66a42`; the duplicate fork change is identical to upstream. Keep the fork-only touchpad rebase and Cancel fixes. |
| Application-scoped cross-window drag | `3ef0a74b` | Upstream `372d8afe` implements `BeginApplicationDrag`, the retained `WindowDrag` transport, GTK/AppKit/Win32 delivery, receiver hit testing, and `released_outside_application` | Adopted upstream and removed `window_drag_internal.h` and the fork's parallel transport during the `c67c42c2` merge. Do not resubmit. |
| Windows 7 DirectComposition declarations | `14c5b996` | Upstream `c67c42c2` declares the DirectComposition types needed by the Windows 7 compatibility renderer | Drop the fork patch; the shared declaration now matches upstream. |
| Staged-versus-host runtime dependency conflicts | `cdffec57`, `9e67114e`, `03b438c6` | Upstream `bf186b86` (PR [#192](https://github.com/HuxerUI/HuxerUI/pull/192)) takes the staging root as a positional scan argument, compares only bundled copies for the hash check, and appends every candidate to the resolved list so final verification still rejects external copies | Drop the fork duplicate. Merge `6f730fd6` adopted the upstream implementation, so `_huxerui_runtime_scan` no longer parses `STAGING_ROOT` and no longer carries a separate staged/external split. |
| Windows DWM corner request with older SDKs | `e8be9126` | Upstream `b235b074` requests `DWMWA_WINDOW_CORNER_PREFERENCE` (33) with `DWMWCP_ROUND` (2) through local `DWORD` constants when the SDK lacks the typed identifiers | Drop the fork duplicate. Merge `3fa29a3c` adopted the upstream code, so `win32_adapter.cpp` no longer defines `kDwmWindowCornerPreference` or `kDwmWindowCornerRound`. |
| Host-tool static runtime option | `32666c44` | Upstream `6bce44ee` (PR [#208](https://github.com/HuxerUI/HuxerUI/pull/208)) adds `HUXERUI_HOST_TOOLS_STATIC_RUNTIME` defaulting to `ON` in `tools/codegen` and `tools/resource_compiler` | Drop the fork duplicate; upstream now matches identically. |
| RefreshBox stationary content on pull | `16323d5a`, `0b6400c0` | Upstream `fd508479` (PR [#209](https://github.com/HuxerUI/HuxerUI/pull/209)) adds `RefreshBoxStyle::move_content_on_pull` (default `true`) and cancels descendant overscroll translation when `false` | Adopted upstream field name `move_content_on_pull` and tests; removed the old `move_content` name. |
| ComboBox reopen dismissed suggestions on tap | `780514a7` | Upstream `f52ce2e0` (PR [#207](https://github.com/HuxerUI/HuxerUI/pull/207)) reopens dismissed suggestions on a confirmed tap and distinguishes taps from drags across the editor | Adopted upstream implementation, shared-tap rejection, and tests. |
| Android gradient brush paint alpha | `8801d089` | Upstream `5533aef8` (PR [#212](https://github.com/HuxerUI/HuxerUI/pull/212)) sets opaque paint alpha for gradient shaders and adds `verifyGradientBrushes` | Drop the fork duplicate; upstream now matches. |
| Unkeyed sibling reconciliation across empty views | `ee17f64a` (reconciliation hunk) | Upstream `e7a35b69` (PR [#213](https://github.com/HuxerUI/HuxerUI/pull/213)) indexes mounted siblings independently of skipped empty `View` placeholders | Drop the fork duplicate; upstream now covers it. |
| Context-menu-only view secondary click routing | `ee17f64a` (routing hunk) | Upstream `179cf421` (PR [#214](https://github.com/HuxerUI/HuxerUI/pull/214)) adds `BuildContextMenuRoute` for secondary clicks and context-menu queries without stealing primary click or wheel input | Adopted upstream `BuildContextMenuRoute` and tests. |
| Smooth Linux GTK4 scroll input | `b769ce37` (Linux hunk) | Upstream `d16fa699` (PR [#216](https://github.com/HuxerUI/HuxerUI/pull/216)) drops `GTK_EVENT_CONTROLLER_SCROLL_DISCRETE`, scales `GDK_SCROLL_UNIT_WHEEL` by `40.0F` DIPs, and forwards surface deltas directly | Adopted upstream `40.0F` wheel step while keeping fork-only touchpad paging kind/phase forwarding. |
| Large backdrop Gaussian blur downsample pyramid | `e2f9108a`, `ee0ac8fb` | Upstream `9aca06fc` (PR [#221](https://github.com/HuxerUI/HuxerUI/pull/221)) adds the shared blur pyramid planner, Android/Linux/Windows pyramid paths, Windows validation tests, and HLSL initialization fix | Adopted upstream implementation and tests. |
| mcpp native Linux distribution GTK support | `3c821746` | Upstream `43f6079f` (PR [#222](https://github.com/HuxerUI/HuxerUI/pull/222)) resolves host `pkg-config` for native host-sysroot builds and isolates default xlings `PKG_CONFIG_*` and library fallback checks | Adopted upstream `build.mcpp` checks and docs while keeping fork-only `x11` probing and `HUXERUI_LINUX_X11=1`. |
| Linux empty-damage redraw skip and Cairo/text-run caching | `3f7e3e5f`, `09e6c4d4`, `00f36c7d`, `a4492501` | Upstream `36b49d52` skips GTK redraws on empty damage with frame-clock pacing and `PlatformView` change tracking; `7035dcae` caches Cairo image surfaces, shaped text runs, and font metrics | Adopted upstream `36b49d52` and `7035dcae` verbatim and dropped the fork-only GSK render-node cache, native GPU primitives, and fractional-Y split; PRs #218 and #229 were closed unmerged. |

Windows owns taskbar visibility for fullscreen windows.
The shell hides the taskbar when a window enters fullscreen while it is already the foreground window, and keeps it hidden across later focus changes; a window that enters fullscreen while backgrounded leaves the taskbar visible and later activation does not re-evaluate.
That is a shell heuristic rather than a window state, so the framework cannot make coverage deterministic; matching upstream's z-order handling is the supported choice.

## Partially covered

| Item | Upstream state | Residual fork work |
|---|---|---|
| Desktop floating windows | Upstream `17ba114b` adds `WindowChromeMode::None`, `transparent_background`, `always_on_top`, `activatable`, `pointer_pass_through`, `resizable`, application-level `WindowSupport()`, and a desktop lyrics example | The fork keeps its per-window contract: `WindowPresentation::Utility`, `WindowRequestResult`, `WindowNativeCapabilities`, `initial_position`, `SetPosition`, `SetClientSize`, `BeginMove`, and `WorkArea`. The duplicated stacking, pass-through, and activation entries were removed in favor of the upstream `SetAlwaysOnTop`/`SetPointerPassThrough`/`activatable` contract. Upstream's example and tests were adapted to that API; do not submit the fork API wholesale without an ownership decision. |
| macOS per-key-window text input | Upstream lifecycle uses `window_.keyWindow`, but `ApplicationActiveChanged(bool active)` still passes only application-level active state to text input | `373ebdad` adds `active && window_.keyWindow && !input_blocked_` and blocked drag/drop checks. An upstream port keeps only the key-window gating; `input_blocked_` and the drag/drop checks are fork-only, and a native regression test is still missing. |
| iOS app-target link closure | Upstream `dde77cf9` walks the declared `HUXERUI_LIBRARIES` graph transitively through `_huxerui_collect_library_dependencies` with cycle detection and collects those packages for resources, but it still does not read the app target's raw `LINK_LIBRARIES`/`INTERFACE_LINK_LIBRARIES` | `8fd9d0e1` still adds the app target's `LINK_LIBRARIES` transitive closure, `LINK_ONLY` handling, alias resolution, and `file(GENERATE)`. Its `-framework CoreMedia` addition serves the separate Lib-Camera and must be dropped from any upstream patch. Still fork-only. |
| HTTP custom methods, per-request proxy, and redirect policy | Upstream `0780c244` unifies streaming `HttpBody`/`HttpResponse`, adds case-sensitive `HttpRequest::custom_method`, `HttpProxy` (`System`, `Direct`, `Custom` with `http://`), and `HttpRedirectPolicy` (`Follow`, `FollowSameOriginOnly`, `Manual`) with cross-origin credential stripping (`Authorization`, `Proxy-Authorization`, `Cookie`) | Adopted upstream `0780c244` verbatim on 2026-12-11; PR [#234](https://github.com/HuxerUI/HuxerUI/pull/234) was closed unmerged. Upstream rejects non-`http://` custom proxies (`socks://`/`socks5://`) with `HttpErrorCode::Unsupported` on all platforms, returns `HttpErrorCode::Unsupported` on Android when `HttpURLConnection.setRequestMethod` rejects WebDAV/non-standard verbs (`PROPFIND`, `MKCOL`, `PATCH`) without a raw `Socket`/`SSLSocket` fallback, returns `HttpErrorCode::Unsupported` for `Manual` on Web, and permits buffered-body replay on redirects. Android HTTP extensions are intentionally retired and will not be re-layered; downstream Android clients call OkHttp directly for complex requests. |

## Superseded upstream

These items should not be resubmitted because an upstream design change owns the problem.

| Area | Fork evidence | Upstream direction | Action |
|---|---|---|---|
| Layer anchor transfer across structural replacement | `bd8fb056` | Upstream `1b227315` unified `FocusTarget` and presentation anchors through `ViewHandle`; anchor lifetime is owned by that handle instead of per-node mount identity. PR [#163](https://github.com/HuxerUI/HuxerUI/pull/163) was closed unmerged. | Do not resubmit. The fork fix was removed during merge `c2f099c1`; `TestAnchoredPresentationFollowsViewHandleAcrossReplacement` covers popup replacement with the unified handle. |
| Backdrop and liquid-glass materials | `96a0b988` and follow-up fixes | Upstream `aece3744` (#206) adds cross-platform `Backdrop`, `BackdropFilter`, `BackdropShader`, and `DrawBackdropCommand` across all six backends, with liquid-glass moving to a separate library. | Adopted upstream and removed the fork's superseded `effects.h`, `LiquidGlass`, `GlassGroup`, `BackdropBlur`, `BackdropEffect`, `examples/liquid_glass`, component `backdrop_effect` fields, and fork-only glass renderers and tests on 2026-12-03. |
| Immutable shared HTTP request body | `329d75e2` (`HttpRequest::shared_body`) | Upstream `0780c244` replaces `HttpRequest::body` (`Bytes`) with `HttpBody` supporting buffered values and `HttpBody::FromStream(...)` streaming uploads across all backends. | Adopted upstream `HttpBody` on 2026-12-11 and removed `HttpRequest::shared_body` and `BodyBytes()`. Do not reintroduce. |

## Checked and still fork-only

These items were checked at the baseline and remain absent from upstream.
The list is a re-audit shortcut, not a roadmap or a promise to upstream every item.

| Area | Fork evidence | Status at 2026-11-15 |
|---|---|---|
| Linux custom-chrome resize band | `ResolveLinuxResizeEdge` | Fork-only interaction choice: 6-DIP band, 16-DIP corner directions within that band; upstream uses a 10-DIP band and 14-DIP square corners |
| GTK retired-window reclaim and callback detachment | `99fd7ba2` | Fork-only architecture: upstream lacks `DiscardHost`/`CanDiscardHost` and retires a Runtime-owned window from `MaintainWindows` before destroying it; `LinuxUiWindow::Cleanup` already resets text input and clears the canvas data pointer. Most of `99fd7ba2` depends on fork-only `ReleaseRetiredWindow`/`RetireOwned`. Recheck only with a concrete upstream repro; the file-picker `GWeakRef` is the only candidate that may stand alone. |
| macOS native-input task and frame-commit deferral | `785eb892`, `7f0ffc9f` | Fork-only |
| macOS native quit reply | `ca6d413d` | Covered by upstream `d9c430fc`; keep the fork's direct-path loop wake only |
| Windows application icon resource and handle lifetime | `bcead3fe`, `446a5a90` | Fork-only |
| Window ownership and modality relationships | `6b34925e` and follow-up fixes | Fork-only capability |
| Windowless startup (`AppOptions::create_initial_window`) | `a954965f`, `83617e66` | Fork-only capability |
| Desktop touchpad paging | `00caf9a0` | Fork-only capability; Win32 `Win32DirectManipulation` unifies `Touchpad` scrolling and inertia with upstream `e9dc5af8` `TransformGesture` scaling. |
| Unchanged-text measurement memo | `794c038`, `TextMeasurementMemo` | Removed in favor of upstream's platform paragraph cache (`ad28dd34`). Do not reintroduce a second cache layer at the mounted node. |
| Pager release-distance and velocity thresholds | `329d75e2` | Fork-only interaction choice; the upstream author confirmed that configurable tuning will be opened later (2026-11-11). Do not submit a separate PR. |
| Optional X11 linkage across CMake and mcpp | `ad73d2b7` | Fork-only Linux placement support. Pointer pass-through uses upstream GDK input regions. |
| `WindowTitleBar` Objective-C++ brace initialization | `3e16bf4c` | Fork-only compiler compatibility |

Linux resize hit testing deliberately leaves the client interior outside its 6-DIP band interactive, including near corners. Hover and press use the same geometry.

## Deferred to upstream ownership

Pager release thresholds are kept deliberately: the fork uses 450 logical pixels per second and 25% of the pager extent, while upstream uses 600 and 35%.
The upstream author confirmed that configurable tuning will be opened later, so keep the fork constants until that capability lands and do not submit a duplicate PR.
When the upstream API becomes available, replace the constants with explicit per-Pager configuration and leave upstream defaults in place for applications that do not opt in.

## Remaining upstream bug-fix candidates

Verified absent from `upstream/main` at `c67c42c2`.
The six commits since `bca06f08` add application-scoped drag, dock-layout tab bars and cross-window docking, desktop floating window options, multi-format clipboard, callback-backed streams, and Win7 DirectComposition declarations; none covers the rows below.
These are the bug fixes still worth a focused upstream PR; capability work stays in the table above.

| Value | Item | Fork evidence | Upstream gap |
|---|---|---|---|
| High | macOS quit enters a modal loop | `ca6d413d` | Covered by upstream `d9c430fc` (PR [#190](https://github.com/HuxerUI/HuxerUI/pull/190)): a direct `terminate:` returns `NSTerminateCancel` after `RequestShutdown()`, and a system Quit Apple Event is answered after shared teardown. Drop the standalone proposal; the fork keeps its `stop:`/event wake only for the direct path. |
| High | macOS native-input reentrancy | `785eb892`, `7f0ffc9f` | No `MacNativeInputGuard` or `IsNativeInputActive`; native tasks and frame commits run during AppKit input delivery. The fork commit also relies on its `PostNativeTask`, `QueueClose`, and `SendKey` scaffolding, so an upstream port needs a minimal repro and cannot be applied wholesale |
| Medium | macOS per-key-window text input | `373ebdad` | `ApplicationActiveChanged(active)` ignores `window_.keyWindow`. Port only the key-window gating; `input_blocked_` and the blocked drag/drop checks are fork-only. Do not open an upstream PR before a macOS/Xcode run validates the change |
| Medium | iOS app-target link closure | `8fd9d0e1` | `HuxerUIApp.cmake` reads only `INTERFACE_LINK_LIBRARIES` and uses `file(WRITE)` before generation; no `LINK_LIBRARIES` closure, `LINK_ONLY` handling, alias resolution, or `file(GENERATE)`. Drop the app-specific `-framework CoreMedia`. PR [#194](https://github.com/HuxerUI/HuxerUI/pull/194) was closed on 2026-11-18 because the Xcode shell link cannot be validated without Apple hardware; keep the fork implementation and do not resubmit before a macOS run |

GTK retired windows and callbacks (`99fd7ba2`) was removed from this list after re-auditing `c67c42c2`.
Upstream has no `DiscardHost`/`CanDiscardHost`; `Runtime::MaintainWindows` retires a Runtime-owned window in a posted task before destroying it, and `LinuxUiWindow::Cleanup` resets text input and clears the canvas data pointer before `gtk_window_destroy`.
Most of the fork change depends on fork-only `ReleaseRetiredWindow`, `RetireOwned`, and `WindowHandle::Retire` semantics.
Reconsider only with a concrete upstream repro; the file-picker `GWeakRef` is the only part that may stand alone.
Optional X11 linkage (`ad73d2b7`) belongs to the fork's Linux placement capability. The GTK adapter now uses upstream input regions for pointer pass-through and carries no direct Xext dependency.

Windows application icon resources (`bcead3fe`) and RefreshBox `move_content` (`16323d5a`) were reclassified as capability work: both add API that upstream does not have, so their behavior cannot be a standalone upstream bug fix.
`WindowTitleBar` brace initialization is style-only on current toolchains; do not submit it without an older-Clang repro.

`TextField::TextStyles` (PR #153) was closed without an equivalent upstream implementation and is now removed from the fork rather than carried as a candidate.

Runtime dependency conflict classification (PR [#192](https://github.com/HuxerUI/HuxerUI/pull/192)) landed as upstream `bf186b86`; merge `6f730fd6` adopted it and removed the fork duplicate, so it is no longer a candidate.

## Fork-only reachability

Some fork fixes address states that only a fork-only capability can produce.
They are not upstream bug-fix candidates until that capability is proposed.

| Area | Fork evidence | Why upstream cannot reach it |
|---|---|---|
| Pager interrupted-settle rebase | `00caf9a0` | `Pager` allows `Drag` only in `Stable` and `Dragging`, so a pointer drag cannot begin while `Animating`; upstream `ScrollSource` has no touchpad member |
| Pager Cancel target | `00caf9a0` | Cancel is handled only in `Dragging`, where `displayed_index_` always equals `behavior_.selected_index`, so both targets are equivalent |

Continuous touchpad paging makes both states reachable in the fork.
If that capability is proposed upstream, carry the rebase and Cancel fixes with it instead of opening standalone bug PRs.
The mid-gesture disable fix was reachable upstream and merged as `acfb154b` (PR [#182](https://github.com/HuxerUI/HuxerUI/pull/182)); it is integrated through `d5c66a42`, so `dbc28f3c` remains only as history and the shared code matches upstream.

## Procedure for the next upstream merge

1. Fetch and merge upstream.
   ```bash
   git fetch upstream --prune
   git merge upstream/main
   ```
2. Update the baseline section with the merged upstream commit and date.
3. Recheck the **Partial** and **Fork-only** rows before proposing a PR:
   ```bash
   git diff --stat upstream/main..farna/main
   git diff upstream/main..farna/main -- <relevant paths>
   git grep -n '<symbol>' upstream/main -- <relevant paths>
   ```
   Confirm the affected state is reachable upstream as well: check the recognizer, allowed-source gating, and public entry points, not only the symbol.
   A fix for a state only a fork-only capability produces is not an upstream bug candidate.
4. Mark newly covered rows as **Covered**, add the upstream evidence, and remove the item from the upstream PR list.
5. If upstream covered only part of an item, move the exact residual into **Partially covered**.
6. Leave **Fork-only** rows in place until upstream lands the behavior, the fork drops it, or the fork decides not to upstream it.

Before proposing a candidate, run it on the affected platform.
A host-side fixture test or a compile check alone is not enough for an upstream pull request; see [Upstream contribution validation](farna-integration.md#upstream-contribution-validation).
Apple-platform proposals wait until macOS with Xcode is available.

When adding an entry, record the fork commit and a code-level upstream symbol or test path.
Do not use a same-named upstream commit as proof by itself; compare behavior and tests.
