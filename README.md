<p align="center">
  <img src="docs/assets/brink.svg" alt="brink icon" width="80" height="80" />
</p>

<h1 align="center">brink</h1>

<p align="center">
  Native Windows 11 PDF reader and markup application written in C++20.
</p>

## Overview

brink is a native PDF viewer and annotation app for Windows 11. It uses WinUI 3 with Mica Alt, Direct2D hardware rendering, and compositor-driven input to stay fast, lightweight, and responsive.

- **Performance and low resource usage:** Opens a 500-page PDF in ~4.6 ms, renders 512x512 tiles in 1.1-1.8 ms, and uses 0% CPU and GPU when idle. Prefers the integrated GPU on hybrid laptops and trims caches when minimized or on background tabs.
- **Fluid input and gestures:** Supports 120Hz focal-point pinch-to-zoom, smooth scrolling, and Precision Touchpad braking on the Windows compositor thread. Stylus ink runs on a dedicated high-priority input thread with hardware eraser tail and palm rejection.
- **Native Windows 11 integration:** Built with Fluent 2 controls, System/Light/Dark themes, independent GPU Dark Paper mode, default `.pdf` file association, native Print and Share dialogs, Windows OCR text actions, WinRT Read Aloud TTS, and live English/Turkish localization.

## Features

- **Reading & Navigation:** Multi-tab titlebar with tear-out windows, optional Vertical Tabs, Continuous/Single-Page/Two-Page Spread/Split-Screen layouts, Fit-to-Width/Page, Full-Screen (`F11`), and a collapsible Left Panel (Contents, Pages, Search, Notes).
- **Markup & Annotations:** Pressure-sensitive Pen, Smart Text and Freehand Multiply Highlighter, Whole-Stroke and Precision Eraser, Vector Shapes with 450ms Hold-to-Snap Auto-Shape, transparent resizable Text Boxes (`/FreeText`), Sticky Notes (`/Text`), and unified Undo/Redo.
- **Page Management & Forms:** Organize Pages workspace (drag-reorder, rotate, duplicate, delete, insert blank, merge, extract), non-JS AcroForm filling, and cross-viewer compatible atomic saving (`Ctrl+S`).

## Technical Stack

| Component | Technology |
| :--- | :--- |
| Language | C++20 (C++/WinRT) |
| UI Framework | WinUI 3 (Windows App SDK 2.7.2) |
| Rendering | Direct3D 11 + Direct2D 1.3 (`SwapChainPanel`) |
| Gestures & Ink | `InteractionTracker` + `CreateCoreIndependentInputSource` + `ID2D1Ink` |
| PDF Engine | MuPDF 1.28.7 (statically linked via vcpkg) |
| State & TTS | `nlohmann-json` 3.12.0, WinRT `SpeechSynthesizer` & `MediaPlayer` |

## Building from Source

### Prerequisites
- Windows 11 (x64) with PowerShell 5.1
- Visual Studio Build Tools 2026 (`v145` toolset) and Windows 11 SDK `10.0.26100.0`
- vcpkg (manifest mode, `x64-windows-static-md`) and WinApp CLI (`winapp`)

### Build & Test
```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
& $msbuild brink.sln /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal

.\x64\Release\stress_bench\stress_bench.exe --test-all
```

For MSIX staging, registration, and launch commands, see [AGENTS.md](AGENTS.md).

## Documentation

- [Architecture & Benchmarks](docs/architecture.md)
- [UI/UX Design Specification](docs/design.md)
- [Roadmap & Milestones](docs/roadmap.md)
- [Agent & Contributor Reference](AGENTS.md)

## License

brink is licensed under the [GNU Affero General Public License v3.0](LICENSE).
Third-party libraries: [MuPDF](https://mupdf.com/) (AGPLv3) and [nlohmann/json](https://github.com/nlohmann/json) (MIT).
