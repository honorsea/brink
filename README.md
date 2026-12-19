<p align="center">
  <img src="brink.svg" alt="brink icon" width="88" height="88" />
</p>

<h1 align="center">brink</h1>

<p align="center">
  <strong>A blazing-fast, lightweight, native Windows 11 PDF reader &amp; markup app.</strong><br/>
  Built in C++20 (C++/WinRT + WinUI 3 + Direct3D 11 / Direct2D 1.3 + MuPDF).
</p>

---

## Core Objectives & Design Principles

**brink** captures the speed, cohesion, and effortless pen/touch fluidity of legacy Microsoft Edge's PDF viewer—reimagined natively for Windows 11 with **Fluent Design 2**, zero browser/WebView bloat, and minimal CPU, GPU, RAM, and battery draw.

- **One Unified Compositor:** Single-window WinUI 3 shell (Mica Alt backdrop, no XAML Islands, no multi-HWND seams) paired with one hardware-accelerated `SwapChainPanel` document canvas.
- **Strict Two-Bar Spatial Economy:** Never stacks extra toolbars or floating search strips above the document—just **Bar 1** (`TabView` title bar with concave corner fillets, zero top-left branding) and **Bar 2** (mode-swapping Command Bar across Reading, Plum Markup, and Slate-Teal Read Aloud modes).
- **Event-Driven, Strictly 0% Idle Power:** No continuous 60/120 FPS game loop and zero background polling timers. When you stop scrolling or writing, CPU and GPU usage drop to **`0.000%`**.
- **Smart Caching + iGPU Preference:** Explicitly selects the low-power integrated GPU (`DXGI_GPU_PREFERENCE_MINIMUM_POWER`) on hybrid laptops, caches parsed PDF display lists and rendered GPU tiles within strict budgets, and trims aggressively on background tab switch or window minimize.
- **Zero-Lag Pen & 120Hz Gestures:** Off-UI-thread stylus polling (`CreateCoreIndependentInputSource`) into hardware-accelerated `ID2D1Ink` on a waitable flip-model swap chain (`SetMaximumFrameLatency(1)`), paired with compositor-thread `InteractionTracker` pinch-to-zoom and instant Precision Touchpad braking.
- **Strictly Deferred Lazy UI:** Empty `SidebarHost`, `InlineOverlayCanvas`, and `PageOrganizerHost` slots keep cold startup down to ~40 live UIA elements, with true `ItemsWrapGrid` + `DataTemplate` virtualization for 500+ page documents.
- **Single PDF Engine Behind an Adapter:** Uses **MuPDF** behind `IDocumentEngine`, eliminating multi-engine glue in v1 while keeping v2+ support for EPUB, CBZ, and XPS clean.

---

## Architecture & Technology Stack

| Layer | Implementation |
| :--- | :--- |
| **Language & Runtime** | **C++20** (C++/WinRT) — single native x64 binary, zero .NET/GC pauses |
| **UI Shell & Chrome** | **WinUI 3** (Windows App SDK `2.7.2`), Mica Alt backdrop, Fluent 2 controls |
| **Canvas Rendering** | **Direct3D 11 + Direct2D 1.3** (`ID2D1DeviceContext3`) on `SwapChainPanel`, waitable flip-model swap chain, iGPU preference |
| **Scroll & Pinch Physics** | **`InteractionTracker` + `VisualInteractionSource`** (`ExpressionAnimation`-bound focal-point zoom + smooth scroll modifier) |
| **Low-Latency Stylus Ink** | **`CreateCoreIndependentInputSource(Pen)`** on dedicated high-priority thread + **`ID2D1Ink`** + lazy `CLSID_D2D1Blend` Multiply |
| **Dark Paper GPU Effect** | Lazy `CLSID_D2D1ColorMatrix` composable with Multiply highlighters (zero PDF mutation, auto-released when off) |
| **PDF Engine** | **MuPDF `1.28.7`** (statically linked via vcpkg `x64-windows-static-md`) |
| **Read Aloud** | OS-native WinRT `SpeechSynthesizer` + `MediaPlayer` |
| **Local State** | Atomic JSON at `%LOCALAPPDATA%\brink\state.json` via `nlohmann-json` `3.12.0` |

