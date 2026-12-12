<div align="center">
  <img src="assets/logo.png" width="160" height="160" alt="Roundly logo">
  <h1>Roundly</h1>
  <p><strong>Free and open-source Windows 11 taskbar customization engine with Liquid Glass, modular islands, and event-driven dynamic states.</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-blue.svg" alt="License: GPL-3.0"></a>
    <img src="https://img.shields.io/badge/Windows%2011-24H2%20%7C%2025H2%20%7C%2026H2%20%7C%2026H1-0078D4.svg" alt="Windows 11 24H2+">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%C2%B7%20HLSL%20%C2%B7%20WinUI%203%20(.NET%2010)-5C2D91.svg" alt="Stack">
  </p>
</div>

Roundly shapes, rounds, and renders custom glass materials on the native Windows 11 taskbar (`Shell_TrayWnd` and secondary taskbars) using non-destructive XAML Diagnostics (`IVisualTreeServiceCallback2`), out-of-process Direct3D 11 / DirectComposition rendering, and a zero-overhead WinUI 3 settings app that does not stay resident in memory.

---

## Features

### Layout Modes & Geometry
- **4 Layout Modes:** `Docked`, `ChromebookPill`, `Islands`, and `IndividualElements`.
- **Element Shapes:** `Default`, `Circle`, `Square`, `Squircle` (custom D2D geometry clip via `IGeometrySource2DInterop`), and `Capsule`.
- **Compact Dock Mode:** Centers Start, Apps, and System Tray cleanly around the middle of the taskbar (`CompactDockSolver` + `CompactDockController`), keeping `TaskbarFrameRepeater` stationary while translating individual buttons and `SystemTrayFrame` symmetrically across all 4 screen edges (`96..192` DPI + RTL), with automatic drag-freeze, `16 DIP` / 2-frame hysteresis, and selective `PropertyRollbackJournal` isolation.
- **4 Screen Edges & Thickness Control:** `Left`, `Top`, `Right`, `Bottom` positioning with `Compact`, `Standard`, `Spacious`, and `Custom` thickness presets.
- **Usability & Hit-Testing:** `SetWindowRgn` click-through between floating islands or individual icons (including Docked + Compact Dock), paired with Fitts's Law edge extension down to the screen border and preserved native Win11 flyout acrylic (`styleTrayOverflow = 0`).

### Materials & Built-in Presets (Schema 3)
Roundly ships **6 permanent themes** (IDs `{0, 2, 3, 4, 5, 6}`, Schema 3 codec `(schema=3 << 24) | (compactPref << 16) | (variant << 8) | theme`) across active render tiers (`T0_Static`, `T1_CompositionLive`, `T2_BakedExact`; `T3_LiveExact` hidden from UI until v1.1):

| ID | Preset | Default Layout | Material & Look |
|---|---|---|---|
| `0` | **Liquid Glass** | `Islands` (Compact ON) | Continuous `0%` Crystal (`#D8E9FA` / clear specular) to `100%` Satin (`#44566B` smoked-slate frost) via `LiquidGlassIos26`/`27` |
| `2` | **ChromeOS Pill** | `ChromebookPill` (Compact OFF) | Single frosted pill (`Dark`/`Light`/`Auto`) with optional Compact Dock toggle |
| `3` | **Linux Islands** | `Islands` (Compact ON) | Separated Start, Apps & System modular islands (`Acrylic` + 12 curated palettes incl. Catppuccin, Monokai Classic, Nord) |
| `4` | **Linux Floating Circles** | `IndividualElements` (Compact ON) | Circular Start & App cabochon tiles + unified pill tray |
| `5` | **Clear Minimal** | `Docked` (Compact OFF) | Ultra-light transparent bar (`T0_Static`, `Dark`/`Light`/`Auto` tint levels) |
| `6` | **Fluent Acrylic** | `Islands` (Compact ON) | Win11 Fluent Acrylic glass islands with subtle rim highlight |

> Legacy configs from `v1.0.0.0` / `v1.0.0.1` (`0..7` or Schema `1..2`, including retired Aero `1`/`2 -> 6` Fluent Acrylic) migrate idempotently to Schema `3` on startup after saving `config.json.bak-pre-schema3`. Dynamic `MaximizedWindow` override defaults to `enabled = 0`.

### Event-Driven Dynamic States Engine
No polling loops or background timers (`SetTimer` is avoided). State changes are driven by `SetWinEventHook` and `RegisterPowerSettingNotification`, evaluated in deterministic priority order:

