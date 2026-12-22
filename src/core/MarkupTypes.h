#pragma once

#include "InkTypes.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace brink
{

// Axis-aligned rectangle in normalized 72-DPI page points (origin top-left, Y downward).
struct PdfRect
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;

    float Width() const noexcept { return std::max(0.0f, x1 - x0); }
    float Height() const noexcept { return std::max(0.0f, y1 - y0); }
    bool Empty() const noexcept { return x1 <= x0 || y1 <= y0; }

    bool Contains(float x, float y, float pad = 0.0f) const noexcept
    {
        return x >= (x0 - pad) && x <= (x1 + pad) && y >= (y0 - pad) && y <= (y1 + pad);
    }
};

// Quad in normalized 72-DPI page points (origin top-left, Y downward).
// Ordering matches MuPDF's fz_quad: ul (top-left), ur (top-right), ll (bottom-left), lr (bottom-right).
struct TextQuad
{
    float ulX = 0.0f, ulY = 0.0f;
    float urX = 0.0f, urY = 0.0f;
    float llX = 0.0f, llY = 0.0f;
    float lrX = 0.0f, lrY = 0.0f;

    PdfRect Bounds() const noexcept
    {
        PdfRect r{};
        r.x0 = std::min({ ulX, urX, llX, lrX });
        r.y0 = std::min({ ulY, urY, llY, lrY });
        r.x1 = std::max({ ulX, urX, llX, lrX });
        r.y1 = std::max({ ulY, urY, llY, lrY });
        return r;
    }

    static TextQuad FromRect(const PdfRect& r) noexcept
    {
        return TextQuad{ r.x0, r.y0, r.x1, r.y0, r.x0, r.y1, r.x1, r.y1 };
    }
};

enum class PageViewMode : uint8_t
{
    SinglePage = 0,
    TwoPage = 1,
    MultiPage = 2
};

struct LayoutOptions
{
    PageViewMode pageMode = PageViewMode::SinglePage;
    bool continuousScroll = true;
    bool twoPageCoverOffset = true;
    uint32_t multiPageCount = 4; // 2..16 pages simultaneously when pageMode == MultiPage
    float viewportAspect = 1.6f; // Viewport width/height ratio for optimal MultiPage packing
    bool fullScreen = false;     // Zero outer padding in fullscreen mode

    bool operator==(const LayoutOptions&) const noexcept = default;
};

// Text-snapping PDF /Highlight annotation.
struct HighlightAnnot
{
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    InkColor color{ 1.0f, 0.91f, 0.22f, 0.45f };
    std::vector<TextQuad> quads;
    PdfRect bounds{};
    std::string selectedText; // UTF-8

    void RecomputeBounds() noexcept
    {
        if (quads.empty())
        {
            bounds = PdfRect{};
            return;
        }
        PdfRect r = quads[0].Bounds();
        for (size_t i = 1; i < quads.size(); ++i)
        {
            const PdfRect q = quads[i].Bounds();
            r.x0 = std::min(r.x0, q.x0);
            r.y0 = std::min(r.y0, q.y0);
            r.x1 = std::max(r.x1, q.x1);
            r.y1 = std::max(r.y1, q.y1);
        }
        bounds = r;
    }

    std::string PdfAnnotName() const
    {
        return "brink-hl-" + std::to_string(id);
    }
};

// PDF /FreeText text box annotation (transparent & borderless at rest per design.md).
struct FreeTextAnnot
{
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    PdfRect rect{ 0.0f, 0.0f, 180.0f, 36.0f };
    std::string text; // UTF-8
    InkColor textColor{ 0.10f, 0.10f, 0.12f, 1.0f };
    InkColor bgColor{ 1.0f, 1.0f, 0.96f, 0.92f };
    bool hasBackground = false;
    bool bold = false;
    bool italic = false;
    float fontSizePt = 12.0f;

    std::string PdfAnnotName() const
    {
        return "brink-ft-" + std::to_string(id);
    }
};

// Vector shape annotation (Rectangle / RoundedRect / Ellipse / Triangle / Line / Arrow).
struct ShapeAnnot
{
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    ShapeKind kind = ShapeKind::Rectangle;
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    InkColor strokeColor{ 0.11f, 0.36f, 1.00f, 1.0f };
    float strokeWidthPt = 2.0f;
    bool hasFill = false;
    InkColor fillColor{ 0.11f, 0.36f, 1.00f, 0.22f };
    bool hasStroke = true;
    float x2 = 0.0f;
    float y2 = 0.0f;
    bool hasCustomTriangle = false;

    void TriangleVertices(float& ax, float& ay, float& bx, float& by, float& cx, float& cy) const noexcept
    {
        if (hasCustomTriangle)
        {
            ax = x0; ay = y0; bx = x1; by = y1; cx = x2; cy = y2;
            return;
        }
        const float l = std::min(x0, x1), r = std::max(x0, x1);
        const float t = std::min(y0, y1), b = std::max(y0, y1);
        ax = (l + r) * 0.5f; ay = t; bx = r; by = b; cx = l; cy = b;
    }