### Threading & Memory Model

- **Thread 1 (UI Thread):** WinUI 3 chrome, tabs, sidebar, inline overlays, command dispatch. Zero disk I/O or PDF rasterization.
- **Thread 2 (OS Compositor Thread):** `InteractionTracker` inertial scrolling, focal-point pinch-to-zoom, and WinUI transitions.
- **Thread 3 (Independent Input / Ink Thread):** `DispatcherQueueController::CreateOnDedicatedThread()` at `THREAD_PRIORITY_ABOVE_NORMAL` draining `GetIntermediatePoints()` directly into wet `ID2D1Ink`.
- **Thread 4 (Per-Document MuPDF Worker):** Single-threaded `fz_document` owner with strict priority queue (**visible tiles → text/form hit-test → `±1` adjacent prefetch → thumbnails & search**) and $O(1)$ visible-range backlog culling.
- **Memory Budgets:**
  - **GPU Pass 1 (384px previews):** `32 MB` cap (`±24` page spatial pruning on settle)
  - **GPU Pass 2 (512×512 crisp tiles):** `128 MB` cap (`±12` page spatial pruning on settle)
  - **MuPDF `fz_display_list` LRU:** `96 MB` active (`8 MB` background tabs, `0` when minimized) + `32 MB` MuPDF resource store
  - **Lazy Text Extraction (`fz_stext_page`):** 16-page LRU

---

## Project Structure

