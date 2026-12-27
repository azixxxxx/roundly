<div align="center">
  <img src="assets/logo.png" width="160" height="160" alt="Roundly logo">
  <h1>Roundly</h1>
  <p><strong>Free and open-source Windows 11 taskbar customization engine with Liquid Glass, Frosted, Mica, Solid materials, native shapes, live wallpaper refraction, and event-driven dynamic states.</strong></p>
  <p>
    <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-blue.svg" alt="License: GPL-3.0"></a>
    <img src="https://img.shields.io/badge/Version-1.3.0.0-0A84FF.svg" alt="Version 1.3.0.0">
    <img src="https://img.shields.io/badge/Windows%2011-24H2%20%7C%2025H2%20%7C%2026H2%20%7C%2026H1-0078D4.svg" alt="Windows 11 24H2+">
    <img src="https://img.shields.io/badge/Stack-C%2B%2B20%20%C2%B7%20HLSL%20%C2%B7%20WinUI%203%20(.NET%2010)-5C2D91.svg" alt="Stack">
  </p>
</div>

Roundly shapes, rounds, and renders hardware-accelerated glass materials on the native Windows 11 taskbar (`Shell_TrayWnd` and secondary taskbars) using non-destructive XAML Diagnostics (`IVisualTreeServiceCallback2`), out-of-process Direct3D 11 / DirectComposition rendering, and a responsive WinUI 3 Settings Workbench that unloads completely when closed. Roundly operates 100% offline with zero telemetry.

## What is new in 1.3.0.0

- **4 Clean Materials & 4 Native Shapes:** Focused Material-First catalog (`Liquid Glass`, `Frosted`, `Mica`, `Solid`) paired with four native taskbar geometries (`Islands`, `Floating Bar`, `Circles`, `Docked`), removing legacy Compact Dock complexity.
- **Borderless Live Wallpaper Support:** Automatic live wallpaper detection (Rastra, Wallpaper Engine, Lively Wallpaper) with strictly local in-GPU-memory taskbar strip sampling via `Windows.Graphics.Capture` (`uap11:Capability Name="graphicsCaptureWithoutBorder"`), zero disk recording, disableable via Pause or Balanced/Battery Saver render engine on the App page, and automatic pause in fullscreen apps/games.
- **Zero-Install Safe Preview (`roundlyd.exe --try`):** Evaluate Roundly strictly in memory without writing `config.json` or modifying autostart registry keys, with instant taskbar restoration on exit.
- **Upgraded Droplet Optics & Motion Gate:** Continuous Liquid Glass optics with linear blur pyramid, coupled droplet transitions, Calm/Fluid/Instant motion profiles, and automated 60/120 Hz CV motion regression gating (`scripts/capture_motion_gate.ps1` + `scripts/analyze_motion_gate.py`).
- **Hardened Durability & Release Gates:** Dedicated durability suite (`roundly_durability_tests.exe`) covering corrupt config quarantine and atomic recovery, verified across all 6 test suites before packaging.

---

## Features

### 4 Clean Materials x 4 Native Shapes (Schema v4)
Roundly `1.3.0.0` separates taskbar styling cleanly into **Materials** and **Shapes** encoded via `Schema v4`:

- **4 Clean Materials:**
  - **Liquid Glass** (`0..100%` Frost, physical lens rim refraction, linear blur pyramid, contrast-clamped highlight optics)
  - **Frosted** (WinUI Acrylic frost surface with balanced translucency and subtle grain)
  - **Mica** (desktop-integrated opaque tint layer tuned for dark and light themes)
  - **Solid** (clean high-contrast opaque surface)
- **4 Native Shapes:**
  - **Islands** (modular floating pills for Start, Apps, and System)
  - **Floating Bar** (unified floating pill capsule)
  - **Circles** (individual circular app tiles + rounded tray pill)
  - **Docked** (classic edge-to-edge native bar)
