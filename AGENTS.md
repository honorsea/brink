# brink — Agent Quick-Reference

brink: A blazing-fast, lightweight, native Windows 11 PDF reader & markup app.

## 1. Feature-to-File Routing Table

| Task / Area | Relevant files |
| :--- | :--- |
| **App startup, single-instance, `.pdf` file activation, multi-window exit** | `src/brink/App.xaml.h`, `src/brink/App.xaml.cpp`, `src/brink/Package.appxmanifest` |
| **Window lifecycle, HWND titlebar right-click subclass, frame render, clean shutdown** | `src/brink/MainWindow.xaml.h`, `src/brink/MainWindow.xaml.cpp` |
| **Top-level XAML layout (Bar 1 tabs, Bar 2 Reading/Markup/ReadAloud, hosts)** | `src/brink/MainWindow.xaml`, `src/brink/UI/BrinkStyles.xaml` |
| **Reusable WinUI helpers, concentric Ellipse swatches, wave preview, cursors, bold snippets** | `src/brink/UI/UiHelpers.h`, `src/brink/UI/Localization.h` |
| **Tabs, New Tab recents, tear-out, session switching, unsaved close prompts, worker callbacks** | `src/brink/UI/MainWindow_Tabs.cpp`, `src/brink/DocumentSession.h` |
| **Themes (System/Light/Dark), Language (EN/TR), Dark Paper, centered toolbar, Vertical Tabs merge, Print, Share, Save, Menus** | `src/brink/UI/MainWindow_Chrome.cpp` |
| **Pointer/pen/shape/TextBox drag, Ctrl+A, text selection, Copy link, keyboard shortcuts** | `src/brink/UI/MainWindow_Input.cpp` |
| **Deferred Left Panel (`Tabs`, `Contents`, `Pages`, `Search`, `Notes`) + Thread-2 slide-in** | `src/brink/UI/MainWindow_Sidebar.cpp` |
| **Deferred Organize Pages (incremental grid ops, drag-reorder, rotate, duplicate, merge/extract)** | `src/brink/UI/MainWindow_Organizer.cpp` |
| **Inline overlays: transparent FreeText + mini toolbar, Sticky Note, AcroForm editor, Windows OCR** | `src/brink/UI/MainWindow_Overlays.cpp` |
| **Deferred Split-Screen dual-pane reader (independent worker/renderer/viewport, sync scroll, splitter)** | `src/brink/UI/MainWindow_Split.cpp` |
| **Snipping-Tool Pen/Highlighter flyouts & horizontal Shapes bar (Auto-Shape toggle)** | `src/brink/UI/MainWindow_Flyouts.cpp` |
| **Read Aloud TTS (`SpeechSynthesizer` + `MediaPlayer` + sentence highlights)** | `src/brink/UI/MainWindow_ReadAloud.cpp` |
| **D3D11/D2D 1.3 iGPU device & waitable `SwapChainPanel`** | `src/brink/Graphics/GraphicsDevice.h/.cpp` |
| **Two-pass tiled PDF renderer, seam-free tiles, Fit-to-Page, ink/shapes/Multiply/Dark Paper** | `src/brink/Graphics/TileRenderer.h/.cpp` |
| **Compositor `InteractionTracker` zoom centering, X-rail lock, discrete page scroll/swipe** | `src/brink/Viewport/ViewportController.h/.cpp` |
| **Thread 3 low-latency stylus ink, palm rejection, eraser tail, 450ms hold-to-snap Auto-Shape** | `src/brink/Ink/InkInputController.h/.cpp` |
| **PDF open/render/search/text/outline/AcroForms/display-list LRU/abort** | `src/core/MuPdfEngine.h/.cpp`, `src/core/IDocumentEngine.h` |
| **PDF annotation write (`/Ink`, `/Highlight`, `/FreeText`, `/Text`, Shapes) & atomic Save** | `src/core/MuPdfAnnotations.cpp` |
| **PDF page ops (Reorder, Rotate, Delete, Duplicate, Merge, Extract, InsertBlank)** | `src/core/MuPdfPageOps.cpp` |
| **Per-tab worker thread, priority queue, visible culling, sync page render (Print)** | `src/core/DocumentWorker.h/.cpp` |
| **Thread-safe annotation store, undo/redo, `ClearInk`, `ReplaceStrokeWithShape`, page remap** | `src/core/AnnotationStore.h/.cpp`, `src/core/InkTypes.h`, `src/core/MarkupTypes.h` |
| **Ink geometry, precision splitter, GoodNotes shape recognizer, layout, JSON state** | `src/core/StrokeGeometry.h/.cpp`, `src/core/StrokeSplitter.h/.cpp`, `src/core/ShapeRecognizer.h/.cpp`, `src/core/PageLayout.h/.cpp`, `src/core/AppStateStore.h/.cpp`, `src/core/CoreUtils.h` |
| **Headless regression tests (`--test-all`, `--test-m2`..`--test-m7`) & benchmarks (`--bench-m6`)** | `src/stress_bench/main.cpp` |

## 2. Build, Test, Stage & Launch (Windows PowerShell 5.1 — use `;`, never `&&`)

