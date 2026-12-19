#include "StrokeSplitter.h"

#include <algorithm>
#include <cmath>

namespace brink
{

float PointToSegmentDistSq(float px, float py, float ax, float ay, float bx, float by) noexcept
{
    const float abx = bx - ax, aby = by - ay;
    const float apx = px - ax, apy = py - ay;
    const float abLenSq = abx * abx + aby * aby;
    if (abLenSq <= 1e-8f) return apx * apx + apy * apy;
    const float t = std::clamp((apx * abx + apy * aby) / abLenSq, 0.0f, 1.0f);
    const float dx = px - (ax + t * abx), dy = py - (ay + t * aby);
    return dx * dx + dy * dy;
}

namespace
{

// Ericson 5.1.9: parameter s in [0,1] on P0->P1 minimizing distance to segment A->B.
float ClosestParamOnSeg1(float p0x, float p0y, float p1x, float p1y, float ax, float ay, float bx, float by) noexcept
{
    const float d1x = p1x - p0x, d1y = p1y - p0y;
    const float d2x = bx - ax, d2y = by - ay;
    const float rx = p0x - ax, ry = p0y - ay;
    const float a = d1x * d1x + d1y * d1y;
    const float e = d2x * d2x + d2y * d2y;
    constexpr float kEps = 1e-8f;
    if (a <= kEps) return 0.0f;
    const float c = d1x * rx + d1y * ry;
    if (e <= kEps) return std::clamp(-c / a, 0.0f, 1.0f);
    const float b = d1x * d2x + d1y * d2y;
    const float f = d2x * rx + d2y * ry;
    const float denom = a * e - b * b;
    float s = (denom > kEps) ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
    const float t = (b * s + f) / e;
    if (t < 0.0f) return std::clamp(-c / a, 0.0f, 1.0f);
    if (t > 1.0f) return std::clamp((b - c) / a, 0.0f, 1.0f);
    return s;
}

InkPoint LerpPt(const InkPoint& a, const InkPoint& b, float t) noexcept
{
    return { a.xPt + (b.xPt - a.xPt) * t, a.yPt + (b.yPt - a.yPt) * t, a.pressure + (b.pressure - a.pressure) * t };
}

float PtDistSq(const InkPoint& a, const InkPoint& b) noexcept
{
    const float dx = b.xPt - a.xPt, dy = b.yPt - a.yPt;
    return dx * dx + dy * dy;
}

bool AabbIntersectsCapsule(const InkStroke& s, float ax, float ay, float bx, float by, float r) noexcept
{
    return !s.points.empty() && s.bounds.IntersectsExpanded(std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by), r);
}

bool SingleDotHit(const InkStroke& s, float ax, float ay, float bx, float by, float r) noexcept
{
    const auto& p = s.points[0];
    const float thresh = r + s.EffectiveRadiusPt(p.pressure);
    return PointToSegmentDistSq(p.xPt, p.yPt, ax, ay, bx, by) <= thresh * thresh;
}

template <typename Fn>
float Bisect(float lo, float hi, bool keepLo, const Fn& predLo) noexcept
{
    for (int i = 0; i < 14; ++i)
    {
        const float mid = 0.5f * (lo + hi);
        if (predLo(mid)) lo = mid; else hi = mid;
    }
    return keepLo ? lo : hi;
}

} // namespace

bool HitTestStrokeCapsule(
    const InkStroke& stroke, float ax, float ay, float bx, float by, float eraserRadiusPt) noexcept
{
    if (!AabbIntersectsCapsule(stroke, ax, ay, bx, by, eraserRadiusPt)) return false;
    if (stroke.points.size() == 1) return SingleDotHit(stroke, ax, ay, bx, by, eraserRadiusPt);

    for (size_t i = 0; i + 1 < stroke.points.size(); ++i)
    {
        const auto& p0 = stroke.points[i], & p1 = stroke.points[i + 1];
        const float thresh = eraserRadiusPt + 0.5f * (stroke.EffectiveRadiusPt(p0.pressure) + stroke.EffectiveRadiusPt(p1.pressure));
        const float tMin = ClosestParamOnSeg1(p0.xPt, p0.yPt, p1.xPt, p1.yPt, ax, ay, bx, by);
        if (PointToSegmentDistSq(p0.xPt + (p1.xPt - p0.xPt) * tMin, p0.yPt + (p1.yPt - p0.yPt) * tMin, ax, ay, bx, by) <= thresh * thresh)
            return true;
    }
    return false;
}

StrokeSplitResult SplitStrokeByEraser(
    const InkStroke& stroke, float ax, float ay, float bx, float by,
    float eraserRadiusPt, const std::function<uint64_t()>& allocateId)
{
    StrokeSplitResult result{};
    if (!AabbIntersectsCapsule(stroke, ax, ay, bx, by, eraserRadiusPt)) return result;
    if (stroke.points.size() == 1)
    {
        result.modified = SingleDotHit(stroke, ax, ay, bx, by, eraserRadiusPt);
        return result;
    }

    std::vector<std::vector<InkPoint>> rawPieces;
    std::vector<InkPoint> cur;
    bool anyErased = false;
    auto flush = [&]() { if (cur.size() >= 2) rawPieces.push_back(std::move(cur)); cur.clear(); };
    auto push = [&](const InkPoint& pt) { if (cur.empty() || PtDistSq(cur.back(), pt) > 1e-4f) cur.push_back(pt); };

    constexpr float kEps = 1e-4f;
    for (size_t i = 0; i + 1 < stroke.points.size(); ++i)
    {
        const auto& p0 = stroke.points[i], & p1 = stroke.points[i + 1];
        const float thresh = eraserRadiusPt + 0.5f * (stroke.EffectiveRadiusPt(p0.pressure) + stroke.EffectiveRadiusPt(p1.pressure));
        const float threshSq = thresh * thresh;
        auto distSqAt = [&](float t) noexcept {
            return PointToSegmentDistSq(p0.xPt + (p1.xPt - p0.xPt) * t, p0.yPt + (p1.yPt - p0.yPt) * t, ax, ay, bx, by);
        };

        const float tMin = ClosestParamOnSeg1(p0.xPt, p0.yPt, p1.xPt, p1.yPt, ax, ay, bx, by);
        if (distSqAt(tMin) > threshSq) { push(p0); push(p1); continue; }

        anyErased = true;
        const float tEnter = (distSqAt(0.0f) > threshSq)
            ? Bisect(0.0f, tMin, true, [&](float m) { return distSqAt(m) > threshSq; }) : 0.0f;
        const float tExit = (distSqAt(1.0f) > threshSq)
            ? Bisect(tMin, 1.0f, false, [&](float m) { return distSqAt(m) <= threshSq; }) : 1.0f;

        if (tEnter > kEps) { push(p0); push(LerpPt(p0, p1, tEnter)); }
        flush();
        if (tExit < 1.0f - kEps) { push(LerpPt(p0, p1, tExit)); push(p1); }
    }
    flush();

    if (!anyErased) return result;
    result.modified = true;
    result.pieces.reserve(rawPieces.size());
    for (auto& pts : rawPieces)
    {
        float len = 0.0f;
        for (size_t k = 0; k + 1 < pts.size(); ++k) len += std::sqrt(PtDistSq(pts[k], pts[k + 1]));
        if (len < 0.25f) continue;

        InkStroke piece = stroke;
        piece.id = allocateId ? allocateId() : 0;
        piece.points = std::move(pts);
        piece.RecomputeBounds();
        result.pieces.push_back(std::move(piece));
    }
    return result;
}

} // namespace brink
