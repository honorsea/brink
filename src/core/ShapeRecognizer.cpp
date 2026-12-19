#include "ShapeRecognizer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace brink
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;

float Dist(const InkPoint& a, const InkPoint& b) noexcept
{
    return std::hypot(b.xPt - a.xPt, b.yPt - a.yPt);
}

float PerpDist(const InkPoint& p, const InkPoint& a, const InkPoint& b) noexcept
{
    const float dx = b.xPt - a.xPt, dy = b.yPt - a.yPt;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) return Dist(p, a);
    return std::abs((p.xPt - a.xPt) * dy - (p.yPt - a.yPt) * dx) / len;
}

float DistToSeg(float px, float py, float ax, float ay, float bx, float by) noexcept
{
    const float abx = bx - ax, aby = by - ay;
    const float lenSq = abx * abx + aby * aby;
    if (lenSq < 1e-6f) return std::hypot(px - ax, py - ay);
    const float t = std::clamp(((px - ax) * abx + (py - ay) * aby) / lenSq, 0.0f, 1.0f);
    return std::hypot(px - (ax + t * abx), py - (ay + t * aby));
}

void SnapAngle(float& x1, float& y1, float x0, float y0) noexcept
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) return;
    const float ang = std::atan2(dy, dx);
    constexpr float kStep = kPi * 0.25f;
    constexpr float kSnapTol = kPi * (7.0f / 180.0f);
    const float snapped = std::round(ang / kStep) * kStep;
    if (std::abs(ang - snapped) <= kSnapTol)
    {
        x1 = x0 + std::cos(snapped) * len;
        y1 = y0 + std::sin(snapped) * len;
    }
}

} // namespace