```powershell
# 1. Build Release|x64
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe | Select-Object -First 1
& $msbuild brink.sln /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal

# 2. Run all core tests & 500-page benchmark
.\x64\Release\stress_bench\stress_bench.exe --test-all
.\x64\Release\stress_bench\stress_bench.exe --bench-m6 test_pdfs\stress_500.pdf

# 3. Stage Self-Contained AppX, re-register package & build signed MSIX
Stop-Process -Name brink -Force -ErrorAction SilentlyContinue
Get-AppxPackage brink.pdf | Remove-AppxPackage -ErrorAction SilentlyContinue
$relAppX = "c:\Users\Onur\Desktop\brink\x64\Release\brink\AppX"
if (Test-Path $relAppX) { Remove-Item $relAppX -Recurse -Force }
New-Item -ItemType Directory -Force -Path "$relAppX\Assets","$relAppX\UI" | Out-Null
Get-ChildItem "x64\Release\brink" -File | Where-Object { $_.Extension -notin '.pdb','.lib','.exp','.ilk','.iobj','.ipdb','.recipe','.log','.txt' } | Copy-Item -Destination $relAppX -Force
Get-ChildItem "x64\Release\brink" -Directory | Where-Object { $_.Name -notin 'AppX' } | ForEach-Object { Copy-Item $_.FullName -Destination $relAppX -Recurse -Force }
Copy-Item "src\brink\Assets\*.png","src\brink\Assets\brink.ico" "$relAppX\Assets\" -Force
foreach ($d in "vcruntime140.dll","vcruntime140_1.dll","msvcp140.dll","msvcp140_1.dll","msvcp140_2.dll","concrt140.dll") { Copy-Item (Join-Path $env:SystemRoot "System32\$d") $relAppX -Force }
Add-AppxPackage -Register "$relAppX\AppxManifest.xml"
winapp package "$relAppX" --output "c:\Users\Onur\Desktop\brink\Release\v0.1.9.4\brink_0.1.9.4_x64.msix" --cert "c:\Users\Onur\Desktop\brink\Release\v0.1.9\private\brink_signing.pfx" --skip-pri

# 4. Launch packaged app & inspect (NEVER run AppX\brink.exe directly!)
Start-Process "brink.exe" -ArgumentList '"test_pdfs\stress_500.pdf"'
winapp ui inspect -a brink
winapp ui screenshot -a brink -o check.png
```

## 3. Critical Platform Gotchas (Do Not Rediscover)

- **Always unregister before re-registering:** `Add-AppxPackage -Register` caches the old install path if `Version` is unchanged; always run `Get-AppxPackage brink.pdf | Remove-AppxPackage` first.
- **Stage `UI\BrinkStyles.xbf` + `Assets\*.png` + `Assets\brink.ico`:** Missing `UI\BrinkStyles.xbf` crashes `App::InitializeComponent` on startup.
- **Packaged launch only:** Running `AppX\brink.exe` directly fails with `0xc0000409`. Always launch via the `brink.exe` execution alias.
- **WinUI 3 XAML quirks:**
  - Qualify `winrt::Microsoft::UI::Xaml` (global `::Microsoft` collision from `dxinterop.h`).
  - `Window` has no `FindName`, so `x:Load` fails; instantiate `SidebarHost`, `InlineOverlayCanvas`, `PageOrganizerHost` lazily in C++.
  - Never put `<Setter Property="Resources">` inside `<Style>` (`WMC0075`); put overrides in parent `.Resources`.
  - Guard `ResourceDictionary::Remove(k)` with `if (rd.HasKey(k))` (throws `E_BOUNDS` otherwise).
  - Do not copy brushes from `Application::Current().Resources().Lookup(...)` for theme-sensitive UI; use `ClearValue(...)` or `XamlReader::Load` with `{ThemeResource ...}`.
  - `ToggleButton` toggled via UIA fires `Checked`/`Unchecked`, not `Click`; guard handlers with `m_syncingControls`.
  - **Native Cursors:** Never rely on top-level `WM_SETCURSOR` (the WinUI 3 XAML island child HWND intercepts it); use `IUIElementProtected::ProtectedCursor` (`SetElementCursor`) and initialize `RootGrid`/`DocumentCanvas` to `Arrow` on startup.
  - **Zero-Flash Left Panel:** `CanvasWellGrid` spans `Grid.Column="0" Grid.ColumnSpan="2"` beneath `SidebarHost`; toggling/resizing the sidebar updates `ViewportController::SetLeftInset(...)` instead of resizing `SwapChainPanel`.
  - **Single-Instance Activation:** Extract `IStorageFile` paths synchronously inside `AppInstance::Activated` before returning to `RedirectActivationToAsync`, and call `AllowSetForegroundWindow(mainInst.ProcessId())` in the secondary process.
- **Direct2D & Input:**
  - Call `SetTarget()` strictly outside `BeginDraw()`/`EndDraw()`.
  - Render PDF tiles with `D2D1_ANTIALIAS_MODE_ALIASED` + snapped physical pixel edges + clamped `sourceRect` to avoid sub-pixel tile seams.
  - `GetIntermediatePoints()` is newest-first; iterate `Size() - 1` down to `0`.
  - Bind `CreateCoreIndependentInputSource` strictly to `Pen` (keep `Touch` on `InteractionTracker`); never call `TryUpdatePositionWithAdditionalVelocity` during touchpad inertia.
- **MuPDF `1.28.7`:**
  - Keep non-trivial C++ objects outside `fz_try` (`C4611` / `longjmp`).
  - Use `pdf_set_annot_field_value(..., 1)` to guarantee zero AcroForm JS execution.
  - Always close `m_doc` before `ReplaceFileW`, then reopen and hide in-session `/NM` annots via `pdf_set_annot_hidden_for_editing`.
- **Zero-Idle-CPU & Clean Exit:**
  - Never add continuous timers or render loops; use one-shot `DispatcherQueueTimer` only while actively needed (e.g. 450ms Auto-Shape hold).
  - On `Window::Closed`, shut down `MediaPlayer`, `SpeechSynthesizer`, `InkInputController`, `ViewportController`, every `DocumentWorker`, `TileRenderer`, `GraphicsDevice`, and call `App::UnregisterWindow` (`Application::Current().Exit()` on last window).
