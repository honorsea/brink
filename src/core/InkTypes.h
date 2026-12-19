#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace brink
{

enum class InkTool : uint8_t
{
    Pan = 0,
    Pen = 1,
    Highlighter = 2,
    WholeStrokeEraser = 3,
    PrecisionEraser = 4,
    TextBox = 5,
    StickyNote = 6,
    Shape = 7
};

enum class ShapeKind : uint8_t
{
    Rectangle = 0,
    RoundedRect = 1,
    Ellipse = 2,
    Triangle = 3,
    Line = 4,
    Arrow = 5
};

enum class HighlighterMode : uint8_t
{
    SmartText = 0, // Text-snapping PDF /Highlight (QuadPoints + Multiply /AP)
    Freehand = 1   // Freehand Multiply-blended PDF /Ink highlighter
};

enum class InkStrokeKind : uint8_t
{
    Pen = 0,
    Highlighter = 1
};

// Straight (non-premultiplied) RGBA color in [0, 1].
struct InkColor
{
    float r = 0.1f;
    float g = 0.1f;
    float b = 0.1f;
    float a = 1.0f;
};

// Resolution-independent 72-DPI PDF page point.
// Origin (0, 0) is top-left of the page's visible CropBox/MediaBox (Y increases downward),
// matching MuPdfEngine's normalized display-list space.
struct InkPoint
{
    float xPt = 0.0f;
    float yPt = 0.0f;
    float pressure = 0.5f; // Normalized [0, 1]; 0.5 = nominal baseWidthPt
};

struct InkBounds
{
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;

    bool Empty() const noexcept
    {
        return maxX < minX || maxY < minY;
    }

    bool IntersectsExpanded(float x0, float y0, float x1, float y1, float pad) const noexcept
    {
        if (Empty())
        {
            return false;
        }
        return !(maxX + pad < x0 || minX - pad > x1 || maxY + pad < y0 || minY - pad > y1);
    }
};

struct InkStroke
{
    uint64_t id = 0;
    uint32_t pageIndex = 0;
    InkStrokeKind kind = InkStrokeKind::Pen;
    InkColor color{};
    float baseWidthPt = 2.0f;
    bool pressureSensitive = true;
    std::vector<InkPoint> points;
    InkBounds bounds{};

    // Effective half-width (radius) in 72-DPI PDF points for a sample's pressure.
    // At nominal pressure 0.5, returns baseWidthPt * 0.5f.
    float EffectiveRadiusPt(float pressure) const noexcept
    {
        const float halfBase = std::max(0.15f, baseWidthPt * 0.5f);
        if (!pressureSensitive || kind == InkStrokeKind::Highlighter)
        {
            return halfBase;
        }
        const float p = std::clamp(pressure, 0.0f, 1.0f);
        // Smooth pressure response: 0.35x at feather touch -> 1.0x at 0.5 -> 1.65x at full press.
        const float factor = 0.35f + 1.30f * p;
        return std::max(0.15f, halfBase * factor);
    }

    float MaxPossibleRadiusPt() const noexcept
    {
        return EffectiveRadiusPt(1.0f);
    }

    void RecomputeBounds() noexcept
    {
        if (points.empty())
        {
            bounds = InkBounds{ 1.0f, 1.0f, 0.0f, 0.0f };
            return;
        }

        float minX = std::numeric_limits<float>::max();
        float minY = std::numeric_limits<float>::max();
        float maxX = std::numeric_limits<float>::lowest();
        float maxY = std::numeric_limits<float>::lowest();

        for (const auto& pt : points)
        {
            const float r = EffectiveRadiusPt(pt.pressure);
            minX = std::min(minX, pt.xPt - r);
            minY = std::min(minY, pt.yPt - r);
            maxX = std::max(maxX, pt.xPt + r);
            maxY = std::max(maxY, pt.yPt + r);
        }

        bounds = InkBounds{ minX, minY, maxX, maxY };
    }

    std::string PdfAnnotName() const
    {
        return "brink-ink-" + std::to_string(id);
    }
};

struct InkToolSettings
{
    InkTool activeTool = InkTool::Pan;
    InkStrokeKind lastInkKind = InkStrokeKind::Pen; // Used when real stylus touches down in Pan mode

    InkColor penColor{ 0.10f, 0.10f, 0.12f, 1.0f };
    float penWidthPt = 2.0f;

    InkColor highlighterColor{ 1.0f, 0.91f, 0.22f, 0.50f };
    float highlighterWidthPt = 16.0f;

    float eraserRadiusPt = 10.0f;

    bool pressureSensitive = true;
    bool drawWithTouchOrMouse = false; // Default OFF: automatic palm rejection (touch always pans/zooms)
    bool usePrecisionEraser = false;   // Persists last chosen eraser mode across tool switches
    bool autoShape = false;            // Hold-to-snap freehand pen strokes to clean vector shapes
    HighlighterMode highlighterMode = HighlighterMode::SmartText;

    ShapeKind shapeKind = ShapeKind::Rectangle;
    InkColor shapeColor{ 0.11f, 0.36f, 1.00f, 1.0f };
    InkColor shapeFillColor{ 0.11f, 0.36f, 1.00f, 0.22f };
    bool shapeHasStroke = true;
    bool shapeHasFill = false;
    float shapeWidthPt = 2.0f;
};

} // namespace brink