- **Live Wallpaper Support:** Automatically detects live wallpaper engines (Rastra, Wallpaper Engine, Lively Wallpaper) and samples only the taskbar strip in local GPU memory via borderless `Windows.Graphics.Capture` (`graphicsCaptureWithoutBorder`), with zero disk recording, zero network traffic, disableable via Pause or Balanced/Battery Saver render engine on the App page, and automatic pause during fullscreen apps/games.
- **Wallpaper-Adaptive Color:** Extracts `OklabColor` and strip luminance percentiles from the active wallpaper (`GetWallpaperAnalysis` / `WallpaperAnalysisChanged`) and shifts surface tints harmoniously.
- **Native Usability & Hit-Testing:** `SetWindowRgn` click-through gaps between floating elements, Fitts's Law edge reach down to screen borders, and preserved native Win11 flyout acrylic transparency (`styleTrayOverflow = 0`).

### Event-Driven Dynamic States Engine
Zero background polling timers (`SetTimer` is avoided). State changes are driven by `RegisterShellHookWindow`, `SetWinEventHook`, and `RegisterPowerSettingNotification`, evaluated deterministically:

```
FullscreenApp > BatterySaver > StartOpen > SearchOpen > MaximizedWindow > VisibleWindow > Desktop
```

Each state can override material parameters and layout geometry independently (for instance, automatically docking a floating taskbar when a window is maximized or pausing live glass under Fullscreen / Battery Saver).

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
| **Daemon** | [`src/daemon`](src/daemon) | Tray icon, WinUI IPC server, `--try` safe preview mode, atomic `config.json` persistence & quarantine, `win11_profiles.json` loader, conflict scanner, Safe Mode watchdog, event-driven state monitor |
| **TAP Module** | [`src/tap`](src/tap) | COM `IObjectWithSite` + `IVisualTreeServiceCallback2` host inside `explorer.exe`, LIFO `PropertyRollbackJournal`, `FitSettleState`, `SquircleGeometrySource`, `RgnCalculator`, `RoleHealth` reporter |
| **Render Engine** | [`src/render`](src/render) | Out-of-process D3D11/DirectComposition surface generator (`roundly_render.exe`), HLSL shader [`roundly_glass.hlsl`](src/render/shaders/roundly_glass.hlsl), wallpaper `OklabColor` strip analyzer, local in-GPU WGC live wallpaper strip sampler, shared C ABI library `roundly_render_core.dll` |
| **Settings UI** | [`src/settings`](src/settings) | Fluent 2 WinUI 3 Workbench (.NET 10, `{x:Bind}` AOT-ready, `Appearance`, `Behavior`, `App`), DIP-synced `SwapChainPanel` GPU preview, `Schema v4` `PresetCodec`, ABI verifier (`--verify-structs` `19/19`) |
| **Shared Contract** | [`src/shared`](src/shared) | Packed POD IPC & appearance/preset/motion contracts (`roundly_types.h`, `roundly_ipc.h`, `roundly_appearance.h`, `roundly_preset_codec.h`, `roundly_motion.h`, `roundly_live_wallpaper.h`), rotating file logger & MiniDump crash handler (`roundly_log.{h,cpp}`) |

---

## Safety, Privacy & Windows 11 Compatibility

- **Zero-Install Safe Preview (`roundlyd.exe --try`):** Launches Roundly with read-only in-memory config and watchdog state. Never writes `config.json`, never touches autostart registry entries, and restores the native taskbar on exit.
- **Non-Destructive Native Taskbar Styling:** Roundly never replaces the Windows shell and never deletes or reparents native Explorer XAML elements; it adjusts `Opacity` and logs every property and `ElementChildVisual` change in `PropertyRollbackJournal` for LIFO rollback.
- **Daemon-Death Auto-Rollback:** `RoundlyTAP.dll` monitors the daemon PID via `RegisterWaitForSingleObject` and restores the native taskbar automatically if `roundlyd.exe` terminates.
- **Version-Agnostic Upgrade Handover:** `Hello` and `Detach` control messages bypass protocol version lockouts so a newer daemon cleanly detaches a previous TAP instance.
- **Safe Mode Crash Protection:** If `explorer.exe` exits with `RoundlyTAP*` blamed in Windows Event Log (`Application`, Event ID `1000`) or before `TapHeartbeat` twice within 60 seconds, Roundly enters Safe Mode (`safe_mode.flag`). Third-party `explorer.exe` crashes do not trigger Safe Mode.
- **Conflict Detector:** Scans `explorer.exe` modules read-only for incompatible third-party taskbar hooks (`TranslucentTB` / `ExplorerTAP.dll`, `Windhawk` / `Taskbar Styler`, `ExplorerPatcher`, `StartAllBack`) before touching any UI.
- **Build Profiles & Observation Mode:** `roundlyd.exe` selects local rules from [`profiles/win11_profiles.json`](profiles/win11_profiles.json) by Windows build and UBR. Newer unknown builds enter `win11-unknown-observe`, reporting `RoleHealth` and withholding styling unless all critical XAML roles are verified present.
- **100% Offline & Zero Telemetry:** No outbound network connections, no analytics, no remote crash uploads. See [`PRIVACY.md`](PRIVACY.md) for full details including Windows Graphics Capture disclosure.

