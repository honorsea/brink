#pragma once

#include "MarkupTypes.h"

#include <optional>
#include <vector>

namespace brink
{

// Fast O(N) geometric classifier for GoodNotes-style Hold-to-Snap Auto-Shape.
// Recognizes Line (with 0/45/90-deg snapping), Arrow, Ellipse, Rectangle, and RoundedRect.
std::optional<ShapeAnnot> RecognizeShape(
    uint32_t pageIndex,
    const std::vector<InkPoint>& points,
    InkColor color,
    float strokeWidthPt) noexcept;

} // namespace brink