```
FullscreenApp > BatterySaver > StartOpen > SearchOpen > MaximizedWindow > VisibleWindow > Desktop
```

Each state can override both glass material parameters and layout geometry independently (for example, automatically docking a floating taskbar when a window is maximized or falling back to `T0_Static` on Battery Saver).

---

## Architecture

```mermaid
flowchart LR
    UI["Roundly.Settings (WinUI 3, .NET 10, on-demand)"] -->|"Named Pipe: RoundlyDaemonIpc"| Daemon["roundlyd.exe (Tray, Watchdog, State Engine, Profiles)"]
    UI -.->|"C ABI in-process GPU preview"| RenderCore["roundly_render_core.dll (D3D11 + HLSL Shader)"]
    Daemon -->|"InitializeXamlDiagnosticsEx + RoundlyTapIpc"| TAP["RoundlyTAP.dll (in explorer.exe: XAML, Rgn, Clip)"]
    Daemon -->|"RoundlyRenderIpc"| RenderWorker["roundly_render.exe (D3D11 + DirectComposition Surface)"]
    RenderWorker -->|"Shared Surface Handle (validated)"| TAP
```

| Component | Path | Role |
|---|---|---|
| **Daemon** | [`src/daemon`](src/daemon) | Tray icon, WinUI IPC server, `config.json` atomic persistence & Schema `0..2 -> 3` migration, `win11_profiles.json` loader, conflict scanner, Safe Mode watchdog, event-driven state monitor |
| **TAP Module** | [`src/tap`](src/tap) | COM `IObjectWithSite` + `IVisualTreeServiceCallback2` host inside `explorer.exe`, LIFO `PropertyRollbackJournal` (with isolated compact records), `CompactDockSolver` / `CompactDockController`, `SquircleGeometrySource`, `RgnCalculator`, `RoleHealth` reporter |
| **Render Engine** | [`src/render`](src/render) | Out-of-process D3D11/DirectComposition surface generator (`roundly_render.exe`), HLSL shader [`roundly_glass.hlsl`](src/render/shaders/roundly_glass.hlsl) w/ continuous 3-mip Frost blur (`blurredSrv`), shared C ABI library `roundly_render_core.dll` (4-edge `RoundlyPreview_SetEdge`) |
| **Settings UI** | [`src/settings`](src/settings) | Fluent 2 WinUI 3 consumer app (.NET 10, `{x:Bind}` AOT-ready, 3 focused pages: `Appearance`, `Behavior`, `App`), hybrid live `SwapChainPanel` + XAML icon preview, Schema `3` `PresetCodec`, ABI contract verifier (`--verify-structs`) |
| **Shared Contract** | [`src/shared`](src/shared) | Packed POD IPC & config structs (`roundly_types.h`, `roundly_ipc.h`), 6 permanent presets + Schema 3 codec (`roundly_presets.h`, `roundly_preset_codec.h`), rotating file logger & MiniDump crash handler (`roundly_log.{h,cpp}`) |

---

## Safety & Windows 11 Compatibility

- **Non-Destructive XAML Manipulation:** Roundly never deletes or reparents native Explorer XAML elements; it hides fills via `Opacity` and logs every property and `ElementChildVisual` change in `PropertyRollbackJournal` for LIFO rollback.
- **Daemon-Death Auto-Rollback:** `RoundlyTAP.dll` watches the daemon PID via `RegisterWaitForSingleObject` and restores the native taskbar automatically if `roundlyd.exe` terminates.
- **Version-Agnostic Upgrade Handover:** `Hello` and `Detach` control messages bypass protocol version lockouts so an updated daemon cleanly detaches a previous TAP instance.
- **Crash-Loop Watchdog & Event Log Attribution:** If `explorer.exe` exits with `RoundlyTAP*` blamed in Windows Event Log (`Application`, Event ID `1000`) or before `TapHeartbeat` twice within 60 seconds, Roundly enters Safe Mode (`safe_mode.flag`). Third-party `explorer.exe` crashes do not trip Roundly's Safe Mode.
- **Conflict Detector:** Scans `explorer.exe` modules read-only for `TranslucentTB` (`ExplorerTAP.dll`), `Windhawk` / `Taskbar Styler`, `ExplorerPatcher` (`%WINDIR%\dxgi.dll`, `ep_taskbar*`, `ep_dwm*`), and `StartAllBack` before touching any UI.
- **Build Profiles & Observation Mode:** `roundlyd.exe` selects rules from [`profiles/win11_profiles.json`](profiles/win11_profiles.json) by Windows build and UBR. Newer unknown builds enter `win11-unknown-observe`, reporting `RoleHealth` and withholding styling unless all critical XAML roles are verified present.

