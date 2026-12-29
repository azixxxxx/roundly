<div align="center">

<br />

<img src="assets/logo.png" width="136" height="136" alt="Roundly" />

<h1>Roundly 1.3</h1>

<p>
  <strong>Light takes shape.</strong><br />
  Hardware-accelerated Liquid Glass, native floating geometry, borderless live wallpaper refraction, and event-driven dynamic states for the Windows 11 taskbar.
</p>

<p>
  <a href="https://github.com/azixxxxx/roundly/releases/latest"><img src="https://img.shields.io/badge/Release-v1.3.0.0-D9B889?style=flat-square&labelColor=0D0F14" alt="Release v1.3.0.0" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0-4EA1FF?style=flat-square&labelColor=0D0F14" alt="License GPL-3.0" /></a>
  <img src="https://img.shields.io/badge/Windows%2011-24H2%20%C2%B7%2025H2%20%C2%B7%2026H2%20%C2%B7%2026H1-0078D4?style=flat-square&labelColor=0D0F14" alt="Windows 11 24H2+" />
  <img src="https://img.shields.io/badge/GPU-0.197%20ms%20avg-3FB950?style=flat-square&labelColor=0D0F14" alt="0.197 ms GPU" />
  <img src="https://img.shields.io/badge/Idle%20CPU-0.000%25-3FB950?style=flat-square&labelColor=0D0F14" alt="0.000% Idle CPU" />
  <img src="https://img.shields.io/badge/Privacy-100%25%20Offline-8B949E?style=flat-square&labelColor=0D0F14" alt="100% Offline" />
</p>

<p>
  <a href="https://github.com/azixxxxx/roundly/releases/tag/v1.3.0.0"><strong>Download v1.3.0.0</strong></a>
  &nbsp;&middot;&nbsp;
  <a href="#whats-new-in-1300">What&rsquo;s New</a>
  &nbsp;&middot;&nbsp;
  <a href="#verified-performance">Benchmarks</a>
  &nbsp;&middot;&nbsp;
  <a href="#architecture">Architecture</a>
  &nbsp;&middot;&nbsp;
  <a href="#ai-engineering-credits">Models &amp; Credits</a>
  &nbsp;&middot;&nbsp;
  <a href="PRIVACY.md">Privacy</a>
</p>

<br />

<img src="website/public/media/v13-appearance-liquid.png" width="880" alt="Roundly 1.3 WinUI 3 Workbench — Liquid Glass Islands" />

<br />
<br />

<table>
  <tr>
    <td align="center" width="50%">
      <img src="website/public/media/v13-shapes-circles.png" alt="Roundly 1.3 Circles" /><br />
      <sub><strong>Circles &middot; Liquid Glass 2.1</strong> &mdash; Per-icon optical glass medallions</sub>
    </td>
    <td align="center" width="50%">
      <img src="website/public/media/v13-edges-vertical.png" alt="Roundly 1.3 Vertical Edge" /><br />
      <sub><strong>All 4 Screen Edges</strong> &mdash; Bottom, Top, Left &amp; Right native geometry</sub>
    </td>
  </tr>
  <tr>
    <td align="center" colspan="2">
      <img src="website/public/media/v13-automation-battery.png" width="760" alt="Roundly 1.3 Automation & Laptop Battery Saver" /><br />
      <sub><strong>Automation &amp; Laptop Battery Saver</strong> &mdash; Event-driven rules with game auto-pause</sub>
    </td>
  </tr>
</table>

</div>

---

## Overview

Roundly brings physical **Liquid Glass optics** and **modular floating geometry** directly to the native Windows 11 taskbar (`Shell_TrayWnd` and secondary monitor taskbars). Instead of replacing Explorer or patching system binaries, Roundly attaches non-destructively via XAML Diagnostics (`IVisualTreeServiceCallback2`), renders refracted surfaces out-of-process in **Direct3D 11 + HLSL + DirectComposition**, and runs an on-demand **WinUI 3 (.NET 10)** Settings Workbench that unloads completely when closed.

**Zero shell replacements. Zero background polling timers. 100% offline with zero telemetry.**

---

## What&rsquo;s New in `1.3.0.0`