```text
brink/
├── AGENTS.md                         # Compact agent routing table, build commands & gotchas
├── brink.sln                         # Visual Studio solution (brink + stress_bench)
├── brink.svg                         # Master vector app icon source
├── plan.md                           # Full architecture roadmap & milestone logs (M1–M7)
├── design.md                         # Fluent 2 two-bar UI/UX specification
├── vcpkg.json                        # vcpkg manifest (libmupdf, nlohmann-json)
├── NuGet.Config                      # NuGet feeds for Windows App SDK
└── src/
    ├── core/                         # Pure C++20 engine, layout, markup & persistence
    │   ├── CoreUtils.h               # Shared UTF-8/UTF-16, Win32 error, atomic file replace
    │   ├── IDocumentEngine.h         # Adapter boundary (MuPDF now; EPUB/CBZ/XPS in v2+)
    │   ├── MuPdfEngine.h/.cpp        # MuPDF open, fast /Pages DFS, zero-copy tile raster, search, forms, abort
    │   ├── MuPdfAnnotations.cpp      # Spec-compliant /Ink, /Highlight, /FreeText, /Text, Shapes & atomic save
    │   ├── MuPdfPageOps.cpp          # Page Reorder, Rotate, Delete, Duplicate, Merge, Extract, InsertBlank
    │   ├── DocumentWorker.h/.cpp     # Per-tab worker thread, std::variant priority queue, sync print render
    │   ├── AnnotationStore.h/.cpp    # Thread-safe markup store, undo/redo, ClearInk, Auto-Shape replace, remap
    │   ├── InkTypes.h                # 72-DPI normalized ink strokes & persisted tool settings
    │   ├── MarkupTypes.h             # /Highlight, /FreeText, /Text, Shapes, Outline, Search, Forms
    │   ├── ShapeRecognizer.h/.cpp    # O(N) GoodNotes-style Hold-to-Snap classifier (Line/Arrow/Oval/Rect)
    │   ├── StrokeGeometry.h/.cpp     # Exact CCW variable-width round-nib PDF outline generator
    │   ├── StrokeSplitter.h/.cpp     # AABB swept-capsule hit-test & precision polyline splitter
    │   ├── PageLayout.h/.cpp         # Continuous, SinglePageFit, TwoPageSpread (+ cover offset)
    │   └── AppStateStore.h/.cpp      # Atomic JSON persistence (geometry, bounded MRU/states, presets, theme)
    ├── brink/                        # WinUI 3 packaged Windows 11 application
    │   ├── App.xaml/.h/.cpp          # Single-instance AppLifecycle, .pdf FileTypeAssociation, clean multi-window exit
    │   ├── MainWindow.xaml/.h/.cpp   # Window shell, HWND titlebar subclass, render loop & full resource shutdown
    │   ├── DocumentSession.h         # Per-tab isolated state (lazy worker, annotations, viewport, caches)
    │   ├── Package.appxmanifest      # MSIX manifest, ExecutionAlias, .pdf FileTypeAssociation
    │   ├── brink.vcxproj / brink.rc  # MSBuild project (custom WinUI XAML passes) + Win32 icon RC
    │   ├── Assets/                   # brink.ico, multi-size Fluent 2 PdfFileIcon*.png, app logos
    │   ├── UI/                       # Modular UI subsystems (~216–784 lines each for fast navigation)
    │   │   ├── BrinkStyles.xaml      # Shared Fluent 2 mode button styles, inline editor & GridView DataTemplates
    │   │   ├── Localization.h        # Zero-overhead live English & Turkish (tr-TR) string table + OS detection
    │   │   ├── UiHelpers.h           # Photos/Snipping-Tool palettes, concentric Ellipse swatches, wave preview, cursors
    │   │   ├── MainWindow_Tabs.cpp   # Equal-width tabs, lazy workers, memoized recents, tear-out, unsaved close prompts
    │   │   ├── MainWindow_Chrome.cpp # Themes, Language, Dark Paper, centered toolbar, Vertical Tabs merge, Print, Share, Save
    │   │   ├── MainWindow_Input.cpp  # Pointer/pen/shape/TextBox drag, Ctrl+A, text selection, Copy link, arrow navigation
    │   │   ├── MainWindow_Sidebar.cpp# Deferred Left Panel with Thread-2 Compositor slide-in & zero-resize SwapChainPanel
    │   │   ├── MainWindow_Organizer.cpp # Deferred incremental Organize Pages (zero-flicker ops + Duplicate button)
    │   │   ├── MainWindow_Overlays.cpp  # Transparent resizable FreeText + mini toolbar, Sticky Note, AcroForms, Windows OCR
    │   │   ├── MainWindow_Split.cpp     # Deferred Split-Screen dual-pane reader (independent worker/renderer/viewport)
    │   │   ├── MainWindow_Flyouts.cpp   # Acrylic Photos-style Pen/Highlighter flyouts & horizontal Shapes bar
    │   │   └── MainWindow_ReadAloud.cpp # OS-native TTS SpeechSynthesizer + MediaPlayer + sentence highlights
    │   ├── Graphics/
    │   │   ├── GraphicsDevice.h/.cpp # iGPU D3D11/D2D 1.3 device, waitable swap chain, Trim() & clean detach
    │   │   └── TileRenderer.h/.cpp   # Seam-free two-pass tiled renderer, Fit-to-Page, Multiply, Dark Paper
    │   ├── Ink/
    │   │   └── InkInputController.h/.cpp  # Thread 3 pen pipeline, palm rejection, eraser tail, 450ms Auto-Shape
    │   └── Viewport/
    │       └── ViewportController.h/.cpp  # Clamped InteractionTracker zoom, X-rail lock, discrete page turns
    └── stress_bench/                 # Headless benchmark + M2–M7 regression & round-trip test suite
        ├── main.cpp
        └── stress_bench.vcxproj
```

---

## Feature Checklist

### Implemented (Beta v0.1.9.4 - Milestones 1-9 Complete)