### Supported Windows 11 Builds

| Windows 11 Release | Build Range | Status |
|---|---|---|
| **24H2** | `26100 – 26199` | Supported profile (`win11-24h2`) |
| **25H2** | `26200 – 26299` | Supported profile (`win11-25h2`) |
| **26H2** | `26300 – 27999` | Phase 0 verified (`26300.10075`, `win11-26h2`) |
| **26H1** | `28000 – 29999` | Supported profile (`win11-26h1`) |
| **Future builds** | `30000+` | Observation mode + `RoleHealth` (`win11-unknown-observe`) |
| **23H2 and older** | `< 26100` | Unsupported (styling disabled in observation mode) |

---

## Build, Test & Packaging

### Prerequisites
- Windows 11 (`10.0.26100.0` SDK or newer)
- Visual Studio 2022 Build Tools (MSVC `x64`, CMake, Ninja)
- .NET 10 SDK (`net10.0-windows10.0.26100.0`)

### Build All Binaries & Run Test Suites

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -Arch x64 -RunTests
```

Optional CI/headless WARP test run, full x64 E2E release pipeline, live desktop soak, and elevated WACK wrapper:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -Arch x64 -RunTests -AllowWarp
powershell -ExecutionPolicy Bypass -File .\scripts\verify_x64_release.ps1
powershell -ExecutionPolicy Bypass -File .\scripts\live_soak.ps1 -IdleSeconds 15
powershell -ExecutionPolicy Bypass -File .\scripts\run_wack_x64.ps1 -SelfSign
```

Run standalone self-checks, performance gate, and ABI verification:

```powershell
.\src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe --verify-structs
.\build\x64-release\bin\roundlyd.exe --self-check
.\build\x64-release\bin\roundly_render.exe --self-test
powershell -ExecutionPolicy Bypass -File .\scripts\perf_gate.ps1 -SkipBuild -IdleSeconds 5
```

