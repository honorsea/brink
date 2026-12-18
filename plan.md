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

* EPUB, CBZ, and XPS reading (enabled later through the `IDocumentEngine` adapter).
* Dark-mode / inverted page tinting and split-screen view.
* Auto-save / background recovery drafts.
* Multi-brush art studio, lasso transform, shape snapping, OCR, and Acrobat-style in-place paragraph text reflow.

---

## 4. Core Runtime Pipelines

### A. Two-Pass Progressive Rendering & Continuous Pinch-to-Zoom

1. **Instant Open:** Show the Mica Alt window immediately, open the PDF asynchronously, and prioritize rendering **Page 1** before loading bookmarks or thumbnails.
2. **Pass 1 (Zero White Flash):** Maintain a lightweight low-res full-page texture for nearby pages so fast flings always show readable content immediately.
3. **Pass 2 (Crisp Tiles):** Subdivide visible pages into **512×512 GPU tiles** rasterized from cached MuPDF `fz_display_list` objects on a dedicated worker thread.
4. **Gesture Isolation:** During `InteractionTracker` pan/pinch, scale and translate existing GPU textures smoothly around the pinch focal point $F$ without calling MuPDF: $$T' = F - \frac{s'}{s}(F - T)$$
Once pinch velocity settles (or scale diverges by roughly ±20%), request crisp tiles for the visible rectangle and swap them in atomically.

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
* **Memory Budgets:** Cap GPU tile cache at ~200–250 MB and `fz_display_list` RAM cache at ~150 MB across all tabs (LRU eviction). Background tabs release GPU tile textures on switch while retaining scroll position and unsaved annotations.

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

### Milestone 1 — The Fast Canvas (Prove Speed & Gestures First)
* Scaffold the C++20 C++/WinRT WinUI 3 MSBuild project (`.sln`, `.vcxproj`, `Package.appxmanifest`, and `vcpkg.json` in manifest mode for `libmupdf` and `nlohmann-json`) based on Microsoft's `cpp-winui-app` template (since `winapp new` currently targets C#).
* Set up the terminal workflow: build, launch, and inspect the live visual tree via `winapp run .`, and use `winapp run . --debug-output` to decode WinUI stowed exceptions directly in the terminal.
* Build the single-window Mica Alt shell with a bare `SwapChainPanel` and wire `GraphicsDevice` (iGPU preference, waitable swap chain, strictly event-driven render trigger).
* Integrate MuPDF behind `IDocumentEngine` with `fz_display_list` caching and two-pass progressive 512×512 tile rendering.
* Wire `InteractionTracker` for focal-point pinch-to-zoom, inertial scroll, instant inertia cancel, and mouse-wheel spring smoothing.
* Add `stress_bench.exe` as a companion console `.vcxproj` in the solution and verify 0% idle CPU + silky 120Hz zoom on a 500-page PDF.

### Milestone 2 — Zero-Lag Pen & Round-Trip PDF Saving
* Wire `CreateCoreIndependentInputSource` + `ID2D1Ink` for pen and multiply-blended freehand highlighter with automatic palm rejection.
* Implement `AnnotationStore`, `UndoStack`, whole-stroke eraser, and `StrokeSplitter` (precision segment eraser).
* Implement MuPDF `/Ink` serialization with `/AP` vector outlines, `/Sig` detection, and atomic `Ctrl+S` incremental save.
* **Validation gate:** Measure pen latency on your 2-in-1 and verify saved markups open cleanly in Edge, Adobe Acrobat, and a phone reader.

### Milestone 3 — Complete Reader UX & Remaining Markup
* Build the Edge-style titlebar `TabView` (with tab tear-out and unsaved dot) and minimal floating markup bar.
* Add text selection, clipboard copy, smart text-snapping highlighter (`/Highlight`), Text Box (`/FreeText`), and Sticky Note (`/Text`).
* Add single-page fit and two-page book spread layouts.
* Add lazy-loaded (`x:Load`) sidebar panels: TOC, Page Thumbnails, Full-Text Search, and Annotations list (verifying deferred tree loading with WinApp CLI's live DevTools), plus JSON session/preset persistence.

### Milestone 4 — Page Organizer & Lightweight AcroForms
* Build the virtualized drag-and-drop `PageOrganizer` view backed by MuPDF (`reorder`, `rotate`, `delete`, `merge`, `split/extract`).
* Add lightweight AcroForm overlay editing (text, checkbox, radio, combo box) for standard non-JS PDF forms.
* Run a final profiling and packaging pass using WinApp CLI (`winapp pack` and ETW tracing) to verify cold startup, battery/CPU power draw, resize smoothness, and cross-viewer compatibility.