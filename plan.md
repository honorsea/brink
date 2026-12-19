# brink Implementation Plan: Native Windows 11 PDF & Markup App (v1)

## 1. Core Objective & Design Principles
The main objective is to build "brink": blazing-fast, lightweight, and fluent native Windows 11 pdf & markup app. Capture the speed, cohesion, and effortless pen/touch fluidity of legacy Microsoft Edge on modern Windows 11—built as a single unified native app with zero browser/webview bloat and minimal resource, CPU, and battery draw.

* **One unified compositor:** Pure single-window WinUI 3 shell (no XAML Islands, no multi-HWND seams) paired with one hardware-accelerated `SwapChainPanel` document canvas.
* **Event-driven, 0% idle power:** No continuous 60/120 FPS game loop. When you stop scrolling or writing, CPU and GPU usage drop to zero.
* **Spend RAM smartly to save CPU/battery:** Cache parsed PDF display lists and rendered GPU tiles generously so zooming and scrolling rarely re-parse pages, and explicitly prefer the low-power integrated GPU (iGPU) on hybrid-graphics laptops.
* **Single PDF engine behind an adapter:** Use **MuPDF** alone behind an `IDocumentEngine` boundary—eliminating multi-engine glue today while keeping v2+ support for EPUB, CBZ, and XPS trivial.
* **Lazy UI:** Keep the XAML visual tree tiny and defer every sidebar panel, flyout, and modal with `x:Load` so cold startup stays instant.

---

## 2. Final Technology Stack

| Layer | Choice | Why This Pick |
| --- | --- | --- |
| **Language** | **C++20 (C++/WinRT)** | Single native binary with zero .NET runtime/GC pauses and zero P/Invoke marshaling between WinUI 3, Direct2D, `InteractionTracker`, and MuPDF's C API. |
| **UI Shell & Chrome** | **WinUI 3** (Windows App SDK, single window) | Genuine Fluent 2 controls, Mica Alt titlebar backdrop, native spring animations, `TabView` with tear-out windows, and built-in IME/accessibility—avoiding File Explorer's XAML Islands lag. |
| **Viewport & Rendering** | **Direct3D 11 + Direct2D 1.3** on `SwapChainPanel` | GPU-composited tiled rendering, waitable DXGI flip-model swap chain (`SetMaximumFrameLatency(1)`), and explicit `DXGI_GPU_PREFERENCE_MINIMUM_POWER` adapter selection. |
| **Scroll & Pinch Gestures** | **`InteractionTracker` + `VisualInteractionSource`** | Compositor-thread inertial scrolling and continuous focal-point pinch-to-zoom for both touchscreens and Windows Precision Touchpads. |
| **Low-Latency Pen & Ink** | **`CreateCoreIndependentInputSource`** + **`ID2D1Ink`** | Dedicated off-UI-thread stylus input draining `GetIntermediatePoints()`, rendered with hardware-accelerated Direct2D `ID2D1Ink` and `D2D1_BLEND_MODE_MULTIPLY` highlighters. |
| **PDF Engine** | **MuPDF** (C library, AGPLv3) | One compact, fast engine covering rendering (`fz_display_list`), text extraction, search, outlines, annotations, page manipulation, incremental saves, and lightweight AcroForms. |
| **Local State** | **Lightweight JSON** (`%LOCALAPPDATA%`) | Stores window geometry, last page/zoom per file, recent files, and favorite pen/highlighter presets with zero database overhead. |
| **Build & Packaging** | Build Tools for Visual Studio 2026 (MSBuild .vcxproj) + WinApp CLI + vcpkg (manifest mode) | Fast local C++20 builds with static MuPDF linking and clean WinUI 3 XAML/MIDL generation. |

---

## 3. v1 Feature Scope

### Included in v1

* **Tabs & Windowing:** Edge-style titlebar `TabView` with tab tearing to new windows and middle-click close.
* **Reading Layouts:** Continuous vertical scroll, single-page fit, full-screen presentation mode, and two-page book spread (plus fit-to-width / fit-to-page).
* **Navigation & Sidebar (all 4, lazy-loaded):** Table of Contents (Outline), Page Thumbnails, Full-Text Search (with match highlights), and Annotations list.
* **Gestures & Input:** Continuous mobile-like focal-point pinch-to-zoom (touchscreen & Precision Touchpad), smooth mouse-wheel spring scrolling, instant inertia cancellation on touch/pen down, and automatic palm rejection (**pen always inks, fingers always pan/zoom/select text**, plus an optional toggle to draw with touch/mouse).
* **Markup Toolset:**
* **Pen:** Pressure-sensitive (with an option to turn pressure-sensitivity off) vector ink (color + thickness presets).
* **Highlighter (Dual Mode):** Smart text-snapping word/line highlights (`/Highlight`) *and* freehand translucent multiply-blended strokes.
* **Eraser (Dual Mode):** Whole-stroke eraser (tap/swipe to delete entire stroke) *and* precision segment eraser (splits vector polylines cleanly into sub-strokes—never paints opaque white masks).
* **Text Box (`/FreeText`):** Click anywhere to place/edit a text box.
* **Sticky Note (`/Text`):** Compact pin icon with expandable popup comment.
* **Page Management (Page Organizer view):** Drag-and-drop reorder, rotate, delete pages, merge another PDF into the current document, and split/extract selected pages into a new PDF.
* **AcroForms (Lightweight, No JS/XFA):** Fill standard text fields, checkboxes, radio buttons, and dropdowns when cleanly supported by MuPDF widgets.
* **Saving:** Classic manual `Ctrl+S` with an unsaved-changes dot on the tab, digital signature (`/Sig`) warning before modifying signed files, and crash-safe atomic incremental saves.

### Explicitly Deferred to v2+