Build the MSIX package (`0` PDBs inside the package layout), separate `.appxsym` archive, and portable `.zip` + `SHA256SUMS.txt`:

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\build_msix.ps1 -Arch x64
powershell -ExecutionPolicy Bypass -File .\packaging\build_portable_zip.ps1 -Arch x64
```

### Latest Verified Local Check Baseline (`x64`, Release, Win11 `26300.10248`)
- **Full `x64` Release Build + Offline Test Gate (`scripts/build_all.ps1 -Arch x64 -RunTests`):** `0` warnings, `0` errors.
- **`roundly_render_tests.exe`:** PASSED (`avgGpuMs=0.4137 ms < 2.0 ms`, `p95=1.1784 ms < 2.5 ms`, `bench3=0.162 ms`, `blur stddev` monotonic `85.56 / 10.11 / 1.09 / 1.05` + `blurredSrv` vs `noBlurSrv` `5.58`, isolated `--pipe` handshake `pipeConnected=1 pingOk=1 setCfgOk=1 layoutOk=1 statusRecvOk=1`, `--allow-warp` CI mode `avgGpuMs=0.4129 ms`, `p95=1.1776 ms`, `bench3=0.170 ms`).
- **`roundly_tap_tests.exe`:** `4168` checks, `0` failed (`CompactDockSolver`, `PropertyRollbackJournal`, 4-edge DPI `RunningIndicator` + `TrayChevron` + `ShowDesktopStack` + `ScaleTransform` circle chord clamping, foreign XAML isolation, `--pipe` isolation).
- **`roundly_daemon_tests.exe`:** `754` passed, `0` failed (Schema 3 `0x03xxxxxx` codec/migration, zero Aero catalog, `state_engine`, `watchdog`, `win11_profiles.json`, `en-US`/`ru-RU` `.rc` resources).
- **`Roundly.Settings.Tests.exe`:** `4744` passed, `0` failed (`495/495` `.resw` parity across `en-US` and `ru-RU`, `--verify-structs` `15/15`, Schema 3 `PresetCodec` & `CompactDock` behavior, `RenderPreviewBridge`, `100`-cycle preview stress test).
- **Performance & Packaging Gates (`scripts/perf_gate.ps1 -SkipBuild -IdleSeconds 16`, `build_msix.ps1`, `build_portable_zip.ps1`):** `8/8` perf gates (`avg=0.4283 ms`, `p95=1.1899 ms`, `bench3=0.745 ms`, `stripVram=0 MB`, `ABI=15/15`, `singleCore=0.0976%`, `total=0.0122% < 0.1%`, `ws=104.36 MB < 120 MB` over `16.01 s`), `Roundly_x64.msix` (`66999089` B, `0` PDBs, `Roundly.Settings.pri` `92368` B + `.xbf`), `Roundly_x64.appxsym` (`22362041` B, `5` PDBs), `Roundly_1.0.0.0_x64_portable.zip` (`65690724` B, `250` entries, `0` PDBs), and `SHA256SUMS.txt` (`3/3`).
- **Authorized Live Desktop Soak (`scripts/live_soak.ps1 -IdleSeconds 15`):** PASSED (`explorer.exe` `PID 25288` unchanged, 7-preset + 3-floating sweeps + 16-switch burst `Rev=1624, SafeMode=0`, `[FITCHECK]` `m=1`, `m=2`, `m=3` `viol=0 vsm=0`, all 5 Settings routes exited `0`, `roundlyd` idle `singleCore=0.0000%` / `15.49 MB` WS, `roundly_render` idle `0.1041%` / `104.88 MB` WS, `ResetTaskbar` unclipped `rgnType=2`, graceful `WM_CLOSE`, `0` orphans, `0` Event ID `1000` crashes).

> Note: v1.0 ships `x64` first (`ARM64` build & hardware test are deferred post-v1.0). Elevated `WACK` (`scripts/run_wack_x64.ps1` from an Administrator prompt), Partner Center Store `Identity`/`Publisher`, and `WindowsAppRuntime 2.7.2.0` clean-VM check remain as final pre-tag external steps; see [`docs/RELEASE_PLAN.md`](docs/RELEASE_PLAN.md) and [`packaging/STORE_NOTES.md`](packaging/STORE_NOTES.md).

---

## Roadmap

See [`docs/RELEASE_PLAN.md`](docs/RELEASE_PLAN.md) for the full release audit and milestone breakdown:

- **M1 (Core & MSIX Hardening):** Done (`LogBatch`, `RoundlyTAP` direct MSIX path, daemon-exit auto-rollback, `Hello`/`Detach`, D3D11 device-lost recovery, `.appxsym`).
- **M2 (Win11 Compatibility & Profiles):** Done (`win11_profiles.json` loader, build/UBR selection, `RoleHealth` observation mode, `ExplorerPatcher` & `StartAllBack` detection, Event ID `1000` attribution).
- **M3 (Multi-Monitor & Hot Wallpaper Reload):** Done (`HWND`-scoped taskbar instances, `Shell_SecondaryTrayWnd` shaping, per-monitor D3D pipelines, ~1.05 MB strip textures, slideshow/Spotlight reload, 300 ms GPU crossfade).
- **M4 (Fluidity & GPU Performance):** Done (`PersistentGlassVisualTree`, `ImplicitAnimationCollection`, pointer specular `ExpressionAnimation`, auto-tier downgrade on weak iGPU, `perf_gate.ps1`).
- **M5 (Product Polish):** Done (`en-US` / `ru-RU` MRT `.resw` + daemon `.rc` localization, diagnostics ZIP export, conflict onboarding, T3 hidden in UI).
- **M6 (x64 Distribution & CI):** Repo automation & live RC soak ready (`.github/workflows/ci.yml` `x64` matrix + tag release, `build_portable_zip.ps1` + `SHA256SUMS.txt`, `verify_x64_release.ps1`, `run_wack_x64.ps1`, `packaging/winget/` `x64`, [`docs/RUNBOOK_PATCH_TUESDAY.md`](docs/RUNBOOK_PATCH_TUESDAY.md), [`packaging/STORE_NOTES.md`](packaging/STORE_NOTES.md), live `x64` desktop soak passed; pending Partner Center Identity, elevated WACK, and `v1.0.0.0` release tag; ARM64 deferred post-1.0).

---

## Distribution & License

v1.0 distribution channels:
- **GitHub Releases** (portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`)
- **winget** (`packaging/winget/azixxxxx.Roundly.*`)
- **Microsoft Store** (free open-source listing)

Roundly is free software licensed under the **GNU General Public License v3.0 (GPL-3.0)**. See [`LICENSE`](LICENSE) and [`PRIVACY.md`](PRIVACY.md) for details.
