# brink — Design Specification

**Product:** brink — Native Windows 11 Fluent 2 PDF Viewer & Markup Application  
**Design Inspiration:** Legacy Microsoft Edge PDF Viewer, reimagined with Windows 11 / Fluent Design 2 principles  
**Core Philosophy:** Content-first, calm computing, strict two-bar spatial economy, tactile responsiveness; and zero visual clutter, bloat, and AI slop design elements.

---

## 1. Visual Language & Material System

### 1.1 Mica & Acrylic Materiality
brink uses a layered translucent surface hierarchy modeled after Windows 11 **Mica**.

### 1.2 Theme & Language Modes
Three theme preferences are supported: **System** (follows OS `prefers-color-scheme`), **Light**, and **Dark** (unified `#28282A` active tab & toolbar surface), plus an independent **Invert / Dark paper** toggle and live-switching **Language** (`System`, `English`, `Türkçe`) with zero restart.

---

## 2. Window Architecture & Layout

### 2.1 Strict Two-Bar Chrome
To maximize vertical reading area, brink never stacks extra toolbars or floating search strips above the document. It uses exactly two horizontal bars:

1. **Bar 1 — WinUI 3 TabView Title Bar**
   - **No Top-Left App Icon:** Starts directly with the tab strip for clean visual restraint.
   - **Infinite Uniform Tabs:** Every tab has the same default width. When the strip fills, all tabs shrink uniformly together.
   - **Active Tab Concave Fillets:** The active tab merges directly into the Command Bar below.
   - **Inactive Dividers:** Subtle vertical dividers separate adjacent inactive tabs.
   - **Unified Plum Extension:** When Markup Mode or Read Aloud Mode is active, the active tab **and its concave fillet ears** shift seamlessly to the same tint as the Command Bar below. (plum for Markup and slate-teal for Read Aloud)
   - **New Tab Button:** (`+`) button immediately following the tab strip.
   - **Caption Controls:** Native Windows 11 Minimize, Maximize/Restore, and Close buttons.

2. **Bar 2 — Mode-Swapping Command Bar**
   - **Locked Left Group (Persists across ALL modes):**
     1. Left Panel Toggle
     2. Search Button (opens Left Panel directly to the Search tab)
     3. Page Jump Indicator (`input` box for current page + `of N` total)
   - **Swapping Center/Right Area:** Crossfades between three distinct modes:
     - **Reading Mode (Default):**
       - *Center (true-centered to window, horizontally scrollable at narrow widths):* Zoom Out (`-`), Zoom Dropdown (`100% ▾`), Zoom In (`+`), Reading Layout / View Dropdown, Rotate Clockwise, Divider, Text Actions (OCR), Read Aloud, Draw & Annotate (Pen).
       - *Right:* Save (with unsaved dot), Organize Pages, Share, Options (`···`).
     - **Markup / Ink Mode (Plum `#5B3566` Surface):**
       - *Center:* Select, Pen (`Marker` with colored upper collar, nib tip & bar + Acrylic flyout), Highlighter (`Highlight` + `HighlightFill` & bar + Acrylic flyout), Eraser (Stroke / Precision / Clear Page / Clear Document), Shapes (horizontal bar with Auto-Shape + Acrylic Outline/Fill popups), Text Box (`TextSelect`), Sticky Note, Divider, Undo, Redo, Draw with Touch toggle.
       - *Right:* Save + High-contrast white **Done** pill button (white fill, plum text).
     - **Read Aloud Mode (Slate-Teal Surface):**
       - *Center:* Previous Sentence, Play/Pause pill button, Next Sentence, Status, Voice Options button.
       - *Right:* High-contrast white **Close** pill button (white fill, slate-teal text).

---

## 3. Left Panel & Vertical Tabs

The collapsible Left Panel opens and closes with native Windows 11 slide transition and uses a tabbed header bar:

1. **Tabs (Visible when Vertical Tabs mode is enabled):**
   - Enabled via right-clicking the Title Bar (and click on `Turn on vertical tabs` option from right click context menu) and toggled off via right-clicking either the Title Bar or the Left Panel (from their context menus).
   - Displays Arc-browser-style tab cards showing document icon, filename, page count, and hover close button.
   - In Markup Mode, the active vertical tab card adopts the unified plum fill (`--plum-bg`) with white text.
   - Includes a dashed `+ New tab` button at the bottom of the list.
2. **Outline (Table of Contents):** Hierarchical chapter list highlighting the current page with an accent pill.
3. **Pages (Thumbnails):** Vertically centered mini-sheets with page labels; active page uses an accent border.
4. **Search (MS Word-style Panel):**
   - Embedded search box with Match Case (`Aa`) toggle and Clear (`×`) button.
   - Meta row showing match count (`1 of N`) with Previous (`▲`) / Next (`▼`) steppers.
   - Scrollable result cards displaying a page badge and contextual snippet with the matching term highlighted.
5. **Notes (Annotations List):** Unified feed of all Highlights, Sticky Notes, Ink strokes, Shapes, and Text Boxes with color-coded left accent bars.

---

## 4. Document Canvas & Viewing Modes