    PdfRect Bounds() const noexcept
    {
        if (kind == ShapeKind::Triangle && hasCustomTriangle)
        {
            return PdfRect{
                std::min({ x0, x1, x2 }),
                std::min({ y0, y1, y2 }),
                std::max({ x0, x1, x2 }),
                std::max({ y0, y1, y2 })
            };
        }
        return PdfRect{
            std::min(x0, x1),
            std::min(y0, y1),
            std::max(x0, x1),
            std::max(y0, y1)
        };
    }

    std::string PdfAnnotName() const
    {
        return "brink-sh-" + std::to_string(id);
    }
};

struct DocumentProperties
{
    std::string title;
    std::string author;
    std::string subject;
    std::string creator;
    std::string producer;
    std::string pdfVersion;
    uint32_t pageCount = 0;
    float firstPageWidthPt = 0.0f;
    float firstPageHeightPt = 0.0f;
    uint64_t fileSizeBytes = 0;
    bool hasDigitalSignatures = false;
};

// PDF /Text sticky note pin annotation.
struct StickyNoteAnnot
{
    static constexpr float kPinSizePt = 20.0f;

    uint64_t id = 0;
    uint32_t pageIndex = 0;
    float xPt = 0.0f;
    float yPt = 0.0f;
    InkColor color{ 0.98f, 0.75f, 0.14f, 1.0f };
    std::string text; // UTF-8

    PdfRect PinRect() const noexcept
    {
        return PdfRect{ xPt, yPt, xPt + kPinSizePt, yPt + kPinSizePt };
    }

    std::string PdfAnnotName() const
    {
        return "brink-note-" + std::to_string(id);
    }
};

// Flattened Table of Contents item from PDF outline.
struct OutlineItem
{
    std::string title; // UTF-8
    int32_t pageIndex = -1; // 0-based; -1 if external/unresolved
    float destYPt = 0.0f;
    uint32_t depth = 0;
};

// On-demand extracted character geometry in normalized 72-DPI page points.
struct TextCharInfo
{
    uint32_t codepoint = 0;
    PdfRect bbox{};
    uint32_t lineIndex = 0;
};

struct TextLineInfo
{
    uint32_t firstChar = 0;
    uint32_t charCount = 0;
    PdfRect bbox{};
};

struct PageLink
{
    PdfRect rect{};
    std::string uri;        // External URI (https://, mailto:, app://, etc.)
    int32_t destPage = -1;  // Internal 0-based page target if uri is empty
};

struct PageTextData
{
    uint32_t pageIndex = 0;
    std::vector<TextCharInfo> chars;
    std::vector<TextLineInfo> lines;
    std::vector<PageLink> links;

    bool Empty() const noexcept { return chars.empty(); }
};

struct TextSelectionSpan
{
    bool valid = false;
    uint32_t pageIndex = 0;
    uint32_t startChar = 0;
    uint32_t endChar = 0; // Inclusive index into PageTextData::chars
    std::vector<TextQuad> quads;
    std::string text; // UTF-8
};

struct SearchMatch
{
    uint32_t pageIndex = 0;
    std::string snippet; // UTF-8
    std::vector<TextQuad> quads;
    PdfRect focusRect{};
};

enum class MarkupKind : uint8_t
{
    InkPen = 0,
    InkHighlighter = 1,
    SmartHighlight = 2,
    FreeText = 3,
    StickyNote = 4,
    Shape = 5
};

// Unified summary item for the lazy Annotations sidebar panel.
struct MarkupSummary
{
    MarkupKind kind = MarkupKind::InkPen;
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    float anchorXPt = 0.0f;
    float anchorYPt = 0.0f;
    InkColor color{};
    std::string previewText; // UTF-8
};

// Lightweight AcroForm field types (no JS / XFA).
enum class FormFieldKind : uint8_t
{
    Unknown = 0,
    Text = 1,
    Checkbox = 2,
    RadioButton = 3,
    ComboBox = 4,
    ListBox = 5,
    Signature = 6
};

struct FormFieldInfo
{
    uint32_t pageIndex = 0;
    uint32_t widgetIndex = 0;
    FormFieldKind kind = FormFieldKind::Unknown;
    PdfRect rect{}; // Normalized 72-DPI page points (top-left origin, Y downward)
    std::string fieldName;   // UTF-8
    std::string label;       // UTF-8
    std::string value;       // UTF-8
    std::string onStateName; // For checkbox / radio button export value
    bool checked = false;
    bool readOnly = false;
    bool multiline = false;
    bool password = false;
    int maxLength = 0;
    std::vector<std::string> options;       // Display strings for combo/list boxes
    std::vector<std::string> exportOptions; // Export strings for combo/list boxes

    bool IsEditable() const noexcept
    {
        return !readOnly && (kind == FormFieldKind::Text ||
                             kind == FormFieldKind::Checkbox ||
                             kind == FormFieldKind::RadioButton ||
                             kind == FormFieldKind::ComboBox ||
                             kind == FormFieldKind::ListBox);
    }
};

static constexpr uint32_t kInvalidPageIndex = UINT32_MAX;

} // namespace brink
