#pragma once

#include "InkTypes.h"

#include <functional>
#include <vector>

namespace brink
{

struct StrokeSplitResult
{
    bool modified = false;
    std::vector<InkStroke> pieces; // Empty if the entire stroke was erased
};

// Fast AABB-rejected capsule hit-test for Whole-Stroke Eraser.
// Tests whether the eraser capsule from (ax, ay) to (bx, by) with radius `eraserRadiusPt`
// intersects `stroke` in normalized 72-DPI PDF page coordinates.
bool HitTestStrokeCapsule(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt) noexcept;

// Precision Segment Eraser:
// Splits `stroke` wherever it intersects the eraser capsule (ax, ay) -> (bx, by)
// of radius `eraserRadiusPt`. Returns `modified == false` when untouched, or
// `modified == true` with 0, 1, or more independent vector sub-strokes with fresh IDs
// allocated via `allocateId()`.
StrokeSplitResult SplitStrokeByEraser(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt,
    const std::function<uint64_t()>& allocateId);

} // namespace brink
