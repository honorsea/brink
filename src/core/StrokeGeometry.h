#pragma once

#include "InkTypes.h"

#include <functional>
#include <string>
#include <vector>

namespace brink
{

struct Vec2
{
    float x = 0.0f;
    float y = 0.0f;
};

struct OutlineSample
{
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.5f;
};

// Transforms a normalized 72-DPI page point (top-left origin, Y down) into target space
// (e.g., local PDF Form XObject space with Y up).
using PointTransformFn = std::function<Vec2(float xNormPt, float yNormPt)>;

// Lightly simplifies dense 240Hz ink samples while preserving curve shape and pressure changes.
std::vector<OutlineSample> SimplifyStrokeSamples(
    const InkStroke& stroke,
    float minDistPt = 0.35f,
    float maxRadiusDeltaPt = 0.15f);

// Emits PDF path construction commands (`m`, `l`, `c`, `h`) representing the exact
// variable-width round-nib envelope (all subpaths wound CCW in target space so a single
// `f` non-zero winding fill produces a seamless, spike-free, double-alpha-free union).
// Returns empty string if the stroke has no points.
std::string BuildPdfVariableWidthPathOps(
    const InkStroke& stroke,
    const PointTransformFn& toTargetSpace,
    float radiusScale = 1.0f);

} // namespace brink