### Supported Windows 11 Builds

| Windows 11 Release | Build Range | Status |
|---|---|---|
| **24H2** | `26100 - 26199` | Supported profile (`win11-24h2`) |
| **25H2** | `26200 - 26299` | Supported profile (`win11-25h2`) |
| **26H2** | `26300 - 27999` | Verified live (`win11-26h2`) |
| **26H1** | `28000 - 29999` | Supported profile (`win11-26h1`) |
| **Future builds** | `30000+` | Observation mode + `RoleHealth` (`win11-unknown-observe`) |
| **23H2 and older** | `< 26100` | Unsupported (styling disabled in observation mode) |

---

## Build, Test & Packaging

### Prerequisites
- Windows 11 (`10.0.26100.0` SDK or newer)
- Visual Studio 2022 Build Tools (MSVC `x64`, CMake, Ninja)
- .NET 10 SDK (`net10.0-windows10.0.26100.0`)

### Safe Preview Without Installation

```powershell
.\build\x64-release\bin\roundlyd.exe --try
```

### Build All Binaries & Run All 6 Test Suites

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -Arch x64 -RunTests
.\build\x64-release\tests\daemon_tests\roundly_durability_tests.exe
```

Optional CI/headless WARP test run, full x64 E2E release pipeline, live desktop soak, motion gate dry-run, and elevated WACK wrapper:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -Arch x64 -RunTests -AllowWarp
powershell -ExecutionPolicy Bypass -File .\scripts\verify_x64_release.ps1
powershell -ExecutionPolicy Bypass -File .\scripts\live_soak.ps1 -IdleSeconds 15
powershell -ExecutionPolicy Bypass -File .\scripts\capture_motion_gate.ps1 -Scenario All -DryRun
powershell -ExecutionPolicy Bypass -File .\scripts\run_wack_x64.ps1 -SelfSign
```

Run standalone self-checks, performance gate (includes `roundly_durability_tests.exe`), and ABI verification:

```powershell
.\src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe --verify-structs
.\build\x64-release\bin\roundlyd.exe --self-check
.\build\x64-release\bin\roundly_render.exe --self-test
powershell -ExecutionPolicy Bypass -File .\scripts\perf_gate.ps1 -SkipBuild -IdleSeconds 5
```

Build the `.msix` package (`0` PDBs inside staging/layout, includes `graphicsCaptureWithoutBorder`), `.appxsym`, portable `.zip`, and verified `SHA256SUMS.txt`:

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\build_msix.ps1 -Arch x64
powershell -ExecutionPolicy Bypass -File .\packaging\build_portable_zip.ps1 -Arch x64
```

---

## Distribution & License

`v1.3.0.0` is distributed as a free, open-source Windows x64 utility:
- **GitHub Releases** (portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`)
- **winget** (`azixxxxx.Roundly`, package publication follows moderation)

Roundly is free software licensed under the **GNU General Public License v3.0** (GPL-3.0). See [`LICENSE`](LICENSE) and [`PRIVACY.md`](PRIVACY.md) for terms and privacy commitments.