std::optional<ShapeAnnot> RecognizeShape(
    uint32_t pageIndex,
    const std::vector<InkPoint>& pts,
    InkColor color,
    float strokeWidthPt) noexcept
{
    if (pts.size() < 4) return std::nullopt;

    float minX = std::numeric_limits<float>::max(), minY = minX;
    float maxX = std::numeric_limits<float>::lowest(), maxY = maxX;
    float arcLen = 0.0f;
    for (size_t i = 0; i < pts.size(); ++i)
    {
        minX = std::min(minX, pts[i].xPt); minY = std::min(minY, pts[i].yPt);
        maxX = std::max(maxX, pts[i].xPt); maxY = std::max(maxY, pts[i].yPt);
        if (i > 0) arcLen += Dist(pts[i - 1], pts[i]);
    }

    const float w = maxX - minX, h = maxY - minY;
    const float diag = std::hypot(w, h);
    if (diag < 12.0f || arcLen < 12.0f) return std::nullopt;

    ShapeAnnot out{};
    out.pageIndex = pageIndex;
    out.strokeColor = color;
    out.strokeWidthPt = std::max(1.0f, strokeWidthPt);

    const float endDist = Dist(pts.front(), pts.back());
    const float closeThresh = std::max(20.0f, 0.34f * diag);

    // 1. Open strokes -> Line or Arrow
    if (endDist >= closeThresh)
    {
        float maxDev = 0.0f;
        for (const auto& p : pts) maxDev = std::max(maxDev, PerpDist(p, pts.front(), pts.back()));
        if (maxDev <= std::max(5.0f, 0.085f * endDist) && (arcLen / endDist) < 1.18f)
        {
            out.kind = ShapeKind::Line;
            out.x0 = pts.front().xPt; out.y0 = pts.front().yPt;
            out.x1 = pts.back().xPt;  out.y1 = pts.back().yPt;
            SnapAngle(out.x1, out.y1, out.x0, out.y0);
            return out;
        }

        size_t tipIdx = 0;
        float maxDistFromStart = 0.0f;
        for (size_t i = 1; i < pts.size(); ++i)
        {
            const float d = Dist(pts.front(), pts[i]);
            if (d > maxDistFromStart) { maxDistFromStart = d; tipIdx = i; }
        }
        if (tipIdx >= 2 && tipIdx + 2 < pts.size() && maxDistFromStart >= 18.0f)
        {
            float shaftDev = 0.0f, shaftArc = 0.0f;
            for (size_t i = 1; i <= tipIdx; ++i)
            {
                shaftArc += Dist(pts[i - 1], pts[i]);
                shaftDev = std::max(shaftDev, PerpDist(pts[i], pts.front(), pts[tipIdx]));
            }
            const float tailArc = arcLen - shaftArc;
            const float backDist = Dist(pts[tipIdx], pts.back());
            if (shaftDev <= std::max(5.5f, 0.095f * maxDistFromStart) &&
                (shaftArc / maxDistFromStart) < 1.18f &&
                tailArc >= 6.0f && tailArc <= 0.65f * maxDistFromStart &&
                backDist >= 5.0f && Dist(pts.front(), pts.back()) < maxDistFromStart * 0.96f)
            {
                out.kind = ShapeKind::Arrow;
                out.x0 = pts.front().xPt; out.y0 = pts.front().yPt;
                out.x1 = pts[tipIdx].xPt; out.y1 = pts[tipIdx].yPt;
                SnapAngle(out.x1, out.y1, out.x0, out.y0);
                return out;
            }
        }
        return std::nullopt;
    }

    // 2. Closed strokes -> Triangle, Ellipse, Rectangle, or RoundedRect
    if (w < 8.0f || h < 8.0f) return std::nullopt;
    const float cx = 0.5f * (minX + maxX), cy = 0.5f * (minY + maxY);
    const float rx = 0.5f * w, ry = 0.5f * h;

    float sumEllipseErr = 0.0f, sumRectErr = 0.0f, sumTriErr = 0.0f;
    double signedArea2 = 0.0;
    float minCornerDist[4] = { 1e9f, 1e9f, 1e9f, 1e9f };
    const float invNorm = 1.0f / std::max(1.0f, std::min(w, h));

    for (size_t i = 0; i < pts.size(); ++i)
    {
        const float px = pts[i].xPt, py = pts[i].yPt;
        const float nx = (px - cx) / rx, ny = (py - cy) / ry;
        sumEllipseErr += std::abs(std::hypot(nx, ny) - 1.0f);
        sumRectErr += std::abs(std::max(std::abs(nx), std::abs(ny)) - 1.0f);

        // Distance to upright isosceles triangle inside bbox: (cx, minY) -> (maxX, maxY) -> (minX, maxY)
        const float dt = std::min({
            DistToSeg(px, py, cx, minY, maxX, maxY),
            DistToSeg(px, py, maxX, maxY, minX, maxY),
            DistToSeg(px, py, minX, maxY, cx, minY)
        }) * invNorm;
        sumTriErr += dt;

        minCornerDist[0] = std::min(minCornerDist[0], std::hypot(px - minX, py - minY) * invNorm);
        minCornerDist[1] = std::min(minCornerDist[1], std::hypot(px - maxX, py - minY) * invNorm);
        minCornerDist[2] = std::min(minCornerDist[2], std::hypot(px - maxX, py - maxY) * invNorm);
        minCornerDist[3] = std::min(minCornerDist[3], std::hypot(px - minX, py - maxY) * invNorm);

        const auto& next = pts[(i + 1) % pts.size()];
        signedArea2 += static_cast<double>(px) * next.yPt - static_cast<double>(next.xPt) * py;
    }

    const float n = static_cast<float>(pts.size());
    const float ellipseErr = sumEllipseErr / n;
    const float rectErr = sumRectErr / n;
    const float triErr = sumTriErr / n;
    const float areaRatio = static_cast<float>(std::abs(signedArea2) * 0.5 / (static_cast<double>(w) * h));
    if (areaRatio < 0.30f) return std::nullopt;

    out.x0 = minX; out.y0 = minY; out.x1 = maxX; out.y1 = maxY;

    // Triangle: areaRatio ~0.50 (allow 0.33..0.64) and fits triangle edges tighter than ellipse/rect.
    if (areaRatio >= 0.33f && areaRatio <= 0.64f && triErr < 0.14f && triErr < ellipseErr * 0.92f && triErr < rectErr * 0.92f)
    {
        out.kind = ShapeKind::Triangle;
        return out;
    }

    // Ellipse / Circle:
    if (areaRatio >= 0.58f && ellipseErr < 0.17f && ellipseErr <= rectErr * 0.95f)
    {
        if (std::abs(w - h) <= 0.15f * std::max(w, h))
        {
            const float half = 0.25f * (w + h);
            out.x0 = cx - half; out.x1 = cx + half;
            out.y0 = cy - half; out.y1 = cy + half;
        }
        out.kind = ShapeKind::Ellipse;
        return out;
    }

    // Rectangle vs RoundedRect: default sharp hand-drawn boxes to Rectangle!
    // Only classify as RoundedRect if ALL 4 corners stay smoothly inset from the bbox corners.
    if (rectErr < 0.22f && areaRatio >= 0.65f)
    {
        int roundedCorners = 0;
        for (int c = 0; c < 4; ++c) if (minCornerDist[c] > 0.17f) ++roundedCorners;
        out.kind = (roundedCorners == 4 && areaRatio < 0.86f) ? ShapeKind::RoundedRect : ShapeKind::Rectangle;
        return out;
    }

    return std::nullopt;
}

} // namespace brink
