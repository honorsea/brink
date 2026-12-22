#include "ShapeRecognizer.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace brink
{

namespace
{

constexpr float kPi = 3.14159265358979323846f;

struct Pt2 { float x = 0.0f, y = 0.0f; };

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

float Cross(const Pt2& o, const Pt2& a, const Pt2& b) noexcept
{
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

// Andrew's monotone chain 2D convex hull (CCW order, no duplicate endpoints).
std::vector<Pt2> ConvexHull(const std::vector<InkPoint>& pts)
{
    std::vector<Pt2> s;
    s.reserve(pts.size());
    for (const auto& p : pts) s.push_back({ p.xPt, p.yPt });
    std::sort(s.begin(), s.end(), [](const Pt2& a, const Pt2& b) {
        return (a.x != b.x) ? (a.x < b.x) : (a.y < b.y);
    });
    std::vector<Pt2> h;
    h.reserve(s.size() * 2);
    for (const auto& p : s)
    {
        while (h.size() >= 2 && Cross(h[h.size() - 2], h.back(), p) <= 0.0f) h.pop_back();
        h.push_back(p);
    }
    const size_t lower = h.size() + 1;
    for (size_t i = s.size(); i-- > 0; )
    {
        while (h.size() >= lower && Cross(h[h.size() - 2], h.back(), s[i]) <= 0.0f) h.pop_back();
        h.push_back(s[i]);
    }
    if (!h.empty()) h.pop_back();
    return h;
}

float PolygonArea(const std::vector<Pt2>& poly) noexcept
{
    if (poly.size() < 3) return 0.0f;
    double a2 = 0.0;
    for (size_t i = 0; i < poly.size(); ++i)
    {
        const auto& p = poly[i];
        const auto& q = poly[(i + 1) % poly.size()];
        a2 += static_cast<double>(p.x) * q.y - static_cast<double>(q.x) * p.y;
    }
    return static_cast<float>(std::abs(a2) * 0.5);
}

// Finds the maximum-area triangle inscribed in convex hull (O(H^2) rotating calipers).
bool FindMaxInscribedTriangle(const std::vector<Pt2>& hull, Pt2& v0, Pt2& v1, Pt2& v2, float& outArea) noexcept
{
    const size_t m = hull.size();
    if (m < 3) return false;
    float bestArea2 = 0.0f;
    for (size_t i = 0; i < m; ++i)
    {
        size_t k = (i + 2) % m;
        for (size_t j = (i + 1) % m; j != i; j = (j + 1) % m)
        {
            while (true)
            {
                const size_t nk = (k + 1) % m;
                if (nk == i) break;
                const float cur = std::abs(Cross(hull[i], hull[j], hull[k]));
                const float nxt = std::abs(Cross(hull[i], hull[j], hull[nk]));
                if (nxt > cur) k = nk;
                else break;
            }
            const float a2 = std::abs(Cross(hull[i], hull[j], hull[k]));
            if (a2 > bestArea2)
            {
                bestArea2 = a2;
                v0 = hull[i]; v1 = hull[j]; v2 = hull[k];
            }
        }
    }
    outArea = bestArea2 * 0.5f;
    return outArea > 1.0f;
}

} // namespace

void SnapLineEndpointAngle(float& x1, float& y1, float x0, float y0, float tolDeg) noexcept
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) return;
    const float ang = std::atan2(dy, dx);
    constexpr float kStep = kPi * 0.25f;
    const float snapTol = kPi * (tolDeg / 180.0f);
    const float snapped = std::round(ang / kStep) * kStep;
    if (std::abs(ang - snapped) <= snapTol)
    {
        x1 = x0 + std::cos(snapped) * len;
        y1 = y0 + std::sin(snapped) * len;
    }
}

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
            SnapLineEndpointAngle(out.x1, out.y1, out.x0, out.y0, 6.0f);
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
                SnapLineEndpointAngle(out.x1, out.y1, out.x0, out.y0, 6.0f);
                return out;
            }
        }
        return std::nullopt;
    }

    // 2. Closed strokes -> arbitrary Triangle, Ellipse, Rectangle, or RoundedRect
    if (w < 8.0f || h < 8.0f) return std::nullopt;
    const float cx = 0.5f * (minX + maxX), cy = 0.5f * (minY + maxY);
    const float rx = 0.5f * w, ry = 0.5f * h;

    // 2a. Arbitrary triangle via convex hull + maximum inscribed triangle.
    // Mathematical invariant: maxTriArea / hullArea ~= 1.0 for any triangle (any orientation/angles),
    // vs 0.50 for rectangles and 0.413 for ellipses!
    const auto hull = ConvexHull(pts);
    const float hullArea = PolygonArea(hull);
    Pt2 tv0{}, tv1{}, tv2{};
    float maxTriArea = 0.0f;
    if (hullArea > 16.0f && FindMaxInscribedTriangle(hull, tv0, tv1, tv2, maxTriArea))
    {
        const float triHullRatio = maxTriArea / hullArea;
        if (triHullRatio >= 0.78f)
        {
            float sumTriDist = 0.0f;
            for (const auto& p : pts)
            {
                const float dt = std::min({
                    DistToSeg(p.xPt, p.yPt, tv0.x, tv0.y, tv1.x, tv1.y),
                    DistToSeg(p.xPt, p.yPt, tv1.x, tv1.y, tv2.x, tv2.y),
                    DistToSeg(p.xPt, p.yPt, tv2.x, tv2.y, tv0.x, tv0.y)
                });
                sumTriDist += dt;
            }
            const float meanTriErr = (sumTriDist / static_cast<float>(pts.size())) / diag;
            if (meanTriErr < 0.075f)
            {
                out.kind = ShapeKind::Triangle;
                out.hasCustomTriangle = true;
                out.x0 = tv0.x; out.y0 = tv0.y;
                out.x1 = tv1.x; out.y1 = tv1.y;
                out.x2 = tv2.x; out.y2 = tv2.y;
                return out;
            }
        }
    }

    // 2b. Ellipse vs Rectangle / RoundedRect
    float sumEllipseErr = 0.0f, sumRectErr = 0.0f;
    double signedArea2 = 0.0;
    float minCornerDist[4] = { 1e9f, 1e9f, 1e9f, 1e9f };
    const float invNorm = 1.0f / std::max(1.0f, std::min(w, h));

    for (size_t i = 0; i < pts.size(); ++i)
    {
        const float px = pts[i].xPt, py = pts[i].yPt;
        const float nx = (px - cx) / rx, ny = (py - cy) / ry;
        sumEllipseErr += std::abs(std::hypot(nx, ny) - 1.0f);
        sumRectErr += std::abs(std::max(std::abs(nx), std::abs(ny)) - 1.0f);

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
    const float areaRatio = static_cast<float>(std::abs(signedArea2) * 0.5 / (static_cast<double>(w) * h));
    if (areaRatio < 0.30f) return std::nullopt;

    out.x0 = minX; out.y0 = minY; out.x1 = maxX; out.y1 = maxY;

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