- **Shell, Tabs & Windowing**
  - [x] Single-window Mica Alt WinUI 3 shell with strict two-bar chrome (zero top-left branding), unified elevated active tab + toolbar surface, recessed canvas well, and custom Title Bar right-click menu (via HWND subclassing)
  - [x] Equal-width `TabView` with tear-out to new windows, zero-flash New Tab switching, middle-click close, `Ctrl+T` / `Ctrl+W` / `Ctrl+Tab`, and `Reopen closed tab` (`Ctrl+Shift+T`)
  - [x] Optional **Vertical Tabs** mode that collapses Bar 1 into Bar 2 (keeping left & center controls in place) with Arc-style tab cards inside the collapsible Left Panel
  - [x] Single-instance activation (`AppInstance::FindOrRegisterForKey`) redirecting Explorer/CLI PDF launches into new tabs (synchronous `IStorageFile` extraction + `AllowSetForegroundWindow`), unsaved-changes confirmation on tab/window close, and clean full-resource shutdown on exit
  - [x] Ultra-minimal New Tab Page (drop zone + `Open PDF` + memoized `Recent` cards with page count, file size, and relative timestamp)
  - [x] Three theme modes (**System**, **Light**, **Dark**) with seamless `#28282A` Dark Mode tab-to-toolbar surface & synced native Windows 11 caption buttons, independent GPU **Dark paper** toggle, and live-switching **Localization** (`System` / `English` / `Türkçe`) with zero restart
  - [x] True-centered responsive Command Bar with crisp `16px` Fluent 2 iconography (`{ThemeResource SymbolThemeFontFamily}`) and right-aligned keyboard accelerators (`Ctrl+\`, `F11`)
  - [x] Native Windows 11 **Default PDF Viewer** registration (`.pdf` `FileTypeAssociation`, distinct multi-size Fluent 2 `PdfFileIcon*.png` & `brink.ico` assets)
  - [x] Top-toolbar **Save** button (with dirty indicator), native Win32 **Print** dialog (`PrintDlgExW` + GDI PDF page printing, `Ctrl+P`), native Windows 11 **Share** sheet, async **Document info** dialog, and full Fluent 2 context menus (including **Copy link** when right-clicking PDF hyperlinks)

- **Reading, Navigation & Gestures**
  - [x] Seam-free two-pass progressive rendering (384px instant previews + aliased pixel-snapped 512×512 crisp tiles + `±1` adjacent crisp prefetch + zero-copy rasterization)
  - [x] Continuous vertical scroll (with horizontal X-rail lock), Single-page fit, Two-page book spread (with discrete page/spread scroll & swipe turns + full arrow-key navigation across all modes), **Split-Screen dual-pane view** (`Ctrl+\`, independent worker/renderer/viewport + sync scroll + resizable divider), exact Fit-to-width / Fit-to-page, Zoom presets (`50%`–`300%`), and Full-screen presentation (`F11`)
  - [x] 120Hz compositor-native focal-point pinch-to-zoom (clamped at 19%/600% bounds so zooming stays centered), smooth scroll acceleration, elastic overscroll bounce, and instant 2-finger rest-to-stop braking
  - [x] Deferred Left Panel with Thread-2 Compositor slide-in animation and zero-resize `SwapChainPanel` (`ViewportController::SetLeftInset` — zero DWM flash!): **Tabs** (vertical mode), **Contents**, truly virtualized **Pages** thumbnails, incremental cancellable **Search** (bold snippets, Match Case `Aa`, Clear `×`), and **Notes**
  - [x] Mouse text selection (double-click word, triple-click line, `Ctrl+A` select all on active page, `Ctrl+C` copy, `H` highlight selection) + built-in **Windows 11 OCR Text Actions** (`Windows.Media.Ocr` clickable line overlay)
  - [x] **Read Aloud Mode** (unified Slate-Teal `#26595E` chrome, normal Fluent 2 buttons, OS-native WinRT TTS, Play/Pause/Prev/Next, theme-synced Voice & Speed options, slate-teal sentence highlighting on canvas, automatic page advance)

- **Markup & Annotations (Unified Plum `#5B3566` Mode)**
  - [x] Off-UI-thread pressure-sensitive **Pen** (`ID2D1Ink`, Photos-style Acrylic 30-color flyout with concentric `Ellipse` swatches, vibrant live wave preview, size slider, pressure toggle, hardware eraser tail, automatic palm rejection, `Draw with touch` toggle)
  - [x] Dual-mode **Highlighter** (Photos-style Acrylic 6-color flyout, two-tone `Highlight` + `HighlightFill` icon): Smart text-snapping (`/Highlight` with `/QuadPoints`) and Freehand (`D2D1_BLEND_MODE_MULTIPLY` over crisp text)
  - [x] Dual-mode **Eraser**: distinct Whole-stroke & Precision (`PointErase`) icons, persisted last eraser mode, plus undoable **Erase all ink on page** and **Erase all ink in document** (`ClearAllInk`)
  - [x] Vector **Shapes** (`Rectangle`, `RoundedRect`, `Ellipse`, `Triangle`, `Line`, `Arrow`) in a horizontal bar with Acrylic Outline/Fill popups, **GoodNotes-style 450ms Hold-to-Snap Auto-Shape** (`PenSparkle`), live drag & post-placement move/resize, and spec-compliant `/Square` / `/Circle` / `/Line` + `/AP /N` serialization
  - [x] Transparent, borderless-at-rest **Text Box (`/FreeText`)** with click-and-drag initial width, live right-edge resize handle, auto-growing wrapped height, 1:1 `Segoe UI` wrap-width parity, immediate keyboard focus, and Fluent 2 floating mini toolbar (6 colors including White, `A-`/`A+`, **B**, *I*, Delete)
  - [x] **Sticky Note (`/Text`)** pin badges with theme-aware popup comment editor
  - [x] Unified gesture-batched **Undo / Redo** (`Ctrl+Z` / `Ctrl+Y`) across all annotation types

- **Page Management, AcroForms & Saving**
  - [x] Deferred, truly virtualized **Organize Pages** workspace (`Ctrl+Shift+O`) with zero-flicker incremental grid updates: drag-and-drop reorder, Rotate 90° CCW/CW, top-toolbar + per-card **Duplicate**, Delete, `+ Blank` page, `Merge…`, `Extract…`, `Select all`
  - [x] Automatic live annotation remapping & rotation synchronization on page reorder/rotate/delete/duplicate/insert
  - [x] Lazy, non-JS **AcroForm** filling (text, multiline, password, checkbox, radio button, dropdown) with subtle D2D field hints and zero XAML controls until clicked
  - [x] Spec-compliant cross-viewer saving (`Ctrl+S` / `Ctrl+Shift+S`): filled variable-width `/AP /N` appearance streams, digital signature (`/Sig`) warning + **Save a Copy**, and crash-safe atomic write (`file.pdf.tmp` → flush → `ReplaceFileW`)

### Planned / Future Roadmap (v2+)

- [ ] **Trusted Store / Azure Signing & ARM64:** Microsoft Store / Azure Trusted Signing (zero manual cert install), auto-updates, and `ARM64` `.msixbundle` for Snapdragon X laptops
- [ ] **Additional Document Formats:** EPUB, CBZ, and XPS reading behind the existing `IDocumentEngine` adapter boundary
- [ ] **Pro PDF & Annotation Tools:** Digital signature verification & visual signature stamps, true content-destroying redaction, image insertion, cross-page text selection, PDF size optimization, and export pages to PNG/JPEG
- [ ] **Auto-Save & Session Restore:** Optional crash-recovery draft journaling and reopen-last-tabs on startup
- [ ] **User Bookmarks & Additional Languages:** Custom editable bookmarks in Contents, customizable warm/sepia paper tints, and additional UI localizations in `UI/Localization.h`

---

## Verified Performance & Resource Benchmarks (`Release|x64`)

Measured on a 500-page synthetic stress PDF (`stress_500.pdf`) in `Release|x64`:

| Metric | Result |
| :--- | :--- |
| **Idle CPU (Reading / Markup / Read Aloud / Organize / Dark Paper / Minimized)** | **`0.000%`** (`0 ms` over 2s) |
| **Cold Startup Live UIA Tree** | **40 lines** (0 sidebar / organizer / overlay elements) |
| **500-Page Document Open (`openAvg`)** | **`4.64 ms`** |
| **Cold / Warm 512×512 Tile Render** | **`1.77 ms`** cold / **`1.14 ms`** warm (`1.0 MB` zero-copy heap) |
| **120Hz Annotation Frame Query (`10,000` frames × 2 pages)** | **`0.018 ms`** (lock-free atomic fast-path) |
| **500-Page Full-Document Search (`searchMiss`)** | **`244.6 ms`** (zero-quad `FastTextPrefilterDevice`) |
| **Cold 500-Page Working Set (Reading Mode)** | **`154.0 MB`** |
| **500-Page Organize Pages Open (WS / Delta / UIA)** | **`179.8 MB`** (`+25.8 MB` delta, `210` UIA lines) |
| **500-Page Sidebar Thumbnails Open (Delta / UIA)** | **`+1.5 MB`** delta, `89` UIA lines |
| **Self-Contained Signed MSIX Size (`brink_0.1.9.4_x64.msix`)** | **`76.41 MB`** (bundles Windows App SDK 2.7.2 + VC++ runtime + MuPDF, zero external deps) |

---

## Build Environment & How to Build

### Prerequisites

- **OS / Arch:** Windows 11 x64 (`AMD64`), Windows PowerShell 5.1 (note: use `;` instead of `&&` / `||`)
- **Compiler / Toolchain:** Visual Studio Build Tools 2026 (`C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools`), Platform Toolset **`v145`**, Windows 11 SDK **`10.0.26100.0`**
- **Packaging & UI CLI:** **WinApp CLI `0.8.0`** (`winapp`)
- **Dependencies:**
  - NuGet: `Microsoft.WindowsAppSDK` `2.7.2` + `Microsoft.Web.WebView2` (restored via `NuGet.Config`)
  - vcpkg (manifest mode, triplet `x64-windows-static-md`): `libmupdf` `1.28.7`, `nlohmann-json` `3.12.0`

### 1. Build `brink.sln` (`Release|x64`)

```powershell
& "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\MSBuild\Current\Bin\MSBuild.exe" brink.sln -p:Configuration=Release -p:Platform=x64 -m -v:minimal
```

### 2. Run Headless Unit, Round-Trip & Performance Tests (`stress_bench.exe`)

```powershell
$sb = "x64\Release\stress_bench\stress_bench.exe"
& $sb --test-all
& $sb --bench-m6 test_pdfs\stress_500.pdf
```

### 3. Stage, Register & Package Self-Contained Signed MSIX (v0.1.9.4)

`brink.vcxproj` sets `<WindowsAppSDKSelfContained>true</WindowsAppSDKSelfContained>`, so `Release|x64` packages the full Windows App SDK runtime and VC++ runtime DLLs inside the MSIX with **zero external dependencies**.

> **Important:** Always unregister any existing `brink.pdf` package before registering a new build path/config.

```powershell
Stop-Process -Name brink -Force -ErrorAction SilentlyContinue
Get-AppxPackage brink.pdf | Remove-AppxPackage -ErrorAction SilentlyContinue

$relAppX = "c:\Users\Onur\Desktop\brink\x64\Release\brink\AppX"
if (Test-Path $relAppX) { Remove-Item $relAppX -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$relAppX\Assets","$relAppX\UI" | Out-Null

Get-ChildItem "x64\Release\brink" -File |
  Where-Object { $_.Extension -notin '.pdb','.lib','.exp','.ilk','.iobj','.ipdb','.recipe','.log','.txt' } |
  Copy-Item -Destination $relAppX -Force
Get-ChildItem "x64\Release\brink" -Directory | Where-Object { $_.Name -notin 'AppX' } |
  ForEach-Object { Copy-Item $_.FullName -Destination $relAppX -Recurse -Force }
Copy-Item "src\brink\Assets\*.png","src\brink\Assets\brink.ico" "$relAppX\Assets\" -Force

# Bundle VC++ runtime DLLs for standalone deployment on clean Windows 11 machines
foreach ($d in "vcruntime140.dll","vcruntime140_1.dll","msvcp140.dll","msvcp140_1.dll","msvcp140_2.dll","concrt140.dll") {
  Copy-Item (Join-Path $env:SystemRoot "System32\$d") $relAppX -Force
}

Add-AppxPackage -Register "$relAppX\AppxManifest.xml"

# Package & sign with self-signed cert (CN=brink)
winapp package "$relAppX" --output "c:\Users\Onur\Desktop\brink\Release\v0.1.9.4\brink_0.1.9.4_x64.msix" --cert "c:\Users\Onur\Desktop\brink\Release\v0.1.9\private\brink_signing.pfx" --skip-pri
```

### 4. Launch & Inspect Packaged App

Packaged WinUI 3 apps require package identity—always launch via the App Execution Alias (`brink.exe`) or `shell:AppsFolder`, **not** by executing `x64\Release\brink\AppX\brink.exe` directly:

```powershell
Start-Process "brink.exe" -ArgumentList '"test_pdfs\stress_500.pdf"'
winapp ui inspect -a brink
winapp ui screenshot -a brink -o screenshot.png
```

---

## Engineering Gotchas & Lessons Learned

Hard-won platform quirks documented here to prevent regressions during future development:

### Build Tools 2026 (`v145`) & Packaging
- **Missing UWP XAML Targets:** Build Tools 2026 omits `Microsoft.Windows.UI.Xaml.Cpp.targets`. `brink.vcxproj` explicitly wires `XamlGeneratedOutputPath=$(GeneratedFilesDir)`, `PopulateWinMDReferencesForXaml`, `RunXamlPass1` (`BeforeTargets="Midl"`), `RunXamlPass2` (`BeforeTargets="ClCompile"`), and `AddXbfToPackagingOutputs`. `XamlMetaDataProvider.g.cpp` is included inside `App.xaml.cpp`; never compile `*.xaml.g.hpp` separately.
- **AppX Registration Path Caching:** `Add-AppxPackage -Register` silently keeps the old install folder if `Version` in `Package.appxmanifest` didn't change. Always run `Get-AppxPackage brink.pdf | Remove-AppxPackage` before switching between `Debug` and `Release`.
- **Direct `.exe` Launch Fails:** Launching `x64\Release\brink\AppX\brink.exe` directly exits with `0xc0000409` because it lacks MSIX package identity for Windows App Runtime. Always launch via the registered `brink.exe` execution alias or Start/Explorer.

### C++/WinRT & WinUI 3 (`WindowsAppSDK 2.7.2`)
- **Global `::Microsoft` Namespace Collision:** `microsoft.ui.xaml.media.dxinterop.h` introduces `::Microsoft`; always qualify `winrt::Microsoft::UI::Xaml`.
- **`Window` Lacks `FindName` (`x:Load` Fails):** `MainWindow` does not inherit `FrameworkElement`, so `x:Load` fails at compile time. Keep `SidebarHost`, `InlineOverlayCanvas`, and `PageOrganizerHost` strictly empty in XAML and instantiate them lazily in C++.
- **`IMap::Remove` Throws on Missing Keys:** `ResourceDictionary::Remove(key)` throws `hresult_out_of_bounds` (`E_BOUNDS`) if the key is absent—always guard with `if (rd.HasKey(k)) rd.Remove(k);`.
- **Theme-Reactive Brushes in C++ Code:** `Application::Current().Resources().Lookup(L"...")` returns the *OS* theme brush and ignores `RootGrid().RequestedTheme(Light/Dark)` overrides! Either `ClearValue(...)` so XAML `{ThemeResource}` re-evaluates live, or instantiate containers via `XamlReader::Load` with `{ThemeResource ...}`.
- **`XamlReader::Load` + `x:Key`:** Never use `x:Key` inside `XamlReader::Load(...)` without declaring `xmlns:x='http://schemas.microsoft.com/winfx/2006/xaml'`—or insert brushes into `.Resources()` directly in C++.
- **XAML `WMC0075`:** `<Setter Property="Resources">` inside a `<Style>` is invalid in WinUI 3; place state brush overrides in the parent `<Grid.Resources>` / `<Border.Resources>` / `<Button.Resources>`.
- **True `GridView` Virtualization:** Appending boxed items (`box_value(uint32_t)`) without an explicit `ItemsPanel` (`<ItemsWrapGrid Orientation="Horizontal" ItemWidth="..." ItemHeight="..." CacheLength="1.0" />`) and `ItemTemplate` (`DataTemplate`) causes `ItemsWrapGrid` to measure the raw boxed number (~16×16px) and eagerly realize all 500 containers! Always pair explicit `ItemsWrapGrid` dimensions with a `DataTemplate` and bind via `args.ItemContainer().ContentTemplateRoot()` in `ContainerContentChanging` (without calling `args.Handled(true)` when binding `Phase == 0`).
- **DispatcherQueue Coroutines:** `DispatcherQueue` has no C++/WinRT `await_resume`; capture `winrt::apartment_context uiThread;` before `co_await winrt::resume_background();` and `co_await uiThread;` to return.
- **Miscellaneous WinUI 3 Quirks:** `ToggleSwitch::Header(...)` requires `box_value(L"...")`; `TabTearOutRequestedEventArgs::Items()` returns `winrt::com_array<IInspectable>` (`size()`/`[]`); UIA `TogglePattern` flips `ToggleButton::IsChecked` without firing `Click` (handle `Checked`/`Unchecked` guarded by `m_syncingControls`); `IDataTransferManagerInterop` is manually declared in `MainWindow.xaml.cpp` and `#pragma comment(lib, "shell32.lib")` is needed for `ShellExecuteW`.

### Input, Gestures & Direct2D
- **Precision Touchpad & `InteractionTracker`:** Never call `TryUpdatePositionWithAdditionalVelocity` during touchpad inertia—it breaks native 2-finger rest-to-stop and causes `RequestIgnored`. Use `VisualInteractionSource::ConfigureDeltaPositionYModifiers` for long-document scroll acceleration.
- **Independent Input (`Pen` Only):** Bind `SwapChainPanel::CreateCoreIndependentInputSource` strictly to `InputPointerSourceDeviceKinds::Pen` so `Touch` stays on `InteractionTracker` for native 120Hz gestures.
- **`GetIntermediatePoints()` & Pointer Capture:** `GetIntermediatePoints()` is **newest-first**—iterate from `Size() - 1` down to `0`. Never call `CapturePointer`/`ReleasePointerCapture` while holding a non-recursive mutex (`ReleasePointerCapture` synchronously fires `PointerCaptureLost`).
- **Direct2D `SetTarget()`:** Must strictly be called outside `BeginDraw()`/`EndDraw()`. For Dark Paper & Multiply highlighters, render to offscreen scratch targets before `gfx.BeginDraw()`, then restore `gfx.TargetBitmap()` and composite (`dxguid.lib` required for `CLSID_D2D1Blend` / `CLSID_D2D1ColorMatrix`).

### MuPDF `1.28.7`
- **`fz_try` / `_setjmp` (`C4611`):** Keep non-trivial C++ objects outside inner `fz_try` blocks so `longjmp` never skips C++ destructors.
- **`/Ink` `/Rect` & `/AP` Preservation:** `pdf_set_annot_rect` rejects `PDF_ANNOT_INK`. Call `pdf_add_annot_ink_list` first, write padded `/Rect` directly via `pdf_dict_put_rect` using `fz_invert_matrix(pageCtm)`, attach custom `/AP /N`, call `pdf_set_annot_resynthesised`, and save with `writeOpts.do_appearance = 0`.
- **Rotated Page Bounds:** `pdf_page_obj_transform(ctx, pageObj, &bounds, &ctm)` requires a non-null `ctm` and returns unrotated `bounds`—always apply `fz_transform_rect(bounds, ctm)` (or inherit `MediaBox`/`CropBox`/`Rotate`/`UserUnit` in `WalkPagesTreeFast`).
- **Non-JS AcroForms & Atomic Save:** Use `pdf_set_annot_field_value(ctx, doc, widget, value, 1 /* ignore_trigger_events */)` + `pdf_update_widget(ctx, widget)` to guarantee zero JS execution. Close `m_doc` before calling `ReplaceFileW`, then reopen and hide in-session `/NM` annotations via `pdf_set_annot_hidden_for_editing` so live strokes remain editable/undoable without double-blending.

---

## Documentation & License

- **[AGENTS.md](AGENTS.md)** — Compact agent quick-reference, feature-to-file routing table, and platform gotchas.
- **[plan.md](plan.md)** — Detailed architecture, pipelines, and Milestone 1–7 implementation logs.
- **[design.md](design.md)** — Complete Fluent 2 two-bar visual & interaction design specification.
- **Third-Party Licenses:** `brink` statically links [MuPDF](https://mupdf.com/) (**AGPLv3**) and [nlohmann/json](https://github.com/nlohmann/json) (**MIT**).