| Pillar | Highlights |
|---|---|
| **4 Materials &times; 4 Native Shapes** | Focused Material-First catalog (**Liquid Glass**, **Frosted**, **Mica**, **Solid**) paired with four native geometries (**Islands**, **Floating Bar**, **Circles**, **Docked**) across all **4 screen edges** (`Bottom`, `Top`, `Left`, `Right`). |
| **Liquid Glass 2.1 Optics** | Unified 64-SDF HLSL shader (`roundly_glass.hlsl`) shared 1:1 between live taskbar and Settings preview, 5-mip linear blur pyramid, continuous `0..100%` frost, flush screen-edge `Docked` SDF, and wallpaper-adaptive `OklabColor` tinting. |
| **Borderless Live Wallpapers** | Automatic detection for **Rastra**, **Wallpaper Engine**, and **Lively Wallpaper** with strictly local in-GPU taskbar strip sampling via `Windows.Graphics.Capture` (`graphicsCaptureWithoutBorder`), zero disk recording, and automatic pause in fullscreen apps/games. |
| **Laptop Battery Saver &amp; Automation** | Zero-polling event-driven rule engine (`FullscreenApp > BatterySaver > StartOpen > SearchOpen > MaximizedWindow > VisibleWindow > Desktop`) that automatically lightens rendering on battery and pauses glass during gaming. |
| **Zero-Install Safe Preview (`--try`)** | Test Roundly purely in memory (`roundlyd.exe --try`) without touching `config.json` or autostart keys, with instant taskbar rollback on exit. |
| **Unbreakable Delivery &amp; Rollback** | Surface v2 (`SurfaceKey` + idempotent `PresentedSurface`), daemon-death auto-rollback, LIFO `PropertyRollbackJournal`, crash-isolated `Safe Mode`, and atomic config quarantine (`roundly_durability_tests.exe`). |

---

## Verified Performance

Measured on Windows 11 x64 (`2880&times;1800`, 200% DPI, Intel Arc 140V) through the automated release &amp; performance gate (`scripts/perf_gate.ps1` and `scripts/verify_x64_release.ps1`):

| Metric | Verified Result | Notes |
|---|---|---|
| **GPU Frame Time (24-SDF Liquid Glass)** | **`0.197 ms` avg** (`0.224 ms` p95) | Full `2880&times;96` taskbar strip, well below `0.28 ms` GA budget |
| **Static Idle CPU** | **`0.000%`** | `QueryProcessCycleTime` single-core delta, zero polling timers |
| **Strip VRAM Budget** | **`&le; 4 MB`** | Per-monitor strip crop with idle GPU surface release |
| **Automated Verification Suites** | **6 / 6 PASS (`56,000+` checks)** | `contracts`, `tap`, `daemon`, `durability`, `render`, `settings` + `19/19` packed ABI |
| **Live Soak Reliability** | **0 Explorer crashes** | 1-hour continuous stress test + abrupt worker kill recovery (`469 ms`) |

---

## Architecture

```mermaid
flowchart LR
    UI["Roundly.Settings<br/>(WinUI 3 · .NET 10 · on-demand)"] -->|"Named Pipe: RoundlyDaemonIpc"| Daemon["roundlyd.exe<br/>(Tray · Watchdog · State Engine · Profiles)"]
    UI -.->|"C ABI in-process GPU preview"| RenderCore["roundly_render_core.dll<br/>(D3D11 + Unified HLSL Shader)"]
    Daemon -->|"InitializeXamlDiagnosticsEx + RoundlyTapIpc"| TAP["RoundlyTAP.dll<br/>(in explorer.exe: XAML · Rgn · Rollback)"]
    Daemon -->|"RoundlyRenderIpc"| RenderWorker["roundly_render.exe<br/>(D3D11 · DirectComposition · WGC)"]
    RenderWorker -->|"Shared Surface Handle (Surface v2)"| TAP
```

| Component | Path | Responsibility |
|---|---|---|
| **Daemon** | [`src/daemon`](src/daemon) | Tray menu, WinUI IPC server, `--try` safe preview, atomic `config.json` durability &amp; quarantine, `win11_profiles.json` loader, conflict scanner, Safe Mode watchdog, event-driven state engine |
| **TAP Module** | [`src/tap`](src/tap) | COM `IObjectWithSite` + `IVisualTreeServiceCallback2` host inside `explorer.exe`, LIFO `PropertyRollbackJournal`, `FitSettleState`, `SquircleGeometrySource`, 4-edge `RgnCalculator`, `HwndRgnDeduplicator`, `[FITCHECK]` corridor guard |
| **Render Engine** | [`src/render`](src/render) | Out-of-process D3D11/DirectComposition surface generator (`roundly_render.exe`), unified HLSL shader [`roundly_glass.hlsl`](src/render/shaders/roundly_glass.hlsl), `OklabColor` strip analyzer, local in-GPU WGC live wallpaper sampler, shared C ABI `roundly_render_core.dll` |
| **Settings UI** | [`src/settings`](src/settings) | Fluent 2 WinUI 3 Workbench (EN/RU), DPI-synced `SwapChainPanel` live GPU preview, `Schema v4` `PresetCodec`, ABI verifier (`--verify-structs` `19/19`) |
| **Shared Contract** | [`src/shared`](src/shared) | Packed POD IPC, appearance/preset/motion contracts, live wallpaper detector, rotating logger &amp; MiniDump crash handler |

---

## Safety, Privacy &amp; Windows 11 Compatibility

