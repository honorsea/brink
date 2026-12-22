#pragma once

#include "MarkupTypes.h"

#include <optional>
#include <vector>

namespace brink
{

// Gently snaps a line/arrow endpoint (x1, y1) around (x0, y0) to multiples of 45 degrees
// when within tolDeg degrees.
void SnapLineEndpointAngle(float& x1, float& y1, float x0, float y0, float tolDeg = 4.5f) noexcept;

// Fast geometric classifier for GoodNotes-style Hold-to-Snap Auto-Shape.
// Recognizes Line, Arrow, arbitrary Triangle (any orientation/angles), Ellipse, Rectangle, and RoundedRect.
std::optional<ShapeAnnot> RecognizeShape(
    uint32_t pageIndex,
    const std::vector<InkPoint>& points,
    InkColor color,
    float strokeWidthPt) noexcept;

} // namespace brink