- **PDF Page Surface:** Crisp page surfaces with editorial padding in windowed mode and zero outer padding in Full Screen mode.
- **Reading Layout / View Dropdown Options:**
  - *Continuous scroll (independent toggle, on by default):* Switches smoothly between infinite scroll and discrete page/row turns across any page mode.
  - *Single page (default):* One page per row.
  - *Two pages:* Orientation-aware pairing — two portrait pages or one portrait + one landscape page sit side-by-side; two landscape pages stack vertically.
  - *Multi-page…:* Opens a compact dialog (`2–16` pages) packing pages cleanly into an aspect-aware grid.
  - *Split screen:* Supports both side-by-side (vertical) and stacked (horizontal) layouts with active-pane focus routing and continuous/discrete scroll sync.
  - *Fit to width / Fit to page:* Fits the active row/page accurately even across mixed-size PDFs.
  - *Full screen presentation:* Hides all chrome, removes outer padding, and centers the page edge-to-edge.
- **Zoom & Navigation Gestures:**
  - Supports `Ctrl + Scroll Wheel`, trackpad pinch-to-zoom, two-finger touch pinch-to-zoom, edge-aware arrow keys, and middle-mouse drag panning.
  - Zoom Dropdown presets: `50%`, `75%`, `100%`, `125%`, `150%`, `200%`, `300%`, (horizontal divider), `Fit to width`, `Fit to page`, `Actual size`.

---

## 5. Markup & Annotation Tools

- **Toolbar Interaction:** Clicking a tool selects it; clicking an already-selected tool's icon opens its options flyout directly. Touching a document for the first time with a stylus automatically enters Markup Mode.
- **Select / Pan Tool:** Selects, moves, resizes, recolors, and deletes Shapes, Text Boxes, Sticky Notes, and individual Ink strokes.
- **Pen Tool & Flyout:**
  - Icon: Tapered vertical nib whose interior dynamically fills with the selected pen color.
  - Flyout:
    - **Colors:** Circular swatches covering grayscale, reds/oranges/yellows, greens/blues/purples, earth tones, and pastels. Active swatch has a crisp concentric ring.
    - **Size:** Real-time wave preview updating color and stroke width live as the slider moves.
    - **Pressure sensitivity & Auto-shape:** Native Windows 11 `ToggleSwitch` controls (Auto-shape supports arbitrary 3-vertex triangles and gentle 45° magnetic line/arrow angle snapping).
- **Highlighter Tool & Flyout:**
  - Icon: Slanted broad chisel marker filled with active color.
  - Flyout: Circular color swatches, live wave preview, size slider, and Snap-to-text toggle (works with both mouse and stylus).
- **Eraser Tool:** Eraser icon with ground line; removes individual ink strokes, smart-text highlights, or shapes on pointer click/drag.
  - Icon: Eraser icon that changes to its current mode.
  - Flyout: Whole-stroke eraser, precision segment eraser, Clear page ink, Clear document ink.
- **Shapes Tool & Flyout:**
  - Icon: Overlapping circle and rounded square.
  - Supports Rectangle, Rounded Rectangle, Ellipse, Triangle, Line, and Arrow with stroke/fill colors and width slider.
- **Freeform Transparent Text Box Tool:**
  - Click (default width) or click-and-drag (custom initial width) anywhere on a page to place a transparent, borderless-at-rest, auto-growing text box with `Segoe UI` 1:1 wrap-width parity.
  - Selecting or focusing reveals a dashed accent outline, a right-edge width resize grip (`SizeWestEast` cursor), and a floating mini format strip (Move handle, 6 concentric color swatches including White, `A-` / `A+` size, Bold, Italic, Delete, Done).
- **Draw with Finger Toggle:** Toolbar toggle button allowing touch users to switch between scrolling and finger-drawing.

---

## 6. Secondary Workspaces & Menus

### 6.1 Ultra-Minimal New Tab Page
Contains zero branding, logo, title, or hero text. Features only:
- A drop-zone and an open pdf button.
- A clean `Recent` label above a responsive card grid showing document thumbnails, filename, page count, file size, and last-opened timestamp.

### 6.2 Organize Pages Workspace
Inline workspace replacing the reading canvas with a drag-and-drop page thumbnail grid supporting:
- Drag-to-reorder pages.
- Per-page Rotate (`90°`), Duplicate, and Delete buttons.
- `+ Insert blank page`,  Merge, Extract, Select All, and primary `Done` action.

### 6.3 Context Menus & Options (`···`) Menu
- Every menu uses native Fluent Design 2 styling, `w11DropIn` animation, and outline Fluent icons for all actionable items.
- **Options (`···`) Menu:**
  - `Theme` submenu: `System` | `Light` | `Dark` + `Invert` (Dark paper).
  - `Language` submenu: `System` | `English` | `Türkçe`.
  - `Open (Ctrl+O)`, `Save (Ctrl+S)`, `Save as… (Ctrl+Shift+S)`, `Print (Ctrl+P)`, `Document info`.
- **Title Bar Right-Click Menu:** `New tab`, `Reopen closed tab`, `Turn on/off vertical tabs`, `Open/Close split screen`, `Move tab to new window`, `Close tab`.
- **Left Panel Right-Click Menu:** `Turn on/off vertical tabs`, `New tab`, `Close pane`.
- **PDF Canvas Right-Click Menu:** `Copy link` (when right-clicking a hyperlink), `Add text box`, `Add sticky note`, `Rotate clockwise`, `Zoom in`, `Zoom out`, `Fit to page`, `Print`.
- **Text Selection Right-Click Menu:** `Copy link` (if over a hyperlink), `Copy`, `Copy as plain text`, `Highlight`, `Search in document`, `Read aloud from here`.

### 6.4 Share Popover
Opens up the native Windows 11 share sheet for the active PDF file.