- **Non-Destructive Native Styling:** Never patches system files and never deletes or reparents Explorer XAML nodes; every visual property change is recorded in `PropertyRollbackJournal` for LIFO restoration.
- **Automatic Rollback &amp; Safe Mode:** `RoundlyTAP.dll` monitors the daemon PID via `RegisterWaitForSingleObject` and restores the taskbar immediately if `roundlyd.exe` terminates. If `explorer.exe` crashes with `RoundlyTAP*` blamed in Event ID `1000` twice within 60 seconds, Roundly enters Safe Mode (`safe_mode.flag`).
- **Conflict Guard:** Scans `explorer.exe` read-only for conflicting taskbar hooks (`TranslucentTB`, `Windhawk`, `ExplorerPatcher`, `StartAllBack`) before applying styling.
- **100% Offline &amp; Zero Telemetry:** No outbound network requests, no analytics, no disk recording of captured pixels. See [`PRIVACY.md`](PRIVACY.md).

### Supported Windows 11 Builds

| Windows 11 Release | Build Range | Profile Status |
|---|---|---|
| **24H2** | `26100 - 26199` | Supported (`win11-24h2`) |
| **25H2** | `26200 - 26299` | Supported (`win11-25h2`) |
| **26H2** | `26300 - 27999` | Verified live (`win11-26h2`) |
| **26H1** | `28000 - 29999` | Supported (`win11-26h1`) |
| **Future builds** | `30000+` | Observation mode + `RoleHealth` (`win11-unknown-observe`) |
| **23H2 and older** | `< 26100` | Unsupported (styling disabled in observation mode) |

---

## Quick Start &amp; Build from Source

### Try Without Installing
Download `Roundly_1.3.0.0_x64_portable.zip` from [GitHub Releases](https://github.com/azixxxxx/roundly/releases/tag/v1.3.0.0), verify `SHA256SUMS.txt`, and run:

```powershell
.\roundlyd.exe --try
```

### Build &amp; Verify from Source

**Prerequisites:** Windows 11 (`10.0.26100.0` SDK+), Visual Studio 2022 Build Tools (MSVC `x64`, CMake, Ninja), .NET 10 SDK (`net10.0-windows10.0.26100.0`).

```powershell
# Build C++20, HLSL shaders, WinUI 3 Settings, and run all test suites
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -Arch x64 -RunTests
.\build\x64-release\tests\daemon_tests\roundly_durability_tests.exe

# Standalone ABI, daemon, render, and performance gates
.\src\settings\bin\x64\Release\net10.0-windows10.0.26100.0\Roundly.Settings.exe --verify-structs
.\build\x64-release\bin\roundlyd.exe --self-check
.\build\x64-release\bin\roundly_render.exe --self-test
powershell -ExecutionPolicy Bypass -File .\scripts\perf_gate.ps1 -SkipBuild -IdleSeconds 5

# Package MSIX, symbols (.appxsym), Portable ZIP, and SHA256SUMS.txt
powershell -ExecutionPolicy Bypass -File .\packaging\build_msix.ps1 -Arch x64
powershell -ExecutionPolicy Bypass -File .\packaging\build_portable_zip.ps1 -Arch x64
```

---

## AI Engineering Credits

Roundly `1.3.0.0` was designed, engineered, audited, and stress-tested through a multi-model collaborative workflow under human product direction:

| Model / Family | Role in Roundly 1.3 |
|---|---|
| **Google Gemini (`Neon` &middot; `Carbon` &middot; `Helium`)** | Lead orchestration &amp; integration, unified HLSL Liquid Glass 2.1 shader &amp; swatch renderer, `Surface v2` / DirectComposition delivery, WinUI 3 Settings Workbench, Windows 11 internals research, and 1-hour live laptop stress QA |
| **Anthropic Claude (`Opus`)** | Architecture council co-lead, adversarial security / race-condition / WGC borderless reviews, multi-wave diff audits, and GA release sign-off |
| **OpenAI (`Astra` / Codex)** | Motion ownership architecture (`SceneSnapshot`, 0-frame `TapLayoutCommitGate`, `RunningIndicator` corridor choreography), and 30-second promo motion design direction |
| **DeepSeek (`DS 1214`)** | C++20 `RoundlyTAP.dll` native layout engine, `HwndRgnDeduplicator`, 4-edge geometry polish, and deep static core audits |
| **Mistral (`Mistral 5`)** | `roundlyd.exe` IPC &amp; tray refactoring, Schema v4 backward-compatible codec hardening, and durability test coverage |
| **StepFun** | Parallel subsystem exploration and defect discovery during multi-agent GA audit sweeps |

---

## Distribution &amp; License

`v1.3.0.0` is distributed as a free, open-source Windows x64 utility:
- **GitHub Releases:** Portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`, and official 60 FPS promo showcase
- **winget:** `azixxxxx.Roundly` *(package publication follows moderation)*

Roundly is free software licensed under the **GNU General Public License v3.0** (`GPL-3.0`). See [`LICENSE`](LICENSE) and [`PRIVACY.md`](PRIVACY.md).