* Trusted Microsoft Store / Azure Trusted Signing distribution, auto-updates, and `ARM64` `.msixbundle` target.
* EPUB, CBZ, and XPS reading (enabled later through the `IDocumentEngine` adapter).
* Digital signature verification & visual signature stamps, true content-destroying redaction, image insertion, cross-page text selection, PDF size optimization, and page image export (PNG/JPEG).
* Auto-save / background recovery drafts and optional session restore on startup.
* User-created bookmarks, customizable sepia/warm paper tints, and additional UI localizations beyond English & Turkish.

---

## 4. Core Runtime Pipelines

### A. Two-Pass Progressive Rendering & Continuous Pinch-to-Zoom

1. **Instant Open:** Show the Mica Alt window immediately, open the PDF asynchronously, and prioritize rendering **Page 1** before loading bookmarks or thumbnails. Normalize non-zero PDF `CropBox`/`MediaBox` origins `(x0, y0)` to `(0, 0)` when recording each page's `fz_display_list`.
2. **Pass 1 (Zero White Flash):** Maintain lightweight **384px** low-res full-page previews in a **dedicated 32 MB GPU cache** (separate from Pass 2 so previews can never starve crisp tiles).
3. **Pass 2 (Crisp Tiles & Zero-Blur Adjacent Prefetch):** Subdivide visible pages into **512×512 GPU tiles** in a **dedicated 128 MB GPU cache** rasterized from cached MuPDF `fz_display_list` objects on a dedicated worker thread. Prefetch `±1` adjacent page's crisp tiles at lower priority during calm reading so consecutive pages glide in already razor-sharp; snap settled tile coordinates to physical pixel boundaries and use hardware bilinear (`LINEAR`) during 120Hz gestures.
4. **Gesture Isolation & Compositor-Native Physics:**
   * Bind `InteractionTracker`'s `MinPosition` and `MaxPosition` directly to `tracker.Scale` via compositor-thread `ExpressionAnimation`s (encoding horizontal centering inside `MinPosition.x`/`MaxPosition.x` rather than a separate renderer offset) so pinch-to-zoom focal point $F$ stays 100% locked at 120Hz: $$P' = \frac{s'}{s}(P + F) - F$$
   * Keep `InteractionTracker` inside native touch/touchpad inertia (never calling `TryUpdatePositionWithAdditionalVelocity` during touchpad inertia, which breaks Precision Touchpad 2-finger rest-to-stop). Apply long-document (`> 20` screens) scroll acceleration seamlessly on the compositor thread via `VisualInteractionSource::ConfigureDeltaPositionYModifiers` driven by a smooth ease-out `ScalarKeyFrameAnimation` curve.
   * Defer Pass 2 crisp tiles only during active zoom changes (until settled or scale diverges > ±20%) or high-speed flings; during calm page-to-page reading at the same scale, schedule crisp tiles immediately.

### B. Low-Latency Pen & Dual-Mode Markup Pipeline

1. **Off-UI-Thread Wet Ink:** `SwapChainPanel::CreateCoreIndependentInputSource` receives pen events on a dedicated background thread, drains coalesced points via `GetIntermediatePoints()` (full 120–240Hz polling + pressure), and streams segments directly into an active Direct2D `ID2D1Ink` object on the waitable swap chain.
2. **Palm Rejection:** `PointerDeviceType::Pen` bypasses `InteractionTracker` and writes immediately; `Touch` events route to `InteractionTracker` (pan/zoom) or text selection. Touching down cancels active scroll/zoom inertia immediately.
3. **Dry Ink Layer:** On pen-up, the stroke normalizes into resolution-independent **72-DPI PDF page coordinates**, pushes onto `UndoStack`, and moves into the page's transparent dry ink overlay—never triggering a PDF page re-rasterization.
4. **Highlighter & Eraser Details:**
* *Text-snapping highlighter* queries MuPDF `fz_stext_page` character bounding boxes under the drag span and emits crisp `QuadPoints` rectangles.
* *Freehand highlighter* renders with `D2D1_BLEND_MODE_MULTIPLY` so black text underneath remains crisp.
* *Whole-stroke vs. precision eraser* uses fast per-page axis-aligned bounding-box rejection followed by polyline distance checks; precision mode splits intersected polylines cleanly into new independent vector strokes.



### C. Threading & Memory Discipline

* **Thread 1 (UI Thread):** WinUI 3 shell, tab/sidebar events, form/text-box overlays, command dispatch. Zero disk I/O or rasterization.
* **Thread 2 (Compositor Thread — OS-managed):** `InteractionTracker` physics and WinUI Mica/Fluent transitions.
* **Thread 3 (Independent Input / Ink Thread):** High-priority stylus polling and wet-ink presentation onto the swap chain.
* **Thread 4 (Per-Document MuPDF Worker):** Owns the primary `fz_document` handle (single-threaded safe) with a strict priority queue: **visible tiles → text/form hit-test → 1–2 prefetch pages → thumbnails & search**.
* **Memory Budgets & Spatial Window Pruning (Zero Timers, 0% Idle CPU):**
  * **Separate GPU budgets:** Cap Pass-1 low-res previews at **32 MB** and Pass-2 crisp 512×512 tiles at **128 MB**, with event-driven **spatial distance-window pruning** on settle (retaining `±12` crisp pages and `±24` preview pages around the active viewport so distant random checkpoint pages are freed immediately without background timer wakeups). Drop GPU tiles on window minimize (`VisibilityChanged`) and background tab switch; track `GraphicsDevice::DeviceGeneration()` to recover cleanly from `D2DERR_RECREATE_TARGET` / `DXGI_ERROR_DEVICE_REMOVED`.
  * **MuPDF RAM budgets:** Cap `fz_display_list` LRU cache at **96 MB** (~360 parsed pages) and MuPDF's internal resource store at **32 MB**.
  * **Worker backlog culling:** Share the active visible page range atomically with `DocumentWorker` so stale off-screen jobs queued during high-speed flings are discarded in $O(1)$.
  * **Minimal UI-thread overhead:** Deduplicate XAML `StatusText` updates so scrolling at 120Hz never triggers redundant XAML text layout passes.

### D. Cross-Viewer Compatible Saving (`Ctrl+S`)

* **Variable-Width Ink Fidelity:** Because standard PDF `/Ink` annotations only support constant stroke width, serialize the stroke centerline to `/InkList` for spec fallback and bake the **filled variable-width vector outline** into the annotation's `/AP` appearance stream (with `/Multiply` graphics state for freehand highlighters) so Acrobat, Edge, and mobile viewers render your markup identically.
* **Signature Safety:** Inspect for `/Sig` fields before saving; if present, prompt the user before modifying or offer **Save a Copy**.
* **Atomic Write:** Write changes incrementally via MuPDF to a sibling temporary file (`file.pdf.tmp`), flush, and atomically swap over the original using Win32 `ReplaceFileW` so crashes can never corrupt a document.

---

## 6. Performance & Power Targets

Validate these early—not at the end of the project:

* **Idle CPU / GPU:** Strictly **0%** when viewing a static page (verified in Task Manager / GPU Engine column showing integrated GPU only).
* **Cold Startup:** Window visible in under 250 ms; Page 1 readable immediately after.
* **Interactive Stress Benchmarks:**
* Opening and rapidly scrolling a 500-page textbook with zero white flashes.
* Continuous pinch-to-zoom on both touchscreen and Precision Touchpad *while* background tiles are still rendering.
* Writing continuously with the stylus immediately after a zoom settles (verify real pen-to-photon latency via 240fps slow-motion phone recording).
* Saving ink + highlights + text boxes + reordered pages and verifying visual fidelity in Edge, Adobe Acrobat, and a mobile PDF viewer.

* **Bad-PDF Resilience:** Run `stress_bench.exe` over a folder of messy real-world PDFs (scanned textbooks, rotated pages, broken fonts, forms) to catch crashes and memory leaks headlessly.

---

## 7. Phased Implementation Roadmap

### Milestone 1 — The Fast Canvas (Completed ✅)
* Scaffolded the C++20 C++/WinRT WinUI 3 MSBuild solution (`brink.sln`, `src/brink/brink.vcxproj`, `src/stress_bench/stress_bench.vcxproj`, `Package.appxmanifest`, `NuGet.Config`, and `vcpkg.json` manifest for static `libmupdf` `1.28.7` + `nlohmann-json` `3.12.0` under `x64-windows-static-md`).
* Built the single-window Mica Alt shell with `SwapChainPanel`, `GraphicsDevice` (iGPU preference `DXGI_GPU_PREFERENCE_MINIMUM_POWER`, Direct2D 1.3, waitable flip-model swap chain, device-loss recovery), `IDocumentEngine` / `MuPdfEngine` / `DocumentWorker`, two-pass progressive `TileRenderer` (split 32 MB / 128 MB budgets, `±1` adjacent crisp prefetch, spatial-window pruning), and compositor-native `ViewportController` (`ExpressionAnimation`-bound focal-point zoom, smooth `ConfigureDeltaPositionYModifiers` acceleration curve, native elastic overscroll bounce, instant 2-finger touchpad & touch stop).
* Verified with `stress_bench.exe` (`7.07 ms` open, `4.96 ms` Page 1 low-res, `1.39 ms` warm 512×512 tile on 500-page PDF) and `brink.exe` (`Release|x64`, strictly `0%` idle CPU/GPU).

#### Milestone 1 Engineering Findings & Build Notes
* **VS Build Tools 2026 (v145) XAML Compilation:** Build Tools 2026 omits UWP's `Microsoft.Windows.UI.Xaml.Cpp.targets`. `brink.vcxproj` explicitly wires `XamlGeneratedOutputPath=$(GeneratedFilesDir)`, `PopulateWinMDReferencesForXaml`, `RunXamlPass1` (`BeforeTargets="Midl"`), `RunXamlPass2` (`BeforeTargets="ClCompile"`, compiling `XamlTypeInfo.g.cpp` & `XamlTypeInfo.Impl.g.cpp`; `XamlMetaDataProvider.g.cpp` is included in `App.xaml.cpp`; never compile `*.xaml.g.hpp` separately), and `AddXbfToPackagingOutputs`.
* **Packaged App Registration Gotcha:** `Add-AppxPackage -Register` silently retains the previous install path if `Version` in `Package.appxmanifest` is unchanged. Always run `Get-AppxPackage brink.pdf | Remove-AppxPackage` before registering a different configuration (`Debug` vs `Release`) under `x64\<Config>\brink\AppX`, then launch via the App Execution Alias (`brink.exe`) and inspect/screenshot via `winapp ui`.
* **C++/WinRT Namespace Collision:** `microsoft.ui.xaml.media.dxinterop.h` introduces a global `::Microsoft` namespace; always qualify `winrt::Microsoft::UI::Xaml`.
* **Precision Touchpad & `InteractionTracker`:** Calling `TryUpdatePositionWithAdditionalVelocity` during touchpad inertia breaks native 2-finger rest-to-stop and triggers `RequestIgnored` on rapid consecutive flicks. Driving velocity scaling via `VisualInteractionSource::ConfigureDeltaPositionYModifiers` keeps 100% native inertia and instant 2-finger braking intact.

### Milestone 2 — Zero-Lag Pen & Round-Trip PDF Saving (Completed ✅)
* Wired off-UI-thread stylus input (`InkInputController` via `DispatcherQueueController::CreateOnDedicatedThread()` + `SwapChainPanel::CreateCoreIndependentInputSource(InputPointerSourceDeviceKinds::Pen)`), draining `GetIntermediatePoints()` (chronological reverse iteration) into Direct2D `ID2D1Ink` with hardware eraser-tail support, automatic palm rejection, and optional `Pressure` / `Touch Draw` toggles.
* Coordinated UI tile rendering and Thread 3 wet-ink presentation via `GraphicsDevice::ScopedRenderLock` (`std::recursive_mutex` + `ID2D1Multithread`), cached 72-DPI dry `ID2D1Ink` overlays in `TileRenderer` (zero PDF re-rasterization or zoom rebuild), and true `CLSID_D2D1Blend` (`D2D1_BLEND_MODE_MULTIPLY`) freehand highlighters (lazily allocated only when visible pages have highlighters; zero overhead otherwise).
* Implemented `InkTypes`, `StrokeGeometry` (exact CCW variable-width round-nib PDF outline union matching `ID2D1Ink`), `StrokeSplitter` (AABB-rejected swept-capsule whole-stroke hit test + convex-interval precision polyline splitter), and `AnnotationStore` (gesture-batched `Undo`/`Redo`, dirty-state tracking, multi-save delta payloads).
* Implemented MuPDF `/Ink` + `/InkList` + custom filled variable-width `/AP /N` Form XObject serialization (`/BM /Multiply` for highlighters, `/BM /Normal` for pens) aligned via `fz_invert_matrix(pageCtm)` across standard, non-zero `CropBox`, and rotated pages, plus `/Sig` digital signature detection + `ContentDialog` (**Save a Copy** via `FileSavePicker`), and crash-safe atomic incremental saving (`file.pdf.tmp` → `FlushFileBuffers` → handle release → `ReplaceFileW` → clean reopen with live `/NM` suppression to avoid double-rendering).
* Verified with `stress_bench.exe --test-m2` (all unit & round-trip pixel assertions passing, including non-zero `CropBox [72 72 540 720]` and `/Rotate 90`), `brink.exe` (`Release|x64`, strictly `0.000%` idle CPU before and after drawing/highlighting/saving), real 2-in-1 stylus latency testing, and cross-viewer verification in Microsoft Edge, Adobe Acrobat, and Safari mobile.

#### Milestone 2 Engineering Findings & Gotchas
* **WinUI 3 Independent Input API:** On WinUI 3 (`WindowsAppSDK`), `SwapChainPanel::CreateCoreIndependentInputSource` takes `winrt::Microsoft::UI::Input::InputPointerSourceDeviceKinds` and returns `InputPointerSource` (bound to the dedicated thread's `DispatcherQueue`). Pass **only** `Pen` so `Touch` remains on `InteractionTracker` (`VisualInteractionSource`) for native 120Hz gestures and Precision Touchpad braking.
* **WinUI `GetIntermediatePoints()` Ordering & Re-entrancy:** `GetIntermediatePoints()` returns points in **reverse** chronological order (newest first)—always iterate from `Size() - 1` down to `0`. Also, `UIElement::ReleasePointerCapture` synchronously fires `PointerCaptureLost` on the same thread; never call `CapturePointer`/`ReleasePointerCapture` while holding a non-recursive gesture mutex.
* **Direct2D `SetTarget` & `D2D1_BLEND_MODE_MULTIPLY`:** `SetTarget()` must be called strictly outside `BeginDraw()`/`EndDraw()`. For Multiply highlighters, run Pass A (pages → `m_hlPageScratch`) and Pass B (highlighters → `m_hlInkScratch`) before `gfx.BeginDraw()`, then restore `gfx.TargetBitmap()` and draw `CLSID_D2D1Blend` (`dxguid.lib` required).
* **MuPDF `/Ink` `/Rect` & `/AP` Preservation:** `pdf_set_annot_rect` rejects `PDF_ANNOT_INK` in MuPDF 1.28.7 (`fz_throw`). Call `pdf_add_annot_ink_list` first, write padded `/Rect` directly via `pdf_dict_put_rect` using `fz_invert_matrix(pageCtm)` (`pdf_page_transform` maps PDF → fitz), attach custom `/AP /N`, call `pdf_set_annot_resynthesised`, and save with `writeOpts.do_appearance = 0`. Always keep non-trivial C++ objects outside inner `fz_try` blocks so `setjmp`/`longjmp` never corrupts C++ unwind frames.
* **Windows Atomic In-Place Save:** MuPDF holds an open handle to the loaded PDF; close `m_doc` before calling `ReplaceFileW(target, tmp, ...)`, then reopen cleanly (~7–13 ms on a 500-page PDF) and suppress in-session live `/NM` annotations via `pdf_set_annot_hidden_for_editing` so saved strokes remain editable/undoable without double-blending.

### Milestone 3 — Complete Reader UX & Remaining Markup (Completed ✅)
* Replaced the single-document header with an Edge-style Mica Alt titlebar `TabView` (`CanTearOutTabs`, `TabTearOutWindowRequested` / `TabTearOutRequested` / `TabDroppedOutside`, middle-click close, `Ctrl+T`/`Ctrl+W`/`Ctrl+Tab`, per-tab unsaved-changes dot, dirty-tab close `ContentDialog`), backed by per-tab `DocumentSession` isolation (background tabs drop GPU tiles to keep VRAM lean).
* Added `PageLayoutCalculator` (shared pure-C++ layout math) and **Continuous Vertical Scroll**, **Single-Page Fit**, **Two-Page Book Spread** (with optional cover-page offset), **Fit-to-Width** / **Fit-to-Page**, and **Full-Screen Presentation Mode** (`F11` / `Esc`), synchronizing `TileRenderer`, `HitTestPage`, and `ViewportController` across all modes.
* Extended `IDocumentEngine` / `MuPdfEngine` / `DocumentWorker` with lazy on-demand `fz_stext_page` extraction (16-page LRU), incremental cancellable `SearchChunk` full-text search, async `fz_load_outline` TOC loading, and dedicated `RenderPriority::Thumbnail` jobs (exempt from viewport culling).
* Added mouse **Text Selection & Clipboard Copy** (`Ctrl+C`, double-click word, triple-click line, `H` to highlight selection), dual-mode **Highlighter** (`SmartText` `/Highlight` with `/QuadPoints` + `/BM /Multiply` `/AP /N` vs `Freehand` Multiply `/Ink`), **`/FreeText`** text boxes (inline floating `TextBox` → DirectWrite overlay + Helvetica `/AP /N`), and **`/Text`** sticky note pins with expandable popup editor — all integrated with `AnnotationStore`, `Undo`/`Redo`, whole-stroke erasing, and atomic incremental PDF saving.
* Added strictly deferred lazy sidebar (`SidebarHost` empty until `Ctrl+B` / `Ctrl+F` / toggle, verified **0 sidebar elements** in live UI tree prior to opening) with all 4 panels: **Outline (TOC)**, virtualized **Page Thumbnails**, **Full-Text Search** (with live match highlights on canvas), and **Annotations List** (jump & delete), plus atomic JSON persistence (`AppStateStore` via `nlohmann-json` at `%LOCALAPPDATA%\brink\state.json`).
* Verified with `stress_bench.exe --test-m2` + `--test-m3` (all passing), `Release|x64` build, live `winapp ui` inspection/screenshots, and strictly **`0.000%` idle CPU** before and after opening the sidebar, rendering thumbnails, and searching a 500-page PDF.

#### Milestone 3 Engineering Findings & Gotchas
* **WinUI 3 `Window` + `x:Load` Limitation:** In Windows App SDK 2.7.2, `Window` does not derive from `FrameworkElement` and exposes no `FindName` method; both `RootGrid().FindName` and `{x:Bind}` `x:Load` fail inside a `Window` (`'FindName' is not a member of winrt::brink::MainWindow`). Materializing the sidebar and inline editors on demand inside empty `SidebarHost` / `InlineOverlayCanvas` containers guarantees strictly 0 elements before first open with faster cold startup and zero XAML overhead.
* **WinUI 3 `TabView` `TabTearOutRequestedEventArgs::Items()` & `ToggleButton` UIA:** In C++/WinRT, `Items()` returns `winrt::com_array<IInspectable>` (`size()` / `[]`, not `Size()` / `GetAt()`). Also, UI Automation `TogglePattern` flips `ToggleButton::IsChecked` without firing `Click`; handle `Checked`/`Unchecked` (guarded by `m_syncingControls`) for full accessibility + mouse parity.

### Milestone 4 — Page Organizer, Lightweight AcroForms & Packaging (Completed ✅)
* Added structural PDF page operations to `IDocumentEngine` / `MuPdfEngine` / `DocumentWorker` (`ReorderPages` via kept page object delete/reinsert, `RotatePages` with inheritable `/Rotate` normalization, `DeletePages`, `MergePdf` via `pdf_graft_mapped_page`, and non-mutating standalone `ExtractPages`), synchronized with `AnnotationStore::RemapPages` and `AnnotationStore::RotatePageAnnotations` so live ink/highlights/text boxes/notes move and rotate cleanly with pages. Forces clean garbage-collected full rewrite (`do_incremental = 0`, `do_garbage = 1`) after structural edits; keeps fast incremental saves for markup/form-only updates.
* Built strictly deferred lazy-loaded `PageOrganizer` view inside empty `PageOrganizerHost` (verified **49 total UIA tree lines / 0 organizer elements** both before opening and immediately after closing, virtualized drag-and-drop `GridView` with `← Left`/`Right →`, `Rotate CCW`/`Rotate CW`, `Delete`, `Merge PDF…`, `Extract…`, `Select All`, `Done`, `[Signed]` warning badge, and strictly **`0.000%` idle CPU** with a 500-page PDF open).
* Added lazy on-demand lightweight AcroForm inspection & editing (no JS/XFA: `ignore_trigger_events = 1` in `pdf_set_annot_field_value`) for `Text` (including multiline & password), `Checkbox`, `RadioButton`, and `ComboBox`/`ListBox` widgets. Subtle Direct2D field tint hints appear immediately on open with **zero XAML controls materialized until clicked**; inline `TextBox`/`PasswordBox`/`ComboBox` overlays commit cleanly to MuPDF, invalidate only affected page display lists/GPU tiles, and persist via atomic `Ctrl+S` save (`do_appearance = 0`).
* Verified with `stress_bench.exe --test-m2`, `--test-m3`, and `--test-m4` (all PASS), mixed edge-case folder benchmark (zero crashes/leaks), `stress_500.pdf` (`7.61 ms` open, `4.47 ms` Page 1 low-res, `1.98 ms` cold tile, `1.31 ms` warm tile, `15.0 MB` DL cache, `17.5 MB` RSS), live `winapp ui` screenshots & tree audits, strictly **`0.000%` idle CPU**, and clean **`28.69 MB` MSIX package** output (`winapp package`).

#### Milestone 4 Engineering Findings & Gotchas
* **MuPDF 1.28.7 Form & Page APIs:** `pdf_text_widget_set_text` is replaced by `pdf_set_annot_field_value(ctx, doc, widget, value, 1 /* ignore_trigger_events */)` (ensuring strictly zero JS execution) followed by `pdf_update_widget(ctx, widget)` to regenerate `/AP`. Use `pdf_dict_get_inheritable_int(ctx, pageObj, PDF_NAME(Rotate))` so inherited `/Rotate` values are preserved, and `pdf_new_graft_map` + `pdf_graft_mapped_page` for fast deduplicated multi-page merge/extract.
* **Save a Copy with Structural/Form Edits:** Avoid reloading the unmodified original file when saving a copy of a document with live structural or form edits; instead remove only the temporary copy-only `/NM` annotations added for the snapshot so in-memory page/form edits remain intact.
* **Immediate AcroForm Hint Discovery:** Calling `EnsureFormFieldsForVisiblePages()` inside `SwitchToSession` (and after `PageOp` completion) in addition to `ViewportController`'s `settled` callback ensures fillable-field tints appear immediately on initial document open without waiting for the first scroll gesture.

### Milestone 5 — Fluent 2 Two-Bar Design Specification (`design.md`) (Completed ✅)
* **Strict Two-Bar Chrome:** Redesigned `MainWindow.xaml` to remove the top-left app icon/text, switch `TabView` to uniform `TabWidthMode="Equal"` with native concave corner fillets, and swap Bar 2 cleanly across **Reading Mode** (locked left group: Panel, Search, Page Jump `input of N`; center Zoom `−`/`100% ▾`/`+`, Layout, Rotate CW, Read Aloud, Draw; right Organize, Share, `···` Options), **Markup Mode** (unified **Plum `#5B3566`** tint spanning active tab + concave fillets + Bar 2, dynamic tapered Pen nib & slanted Highlighter chisel icons, Eraser mode menu, overlapping Shapes tool, Text Box, Undo/Redo, `Draw with finger`, white **Done** pill), and **Read Aloud Mode** (unified **Slate-Teal `#26595E`** tint spanning active tab + concave fillets + Bar 2, Prev/Play-Pause/Next, Status, Voice Options flyout, white **Close** pill).
* **Theme & GPU Dark Paper:** Added `System` / `Light` / `Dark` theme switching plus an independent **Dark paper in dark mode** toggle implemented purely as a lazy Direct2D `CLSID_D2D1ColorMatrix` GPU effect (`#1C1D21` warm charcoal background, soft white text, zero PDF mutation, composable with `D2D1_BLEND_MODE_MULTIPLY` highlighters).
* **Markup Tools & Transparent FreeText:** Added vector **Shapes** (`Rectangle`, `RoundedRect`, `Ellipse`, `Line`, `Arrow`) with live drag preview, whole-stroke erasing, `Undo`/`Redo`, `RemapPages`/`RotatePageAnnotations`, and spec-compliant `/Square`/`/Circle`/`/Line` + `/AP /N` PDF serialization. Upgraded `/FreeText` to transparent & borderless at rest with dashed editing border, draggable top-left Move handle, and anchored micro format strip (3 colors, `A-`/`A+`, **B**, *I*, Delete) plus Helvetica Bold/Italic/BoldOblique `/AP /N` output. Built dynamic Pen & Highlighter flyouts with symmetrical `4×5` swatch grids, concentric active rings, light paper backing for the live vector wave preview, size slider, and `Pressure sensitivity` / Highlighter mode toggles.
* **Read Aloud, Left Panel & Vertical Tabs:** Added OS-native WinRT `SpeechSynthesizer` + `MediaPlayer` Read Aloud with sentence-by-sentence slate-teal canvas highlighting, Voice & Speed options, and 0% CPU when idle/closed. Upgraded the deferred Left Panel with optional **Vertical Tabs** (Arc-style cards, plum/teal active tint matching mode, dashed `+ New tab` button), **Match Case (`Aa`)** + Clear (`×`) in Search, and color-coded left accent bars in Notes.
* **Ultra-Minimal New Tab Page, Organize Pages & Context Menus:** Stripped all branding/hero copy from the New Tab Page (clean drop-zone + `Open PDF` button + responsive `Recent` cards with page count, file size, and relative timestamp). Upgraded `PageOrganizer` with `+ Blank page` and per-card Rotate 90° / Duplicate / Delete buttons. Added Fluent 2 right-click context menus for Title Bar (`New tab`, `Reopen closed tab`, `Turn on/off vertical tabs`, `Close tab`), Left Panel, PDF Canvas, and Text Selection (`Copy`, `Highlight selection`, `Search in document`, `Read aloud from here`), plus native Windows 11 **Share** (`IDataTransferManagerInterop`), **Print** (`Ctrl+P` / `ShellExecuteW`), and async **Document properties** dialog.
* **Verified `Release|x64`:** All headless tests pass (`--test-m2`, `--test-m3`, `--test-m4`, `--test-m5`). Cold startup live UI tree is down to **41 lines** (`165.6 MB` WS on 500p PDF), strictly **`0.000%` idle CPU** in Reading, Markup, Read Aloud, and Dark Paper modes, visually inspected via `winapp ui` screenshots, and packaged cleanly to `x64\Release\brink_0.1.0.0_x64.msix` (**28.79 MB**).

### Milestone 6: Edge-Case QA, Performance Profiling, Design Polish & Default PDF Viewer (Complete)
* **Critical Bug Fixes & Edge-Case Hardening:**
  * Fixed shapes-only PDF save omission (`MuPdfEngine.cpp`), `UpdateFreeTextFull` missing ID reallocation for re-saves, whole-stroke shape erasure Undo/Redo + exact border/perimeter hit-testing (`AnnotationStore.cpp`), `DuplicatePages` `/NM` hidden-annotation collision, `Read Aloud` sentence highlight suppression when search/selection was inactive (`TileRenderer.cpp`), D2D device-lost brush resets, Dark Paper white-halo drop shadow artifact, mouse drawing in Markup Mode with palm rejection ON (`InkInputController.cpp`), tear-out double-window race, dirty-tab async close race (`closeAfterSave`), `Ctrl+Shift+O`/`Ctrl+Shift+T` shortcut precedence, Share `DataRequested` token leak, and `C4456`/`C4353` compiler warnings (zero warnings in `Release|x64`).
  * Verified corrupt/truncated PDFs, 0-page PDFs, hollow shape interior miss vs border hit + Undo, shapes-only round-trip save, FreeText re-save delta, and search prefilter parity via `stress_bench.exe --test-m6`.
* **Performance, RAM & Power Optimizations (6 Metrics ≥ 50% Improved; `0.000%` Idle CPU Preserved):**
  * **120Hz Annotation Frame Query (`annotQuery10k`):** `1.22 ms` → **`0.018 ms`** (**`-98.5%`**, lock-free atomic `HasAnyAnnotations()`).
  * **500-Page Organize Pages RAM Spike (WS Delta):** `+146.5 MB` (`321.6 MB` peak) → **`+25.8 MB`** (`179.8 MB` peak, **`-82.4%`**, UIA `1,071` → `210`) via true `ItemsWrapGrid` + `DataTemplate` virtualization + container recycling + worker cache trim on close.
  * **500-Page Sidebar Pages Live UIA Elements:** `620` → **`89`** (**`-85.6%`**, `+1.5 MB` RAM delta) via true virtualization.
  * **500-Page Full-Document Search (`searchMiss`):** `778.14 ms` → **`244.58 ms`** (**`-68.6%`**, zero-quad `FastTextPrefilterDevice` + display-list reuse).
  * **Dark Paper Offscreen GPU VRAM (1920×1140):** `17.5 MB` persistent → **`8.75 MB` active (`-50.0%`) / `0 MB` off (`-100.0%`)** via split scratch surfaces + auto-release.
  * **Per-Tile Rasterization Transient Heap (`512×512`):** `2.0 MB` → **`1.0 MB`** (**`-50.0%`**, zero-copy `fz_new_pixmap_with_bbox_and_data`), plus **`-47.7%`** cold tile latency (`3.376 ms` → `1.766 ms`), **`-31.2%`** 500p open (`6.74 ms` → `4.64 ms` via single-pass `/Pages` DFS `WalkPagesTreeFast`), and **`-12.1%`** cold 500p WS (`175.1 MB` → `154.0 MB`).
  * Added background-tab (`8 MB`) and window-minimize (`0`) MuPDF cache trimming, DirectWrite text-format caching, stale off-scale tile drop, and skip-base-draw when 100% crisp tiles cover the page.
* **Custom App Icon (`brink.svg`) & Native Fluent 2 Visual Polish:**
  * Generated multi-res `Assets/brink.ico` (16–256px), `brink.rc` embedded Win32 icon, `AppWindow().SetIcon(...)`, and complete MSIX PNG asset suite (`Square44x44Logo` scale-100/200 + unplated `targetsize-24/32/48/256`, `Square150x150Logo`, `Wide310x150Logo`, `StoreLogo`, `SplashScreen`, `PdfFileIcon.png`).
  * Polished Light, Dark, Dark Paper, Reading, Markup (Plum `#5B3566`), Read Aloud (Slate-Teal `#26595E`), Organize Pages, Sidebar, Flyouts, and New Tab Page: native glass toolbar styling on colored mode bars, live `{ThemeResource}` Light/Dark chrome + synced title bar caption buttons, transparent disabled toolbar icons, auto-dismissing tool flyouts on mode switch, responsive Organize Pages header bar with Accent `Done` button, and subtle Composition entrance animations.
* **Packaging & Default PDF Viewer Registration:**
  * Registered `windows.fileTypeAssociation` for `.pdf` (`application/pdf`, `Assets\PdfFileIcon.png`) in `Package.appxmanifest` and handled multi-file `ExtendedActivationKind::File` + CLI activation in `App.xaml.cpp`. Verified Windows `HKCU\Software\Classes\.pdf\OpenWithProgids` registration (`brink`) and packaged cleanly to `x64\Release\brink_0.1.0.0_x64.msix` (**29.06 MB**).

### Milestone 7: Findings Polish, Modular Codebase Refactor & Agent Token Efficiency (Completed ✅)
* **Rendering, Viewport & Navigation Fixes:**
  * Eliminated tile seam grid outlines (`TileRenderer.cpp`: always-filled opaque white paper, `D2D1_ANTIALIAS_MODE_ALIASED` tile pass, physical pixel edge snapping, clamped `sourceRect`).
  * Fixed Fit-to-Page unused vertical margin and spread-row centering (`FitPageZoom` + `PageCenterYDip`).
  * Fixed off-center zoom at min/max limits (`19%`/`600%`) by clamping `tracker.Scale` in `InteractionTracker` bounds expressions, locked horizontal jiggle during vertical scroll via compositor `DeltaPositionX` rails, and added discrete wheel/swipe page turns in Single-page & Two-page modes plus full arrow-key navigation across all layouts (`ViewportController.cpp`, `MainWindow_Input.cpp`).
* **Fluent 2 UI, Markup & Shell Improvements (All 39 `findings/` Screenshots Addressed):**
  * **Markup Tools:** Snipping-Tool-style 30-color Pen & 6-color Highlighter flyouts with transparent live wave previews (`MainWindow_Flyouts.cpp`, `UiHelpers.h`), horizontal Shapes bar with crisp vector `PathIcon` icons & **GoodNotes-style 450ms Hold-to-Snap Auto-Shape** (`ShapeRecognizer.h/.cpp`, `InkInputController.cpp`), distinct eraser icons + persisted last eraser mode + undoable `ClearInk` (page/document), icon-only `Draw with finger`, normal Fluent 2 buttons (`Done`/`Close`/`Play`), and redesigned transparent FreeText editor with Fluent 2 floating mini toolbar (`MainWindow_Overlays.cpp`).
  * **Chrome, Tabs, Sidebar & Organizer:** Unified active tab + Bar 2 surface over recessed `CanvasWellGrid`, top-toolbar **Save** button, high-contrast `SidebarToggleButton` on colored mode bars, HWND `TitleBarSubclassProc` for custom Title Bar right-click, Vertical Tabs Bar 1→2 merge preserving Left & Center positions, zero-flash New Tab switching (`CanTearOutTabs="False"` + canvas collapse + memoized recents), equal-width tabs, sleek underline Sidebar tabs (`Contents`/`Pages`/`Search`/`Notes`) with bolded Search snippets, and zero-flicker incremental Organize Pages updates + top-toolbar **Duplicate** button.
  * **Print, File Icon, Single-Instance & Clean Exit:** Real native Win32 `PrintDlgExW` + GDI PDF page printing (`MainWindow_Chrome.cpp`), distinct multi-size Fluent 2 `PdfFileIcon*.png` (`16`–`256px`), single-instance `AppInstance` activation redirecting Explorer/CLI launches into new tabs (`App.xaml.cpp`), and deterministic full-resource shutdown on window close (0 lingering background processes).
* **Codebase Streamlining & Agent Token Efficiency:**
  * Reduced total source from **20,742 lines / 824.1 KB (39 files)** to **13,980 lines / 628 KB (54 files, `-32.6%` LOC even after adding all M7 features)** while breaking every monolith: `MainWindow.xaml.cpp` (`6,594` → 9 focused files of `216`–`784` lines), `MuPdfEngine.cpp` (`3,411` → `736` + `571` + `438`), `TileRenderer.cpp` (`1,967` → `1,072`), `AnnotationStore.cpp` (`1,703` → `719`), `stress_bench/main.cpp` (`1,849` → `554`). Largest file dropped by **84%** (`6,594` → `1,072` lines).
  * Added concise **`AGENTS.md`** routing table + one-line commands + gotchas so AI agents load only the 1–2 files relevant to any task.
* **Verified `Release|x64`:** All M2–M7 headless tests pass (`stress_bench.exe --test-all`, `EXIT=0`), `0.000%` idle CPU (`0.00 ms` over 2s), `35` live UIA elements on cold open, `155.4 MB` WS on 500p PDF, single-instance redirection & zero-process clean exit verified live, and packaged cleanly to `x64\Release\brink_0.1.0.0_x64.msix` (**29.11 MB**).

### Milestone 9 — Native Fluent 2 Polish, Turkish Localization, Architectural Fixes & Beta `v0.1.9.4` Release (Completed ✅)
* **Crisp 16px Fluent 2 Iconography:** Upgraded all toolbar, menu, and helper `FontIcon` glyphs to the native Windows 11 `16px` optical grid with `{ThemeResource SymbolThemeFontFamily}` and updated tool glyphs (`SummarizeSparkle` `EB78` for OCR, `Marker` `ED64` + colored upper collar, nib tip & bar for Pen, `Highlight` `E7E6` + `HighlightFill` `E891` + bar for Highlighter, `PointErase` `ED61` for Precision Eraser, `ClearAllInk` `ED62` for Erase All Ink, `TextSelect` `F683` for Text Box, `PenSparkle` `F6C7` for Auto-Shape, `TwoPage` `E89A` for Split Screen, `PrintAllPages` `F571` for Organize Pages).
* **True-Centered Responsive Toolbar & Seamless Dark Mode:** Added `UpdateCenterToolbarAlignment()` so the middle Reading/Markup/Read-Aloud toolstrip centers to the window width when space allows and scrolls cleanly at narrow widths; moved `F11` to `KeyboardAcceleratorTextOverride`; unified Dark Mode active tab & toolbar surfaces to `#28282A`.
* **Windows 11 Photos-Style Acrylic Ink & Shape Popups:** Switched Pen, Highlighter, and Shapes Outline/Fill popups to `{ThemeResource AcrylicInAppFillColorDefaultBrush}` with mathematically concentric `Ellipse` swatch rings (zero DPI rounding offset), enlarged swatches (`40px/30px`), widened `264px` shape sub-panels (zero clipping), and vibrant rounded-cap live wave previews.
* **Text Box Overhaul, `Ctrl+A` & `Copy Link`:** Upgraded FreeText with click-and-drag initial width, live right-edge width resize grip, auto-growing wrapped height, `Segoe UI` 1:1 wrap-width parity (`DWRITE_WORD_WRAPPING_EMERGENCY_BREAK`), immediate keyboard focus, and White color option; added `Ctrl+A` active-page text selection and `Copy link` (`E71B`) to canvas right-click menus over hyperlinks.
* **Zero-Flash Left Panel & Native Cursors:** Re-architected `CanvasWellGrid` to span `Grid.Column="0" Grid.ColumnSpan="2"` beneath `SidebarHost` with `ViewportController::SetLeftInset(...)` so toggling/resizing the left panel **never resizes `SwapChainPanel`** (eliminating DWM `ResizeBuffers` flash completely while smoothly gliding the PDF alongside the Thread-2 Compositor slide-in animation). Switched all resize/hand/default cursors to `IUIElementProtected::ProtectedCursor` initialized to `Arrow` on startup to prevent cold-boot busy cursors.
* **Single-Instance Activation & Unsaved Close Prompt:** Granted `AllowSetForegroundWindow(mainInst.ProcessId())` and extracted `IStorageFile` paths synchronously inside `AppInstance::Activated` before secondary exit; hooked `AppWindow::Closing` with an async `ContentDialog` (`Save` / `Save all` / `Don't save` / `Cancel`); replaced UI em-dashes with `-` (`filename - brink`).
* **Full English & Turkish (`tr-TR`) Localization:** Added zero-overhead `UI/Localization.h` with automatic OS language detection, persisted `AppLanguage` preference, live-switching `Language` submenu (`System` / `English` / `Türkçe`), and 100% coverage across every UI module.
* **Standalone Signed Beta `v0.1.9.4` Distribution:** Enabled `<WindowsAppSDKSelfContained>true</WindowsAppSDKSelfContained>`, bundled VC++ runtime DLLs, passed all `stress_bench.exe --test-all` suites (`M2`–`M7`), and packaged self-signed `Release\v0.1.9.4\brink_0.1.9.4_x64.msix` (**76.41 MB**) + `brink_signing.cer` + `Install-brink.ps1`.
