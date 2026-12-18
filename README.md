<div align="center">
  <img src="assets/logo.png" width="160" height="160" alt="Roundly logo">
  <h1>Roundly</h1>
  <p><strong>Free and open-source Windows 11 taskbar customization engine with Liquid Glass, Mica materials, modular islands, and event-driven dynamic states.</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-blue.svg" alt="License: GPL-3.0"></a>
    <img src="https://img.shields.io/badge/Version-1.2.0.0-0A84FF.svg" alt="Version 1.2.0.0">
    <img src="https://img.shields.io/badge/Windows%2011-24H2%20%7C%2025H2%20%7C%2026H2%20%7C%2026H1-0078D4.svg" alt="Windows 11 24H2+">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%C2%B7%20HLSL%20%C2%B7%20WinUI%203%20(.NET%2010)-5C2D91.svg" alt="Stack">
  </p>
</div>

Roundly shapes, rounds, and renders hardware-accelerated glass materials on the native Windows 11 taskbar (`Shell_TrayWnd` and secondary taskbars) using non-destructive XAML Diagnostics (`IVisualTreeServiceCallback2`), out-of-process Direct3D 11 / DirectComposition rendering, and a responsive WinUI 3 Settings Workbench that unloads completely when closed.

## What is new in 1.2.0.0

Version `1.2.0.0` integrates eleven audit fix batches and five v1.2 workstreams:

- Coordinated appearance, removal, layout, hover and press motion with static fallback for older peers and accessibility restrictions.
- Asynchronous wallpaper preparation with cancellation, bounded scratch memory, lightweight T0/T1 paths and idle GPU release.
- Continuous Liquid Glass optics with the integrated `motionOptics` 288 B cbuffer and synchronized Settings preview behavior.
- Eleven FIX batches covering configuration safety, IPC ownership, TAP shutdown, restart state, GPU lifecycle, layout measurement, diagnostics, motion coordination, optics parity, Settings responsiveness and release gates.
- Offline build, test and performance gates pass. Live desktop validation remains `PENDING_LIVE`.

FIX-12 is deferred without behavior changes. See [docs/v1.2/INTEGRATION.md](docs/v1.2/INTEGRATION.md) for the integration order, deferred IDs and live checks.

---

## Features

### Orthogonal Material x Shape Architecture (Schema v4)
Roundly `1.2.0.0` separates taskbar styling cleanly into **Materials** and **Shapes** encoded via `Schema v4` (`(Schema[31..24]=4) | Reserved[23..19] | Adaptive[18] | CompactPref[17..16] | Variant[15..8] | MaterialId[7..0]`):

- **5 Primary Materials (+ 2 Advanced Rules):**
  - **Liquid Glass** (`0..100%` Frost, physical lens rim refraction, contrast-clamped highlight optics)
  - **Mica** (desktop-integrated opaque tint layer)
  - **Mica Alt** (deeper dark-tuned alternative Mica contrast layer)
  - **WinUI 3 Acrylic** (textured acrylic tint with subtle sRGB noise)
  - **WinUI 3 Blur** (clean frosted blur separation)
  - Plus **Clear** and **Solid** available in Advanced Optics and dynamic state overrides
- **4 Geometry Shapes:** `Islands` (Start, Apps, System), `Capsule` (unified pill), `Circles` (individual app tiles + tray pill), and `Full Width` (edge-to-edge bar).
- **Compact Dock Mode:** Centers Start, Apps, and System Tray symmetrically (`CompactDockSolver` + `CompactDockController`), preserving an `>= 8 px` protected `Apps <-> Tray` gap across all 4 screen edges (`96..192` DPI + RTL), drag-freeze, `16 DIP` / 2-frame hysteresis, and LIFO `PropertyRollbackJournal` isolation.
- **Wallpaper-Adaptive Color:** Extracts `OklabColor` and strip luminance percentiles from the active wallpaper (`GetWallpaperAnalysis` / `WallpaperAnalysisChanged`) and shifts surface tints harmoniously.
- **Usability & Hit-Testing:** `SetWindowRgn` click-through gaps between floating elements, Fitts's Law edge reach down to screen borders, and preserved native Win11 flyout acrylic transparency (`styleTrayOverflow = 0`).

### Event-Driven Dynamic States Engine
Zero background polling timers (`SetTimer` is avoided). State changes are driven by `RegisterShellHookWindow`, `SetWinEventHook`, and `RegisterPowerSettingNotification`, evaluated deterministically:

```
FullscreenApp > BatterySaver > StartOpen > SearchOpen > MaximizedWindow > VisibleWindow > Desktop
```

