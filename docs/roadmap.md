# brink Roadmap

## Current & Upcoming

### v0.1.9.5 (In Progress)
- Root repository cleanup, AGPLv3 `LICENSE`, and lean documentation structure (`README.md`, `AGENTS.md`, `docs/`).

### v2+ Planned
- **Distribution & ARM64:** Microsoft Store / Azure Trusted Signing, auto-updates, and `ARM64` `.msixbundle`.
- **Additional Formats:** EPUB, CBZ, and XPS behind `IDocumentEngine`.
- **Pro PDF & Markup Tools:** Digital signature verification & visual stamps, content-destroying redaction, image insertion, cross-page text selection, PDF size optimization, and PNG/JPEG page export.
- **Session & Recovery:** Optional crash-recovery draft journaling and reopen-last-tabs on startup.
- **Reading & Localization:** User bookmarks in Contents, custom warm/sepia paper tints, and additional languages in `UI/Localization.h`.

---

## Completed Milestones (v0.1.0 – v0.1.9.4)

| Milestone | Scope |
| :--- | :--- |
| **M1 — Fast Canvas** | C++20/WinUI 3 solution, Mica Alt shell, D3D11/D2D 1.3 iGPU `GraphicsDevice`, `MuPdfEngine`/`DocumentWorker`, two-pass `TileRenderer` (32 MB / 128 MB budgets), compositor-native `ViewportController` (120Hz focal-point pinch & touchpad braking). |
| **M2 — Pen & Atomic Save** | Off-UI-thread `InkInputController` (`ID2D1Ink`, palm rejection, eraser tail), `D2D1_BLEND_MODE_MULTIPLY` freehand highlighter, whole-stroke & precision `StrokeSplitter`, `AnnotationStore` undo/redo, `/Ink` + `/AP /N` serialization, `/Sig` warning, atomic `ReplaceFileW` save. |
| **M3 — Reader UX & Markup** | `TabView` with tear-out & per-tab `DocumentSession`, Continuous/Single/Spread/Fit/Full-Screen layouts, text selection (`Ctrl+C`, `H`), smart `/Highlight`, `/FreeText`, `/Text` sticky notes, deferred Left Panel (`Outline`, `Pages`, `Search`, `Notes`), JSON `AppStateStore`. |
| **M4 — Page Organizer & AcroForms** | Structural page ops (`Reorder`, `Rotate`, `Delete`, `Merge`, `Extract`) with live annotation remapping, deferred virtualized `PageOrganizer`, lazy non-JS AcroForms (text, checkbox, radio, dropdown). |
| **M5 — Fluent 2 Two-Bar Design** | Strict two-bar chrome (Reading, Plum `#5B3566` Markup, Slate-Teal `#26595E` Read Aloud), System/Light/Dark themes + GPU Dark Paper, vector Shapes, transparent FreeText, WinRT Read Aloud TTS, Vertical Tabs, minimal New Tab page, native Share/Print/context menus. |
| **M6 — QA, Profiling & Default Viewer** | Edge-case hardening, 50–98% speed/RAM improvements (lock-free annotation query, true `GridView` virtualization, `FastTextPrefilterDevice` search, zero-copy tile raster, single-pass `/Pages` DFS), custom icon suite, `.pdf` `FileTypeAssociation`. |
| **M7 — Polish & Modular Refactor** | Seam-free aliased tile rendering, clamped zoom bounds, X-rail scroll lock, discrete page turns, Snipping-Tool flyouts, 450ms Auto-Shape (`ShapeRecognizer`), native Win32 `PrintDlgExW`, single-instance `AppInstance`, clean exit, `-32.6%` LOC modular split (`AGENTS.md`). |
| **M9 — Native Polish & Beta v0.1.9.4** | 16px Fluent 2 iconography, true-centered responsive toolbar, Photos-style Acrylic popups, resizable FreeText with wrap parity, `Ctrl+A` & `Copy link`, zero-flash Left Panel (`SetLeftInset`), `ProtectedCursor`, unsaved-close prompt, English & Turkish (`tr-TR`) live localization, self-contained signed MSIX. |
