#include "StrokeSplitter.h"

#include <algorithm>
#include <cmath>

namespace brink
{

namespace
{

float PointToSegmentDistSq(float px, float py, float ax, float ay, float bx, float by) noexcept
{
    const float abx = bx - ax;
    const float aby = by - ay;
    const float apx = px - ax;
    const float apy = py - ay;
    const float abLenSq = abx * abx + aby * aby;
    if (abLenSq <= 1e-8f)
    {
        return apx * apx + apy * apy;
    }
    const float t = std::clamp((apx * abx + apy * aby) / abLenSq, 0.0f, 1.0f);
    const float cx = ax + t * abx;
    const float cy = ay + t * aby;
    const float dx = px - cx;
    const float dy = py - cy;
    return dx * dx + dy * dy;
}

// Closed-form parameter t in [0, 1] on segment P0->P1 minimizing distance to segment A->B.
// (Ericson, Real-Time Collision Detection, 5.1.9)
float ClosestParameterOnSegment1(
    float p0x, float p0y, float p1x, float p1y,
    float ax, float ay, float bx, float by) noexcept
{
    const float d1x = p1x - p0x;
    const float d1y = p1y - p0y;
    const float d2x = bx - ax;
    const float d2y = by - ay;
    const float rx = p0x - ax;
    const float ry = p0y - ay;

    const float a = d1x * d1x + d1y * d1y;
    const float e = d2x * d2x + d2y * d2y;
    const float f = d2x * rx + d2y * ry;

    constexpr float kEps = 1e-8f;
    if (a <= kEps)
    {
        return 0.0f;
    }

    const float c = d1x * rx + d1y * ry;
    if (e <= kEps)
    {
        return std::clamp(-c / a, 0.0f, 1.0f);
    }

    const float b = d1x * d2x + d1y * d2y;
    const float denom = a * e - b * b;

    float s = 0.0f;
    float t = 0.0f;

    if (denom > kEps)
    {
        s = std::clamp((b * f - c * e) / denom, 0.0f, 1.0f);
    }
    else
    {
        s = 0.0f;
    }

    t = (b * s + f) / e;
    if (t < 0.0f)
    {
        t = 0.0f;
        s = std::clamp(-c / a, 0.0f, 1.0f);
    }
    else if (t > 1.0f)
    {
        t = 1.0f;
        s = std::clamp((b - c) / a, 0.0f, 1.0f);
    }

    return s;
}

InkPoint LerpPoint(const InkPoint& a, const InkPoint& b, float t) noexcept
{
    return InkPoint{
        a.xPt + (b.xPt - a.xPt) * t,
        a.yPt + (b.yPt - a.yPt) * t,
        a.pressure + (b.pressure - a.pressure) * t
    };
}

float PointsDistSq(const InkPoint& a, const InkPoint& b) noexcept
{
    const float dx = b.xPt - a.xPt;
    const float dy = b.yPt - a.yPt;
    return dx * dx + dy * dy;
}

} // namespace

bool HitTestStrokeCapsule(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt) noexcept
{
    if (stroke.points.empty())
    {
        return false;
    }

    const float ex0 = std::min(ax, bx);
    const float ey0 = std::min(ay, by);
    const float ex1 = std::max(ax, bx);
    const float ey1 = std::max(ay, by);

    // Fast AABB rejection (stroke.bounds already includes stroke radius).
    if (!stroke.bounds.IntersectsExpanded(ex0, ey0, ex1, ey1, eraserRadiusPt))
    {
        return false;
    }

    if (stroke.points.size() == 1)
    {
        const auto& p = stroke.points[0];
        const float thresh = eraserRadiusPt + stroke.EffectiveRadiusPt(p.pressure);
        return PointToSegmentDistSq(p.xPt, p.yPt, ax, ay, bx, by) <= thresh * thresh;
    }

    for (size_t i = 0; i + 1 < stroke.points.size(); ++i)
    {
        const auto& p0 = stroke.points[i];
        const auto& p1 = stroke.points[i + 1];
        const float avgR = 0.5f * (stroke.EffectiveRadiusPt(p0.pressure) + stroke.EffectiveRadiusPt(p1.pressure));
        const float thresh = eraserRadiusPt + avgR;
        const float tMin = ClosestParameterOnSegment1(p0.xPt, p0.yPt, p1.xPt, p1.yPt, ax, ay, bx, by);
        const float qx = p0.xPt + (p1.xPt - p0.xPt) * tMin;
        const float qy = p0.yPt + (p1.yPt - p0.yPt) * tMin;
        if (PointToSegmentDistSq(qx, qy, ax, ay, bx, by) <= thresh * thresh)
        {
            return true;
        }
    }

    return false;
}

StrokeSplitResult SplitStrokeByEraser(
    const InkStroke& stroke,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt,
    const std::function<uint64_t()>& allocateId)
{
    StrokeSplitResult result{};
    if (stroke.points.empty())
    {
        return result;
    }

    const float ex0 = std::min(ax, bx);
    const float ey0 = std::min(ay, by);
    const float ex1 = std::max(ax, bx);
    const float ey1 = std::max(ay, by);

    // Fast AABB rejection.
    if (!stroke.bounds.IntersectsExpanded(ex0, ey0, ex1, ey1, eraserRadiusPt))
    {
        return result;
    }

    // Single-point dot stroke: either completely erased or untouched.
    if (stroke.points.size() == 1)
    {
        const auto& p = stroke.points[0];
        const float thresh = eraserRadiusPt + stroke.EffectiveRadiusPt(p.pressure);
        if (PointToSegmentDistSq(p.xPt, p.yPt, ax, ay, bx, by) <= thresh * thresh)
        {
            result.modified = true;
            // result.pieces stays empty -> dot erased.
        }
        return result;
    }

    std::vector<std::vector<InkPoint>> rawPieces;
    std::vector<InkPoint> current;
    bool anyErased = false;

    auto flushCurrent = [&]()
    {
        if (current.size() >= 2)
        {
            rawPieces.push_back(std::move(current));
        }
        current.clear();
    };

    auto pushPointDedup = [&](const InkPoint& pt)
    {
        if (current.empty() || PointsDistSq(current.back(), pt) > 1e-4f)
        {
            current.push_back(pt);
        }
    };

    constexpr float kParamEps = 1e-4f;

    for (size_t i = 0; i + 1 < stroke.points.size(); ++i)
    {
        const auto& p0 = stroke.points[i];
        const auto& p1 = stroke.points[i + 1];
        const float avgR = 0.5f * (stroke.EffectiveRadiusPt(p0.pressure) + stroke.EffectiveRadiusPt(p1.pressure));
        const float thresh = eraserRadiusPt + avgR;
        const float threshSq = thresh * thresh;

        auto distSqAt = [&](float t) noexcept -> float
        {
            const float qx = p0.xPt + (p1.xPt - p0.xPt) * t;
            const float qy = p0.yPt + (p1.yPt - p0.yPt) * t;
            return PointToSegmentDistSq(qx, qy, ax, ay, bx, by);
        };

        const float tMin = ClosestParameterOnSegment1(p0.xPt, p0.yPt, p1.xPt, p1.yPt, ax, ay, bx, by);
        const float dMinSq = distSqAt(tMin);

        if (dMinSq > threshSq)
        {
            // Entire segment is outside the eraser capsule.
            pushPointDedup(p0);
            pushPointDedup(p1);
            continue;
        }

        // Segment intersects the eraser capsule on a convex sub-interval [tEnter, tExit].
        anyErased = true;

        float tEnter = 0.0f;
        if (distSqAt(0.0f) > threshSq)
        {
            float lo = 0.0f;
            float hi = tMin;
            for (int iter = 0; iter < 14; ++iter)
            {
                const float mid = 0.5f * (lo + hi);
                if (distSqAt(mid) > threshSq)
                {
                    lo = mid;
                }
                else
                {
                    hi = mid;
                }
            }
            tEnter = lo;
        }

        float tExit = 1.0f;
        if (distSqAt(1.0f) > threshSq)
        {
            float lo = tMin;
            float hi = 1.0f;
            for (int iter = 0; iter < 14; ++iter)
            {
                const float mid = 0.5f * (lo + hi);
                if (distSqAt(mid) <= threshSq)
                {
                    lo = mid;
                }
                else
                {
                    hi = mid;
                }
            }
            tExit = hi;
        }

        // Keep prefix [0, tEnter] if non-trivial.
        if (tEnter > kParamEps)
        {
            pushPointDedup(p0);
            pushPointDedup(LerpPoint(p0, p1, tEnter));
        }

        // Break the polyline across the erased gap.
        flushCurrent();

        // Start suffix [tExit, 1] if non-trivial.
        if (tExit < 1.0f - kParamEps)
        {
            pushPointDedup(LerpPoint(p0, p1, tExit));
            pushPointDedup(p1);
        }
    }

    flushCurrent();

    if (!anyErased)
    {
        return result;
    }

    result.modified = true;
    result.pieces.reserve(rawPieces.size());
    for (auto& pts : rawPieces)
    {
        // Drop micro-sliver artifacts shorter than 0.25 pt total length.
        float totalLen = 0.0f;
        for (size_t k = 0; k + 1 < pts.size(); ++k)
        {
            totalLen += std::sqrt(PointsDistSq(pts[k], pts[k + 1]));
        }
        if (totalLen < 0.25f)
        {
            continue;
        }

        InkStroke piece{};
        piece.id = allocateId ? allocateId() : 0;
        piece.pageIndex = stroke.pageIndex;
        piece.kind = stroke.kind;
        piece.color = stroke.color;
        piece.baseWidthPt = stroke.baseWidthPt;
        piece.pressureSensitive = stroke.pressureSensitive;
        piece.points = std::move(pts);
        piece.RecomputeBounds();
        result.pieces.push_back(std::move(piece));
    }

    return result;
}

} // namespace brink