Each state can override material parameters and layout geometry independently (for instance, automatically docking a floating taskbar when a window is maximized or falling back cleanly under Battery Saver).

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
| **Daemon** | [`src/daemon`](src/daemon) | Tray icon, WinUI IPC server, atomic `config.json` persistence & `Schema v4` migration, `win11_profiles.json` loader, conflict scanner, Safe Mode watchdog, event-driven state monitor |
| **TAP Module** | [`src/tap`](src/tap) | COM `IObjectWithSite` + `IVisualTreeServiceCallback2` host inside `explorer.exe`, LIFO `PropertyRollbackJournal`, `CompactDockSolver` / `CompactDockController`, `FitSettleState` (`600 ms`), `SquircleGeometrySource`, `RgnCalculator`, `RoleHealth` reporter |
| **Render Engine** | [`src/render`](src/render) | Out-of-process D3D11/DirectComposition surface generator (`roundly_render.exe`), HLSL shader [`roundly_glass.hlsl`](src/render/shaders/roundly_glass.hlsl), wallpaper `OklabColor` strip analyzer, shared C ABI library `roundly_render_core.dll` |
| **Settings UI** | [`src/settings`](src/settings) | Fluent 2 WinUI 3 Workbench (.NET 10, `{x:Bind}` AOT-ready, `Appearance`, `Behavior`, `App`), DIP-synced `SwapChainPanel` GPU preview, `Schema v4` `PresetCodec`, ABI verifier (`--verify-structs` `19/19`) |
| **Shared Contract** | [`src/shared`](src/shared) | Packed POD IPC (`1..20`, `25..28`, `100`, `101`) & appearance/preset/motion contracts (`roundly_types.h`, `roundly_ipc.h`, `roundly_appearance.h`, `roundly_preset_codec.h`, `roundly_motion.h`), rotating file logger & MiniDump crash handler (`roundly_log.{h,cpp}`) |

---

## Safety & Windows 11 Compatibility

- **Non-Destructive XAML Manipulation:** Roundly never deletes or reparents native Explorer XAML elements; it adjusts `Opacity` and logs every property and `ElementChildVisual` change in `PropertyRollbackJournal` for LIFO rollback.
- **Daemon-Death Auto-Rollback:** `RoundlyTAP.dll` monitors the daemon PID via `RegisterWaitForSingleObject` and restores the native taskbar automatically if `roundlyd.exe` terminates.
- **Version-Agnostic Upgrade Handover:** `Hello` and `Detach` control messages bypass protocol version lockouts so a newer daemon cleanly detaches a previous TAP instance.
- **Crash-Loop Watchdog & Event Log Attribution:** If `explorer.exe` exits with `RoundlyTAP*` blamed in Windows Event Log (`Application`, Event ID `1000`) or before `TapHeartbeat` twice within 60 seconds, Roundly enters Safe Mode (`safe_mode.flag`). Third-party `explorer.exe` crashes do not trigger Safe Mode.
- **Conflict Detector:** Scans `explorer.exe` modules read-only for incompatible third-party taskbar hooks (`TranslucentTB` / `ExplorerTAP.dll`, `Windhawk` / `Taskbar Styler`, `ExplorerPatcher`, `StartAllBack`) before touching any UI.
- **Build Profiles & Observation Mode:** `roundlyd.exe` selects rules from [`profiles/win11_profiles.json`](profiles/win11_profiles.json) by Windows build and UBR. Newer unknown builds enter `win11-unknown-observe`, reporting `RoleHealth` and withholding styling unless all critical XAML roles are verified present.

### Supported Windows 11 Builds

| Windows 11 Release | Build Range | Status |
|---|---|---|
| **24H2** | `26100 – 26199` | Supported profile (`win11-24h2`) |
| **25H2** | `26200 – 26299` | Supported profile (`win11-25h2`) |
| **26H2** | `26300 – 27999` | Verified live (`win11-26h2`) |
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

Build the portable `.zip`, `.msix` package (`0` PDBs inside staging/layout), `.appxsym`, and `SHA256SUMS.txt`:

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\build_msix.ps1 -Arch x64
powershell -ExecutionPolicy Bypass -File .\packaging\build_portable_zip.ps1 -Arch x64
```

---

## Distribution & License

`v1.2.0.0` is distributed as a free, open-source Windows x64 utility:
- **GitHub Releases** (portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`)
- **winget** (`azixxxxx.Roundly`, package publication follows moderation)

Roundly is free software licensed under the **GNU General Public License v3.0** (GPL-3.0). See [`LICENSE`](LICENSE) and [`PRIVACY.md`](PRIVACY.md) for terms and privacy commitments.

## Deferred FIX-12

FIX-12 is intentionally deferred for `v1.2.0.0`; no behavior was changed for these items: `D06`, `D10`, `D14`, `D15`, `D16`, `I12`, `K09`, `P13`, `P19`, `P20`, `R16`, `R19`, `R20`, `R21`, `R22`, `R24`, `R25`, `R32`, `R35`, `T18`, `U11`, `U19`, `U20`, `VE01`.

The deferred set contains experiments, product policy decisions, unverified hypotheses and WGC-T3 work. Each item needs its own reproduction or agreed product behavior before implementation. The Dock Polish experiment remains disabled by default because no reliable button-identification event is available. The persistent IPC channel is also deferred. Full rationale is recorded in [docs/v1.2/INTEGRATION.md](docs/v1.2/INTEGRATION.md).
