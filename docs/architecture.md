# brink Architecture

## Technology Stack

| Layer | Implementation |
| :--- | :--- |
| Language | C++20 (C++/WinRT), single native x64 binary |
| UI Shell | WinUI 3 (Windows App SDK `2.7.2`), Mica Alt backdrop, Fluent 2 |
| Canvas Rendering | Direct3D 11 + Direct2D 1.3 (`ID2D1DeviceContext3`) on `SwapChainPanel`, waitable flip-model swap chain, iGPU preference (`DXGI_GPU_PREFERENCE_MINIMUM_POWER`) |
| Scroll & Pinch | `InteractionTracker` + `VisualInteractionSource` (`ExpressionAnimation`-bound focal-point zoom + smooth scroll modifier) |
| Stylus Ink | `CreateCoreIndependentInputSource(Pen)` on dedicated high-priority thread + `ID2D1Ink` + lazy `CLSID_D2D1Blend` (`MULTIPLY`) |
| Dark Paper | Lazy `CLSID_D2D1ColorMatrix` GPU effect (zero PDF mutation, released when off) |
| PDF Engine | MuPDF `1.28.7` (static via vcpkg `x64-windows-static-md`) behind `IDocumentEngine` |
| Read Aloud | WinRT `SpeechSynthesizer` + `MediaPlayer` |
| Local State | Atomic JSON at `%LOCALAPPDATA%\brink\state.json` via `nlohmann-json` `3.12.0` |

## Threading & Memory Model

- **Thread 1 (UI Thread):** WinUI 3 chrome, tabs, deferred sidebar/organizer/overlays, command dispatch. No disk I/O or PDF rasterization.
- **Thread 2 (OS Compositor Thread):** `InteractionTracker` inertial scrolling, focal-point pinch-to-zoom, and WinUI transitions.
- **Thread 3 (Independent Input / Ink Thread):** `DispatcherQueueController::CreateOnDedicatedThread()` at `THREAD_PRIORITY_ABOVE_NORMAL` draining `GetIntermediatePoints()` into wet `ID2D1Ink`.
- **Thread 4 (Per-Document MuPDF Worker):** Single-threaded `fz_document` owner with priority queue: visible tiles -> text/form hit-test -> `±1` adjacent prefetch -> thumbnails & search, with O(1) visible-range backlog culling.

### Memory Budgets
- **GPU Pass 1 (384px previews):** `32 MB` cap (`±24` page spatial pruning on settle)
- **GPU Pass 2 (512x512 crisp tiles):** `128 MB` cap (`±12` page spatial pruning on settle)
- **MuPDF `fz_display_list` LRU:** `96 MB` active (`8 MB` background tabs, `0` when minimized) + `32 MB` MuPDF resource store
- **Lazy Text Extraction (`fz_stext_page`):** 16-page LRU
- **Idle power:** Event-driven rendering with no continuous frame loop or polling timers (`0.000%` idle CPU/GPU).

## Core Pipelines

### Two-Pass Progressive Rendering
1. Show the window immediately, open the PDF asynchronously, and prioritize Page 1. Normalize non-zero `CropBox`/`MediaBox` origins to `(0, 0)` when recording `fz_display_list`.
2. **Pass 1:** Render 384px low-res previews in the 32 MB GPU cache to avoid blank flashes.
3. **Pass 2:** Subdivide visible pages into 512x512 GPU tiles in the 128 MB cache, prefetching `±1` adjacent pages during calm reading. Snap settled tile edges to physical pixels with `D2D1_ANTIALIAS_MODE_ALIASED`.
4. **Zoom & Scroll:** Bind `InteractionTracker` `MinPosition`/`MaxPosition` to `tracker.Scale` via `ExpressionAnimation` so pinch focal points stay locked at 120Hz. Keep native touchpad inertia intact using `ConfigureDeltaPositionYModifiers`.

### Low-Latency Pen & Markup
1. **Wet Ink:** `CreateCoreIndependentInputSource(Pen)` streams coalesced `GetIntermediatePoints()` directly into `ID2D1Ink` on the waitable swap chain (`SetMaximumFrameLatency(1)`).
2. **Palm Rejection:** `Pen` inks directly; `Touch` routes to `InteractionTracker` (pan/zoom) or text selection unless `Draw with touch` is enabled.
3. **Dry Ink:** On pen-up, strokes normalize to 72-DPI PDF coordinates, push onto `UndoStack`, and render in the dry overlay without re-rasterizing PDF tiles.
4. **Highlighter & Eraser:** Text-snapping highlighters emit `/Highlight` `/QuadPoints` from `fz_stext_page`; freehand highlighters use `D2D1_BLEND_MODE_MULTIPLY`. Eraser supports whole-stroke deletion and precision polyline splitting.

### Cross-Viewer Saving (`Ctrl+S`)
- **Appearance Streams:** Variable-width ink writes centerlines to `/InkList` and bakes filled vector outlines into `/AP /N` (with `/BM /Multiply` for freehand highlighters) so other PDF viewers render strokes identically.
- **Signatures:** Detects `/Sig` fields before modifying and offers **Save a Copy**.
- **Atomic Write:** Writes to `file.pdf.tmp`, flushes, closes `m_doc`, swaps via `ReplaceFileW`, and reopens while hiding in-session `/NM` annotations to prevent double-rendering.

## Verified Benchmarks (`Release|x64`, 500-Page `stress_500.pdf`)

| Metric | Result |
| :--- | :--- |
| Idle CPU (Reading / Markup / Read Aloud / Organize / Dark Paper / Minimized) | `0.000%` (0 ms over 2s) |
| Cold Startup Live UIA Tree | 40 lines (0 sidebar / organizer / overlay elements) |
| 500-Page Document Open (`openAvg`) | `4.64 ms` |
| Cold / Warm 512x512 Tile Render | `1.77 ms` cold / `1.14 ms` warm (`1.0 MB` zero-copy heap) |
| 120Hz Annotation Frame Query (`10,000` frames x 2 pages) | `0.018 ms` (lock-free atomic fast-path) |
| 500-Page Full-Document Search (`searchMiss`) | `244.6 ms` (zero-quad `FastTextPrefilterDevice`) |
| Cold 500-Page Working Set (Reading Mode) | `154.0 MB` |
| 500-Page Organize Pages Open (WS / Delta / UIA) | `179.8 MB` (`+25.8 MB`, 210 UIA lines) |
| 500-Page Sidebar Thumbnails Open (Delta / UIA) | `+1.5 MB`, 89 UIA lines |
| Self-Contained Signed MSIX (`v0.1.9.4`) | `76.41 MB` (bundles Windows App SDK 2.7.2 + VC++ runtime + MuPDF) |
