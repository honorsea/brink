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

float PointToSegmentDistSq(float px, float py, float ax, float ay, float bx, float by) noexcept;

bool HitTestStrokeCapsule(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt) noexcept;

StrokeSplitResult SplitStrokeByEraser(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt,
    const std::function<uint64_t()>& allocateId);

} // namespace brink
