#include "StrokeGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace brink
{

namespace
{

constexpr float kCircleKappa = 0.5522847498f; // (4/3) * tan(pi/8)

void AppendFloat(std::string& out, float v)
{
    if (std::abs(v) < 0.0005f)
    {
        v = 0.0f;
    }
    char buf[32]{};
    int len = std::snprintf(buf, sizeof(buf), "%.2f", v);
    if (len > 0)
    {
        // Trim trailing zeros after decimal point to keep PDF streams compact.
        while (len > 1 && buf[len - 1] == '0')
        {
            --len;
        }
        if (len > 1 && buf[len - 1] == '.')
        {
            --len;
        }
        out.append(buf, static_cast<size_t>(len));
    }
}

void AppendPoint(std::string& out, float x, float y)
{
    AppendFloat(out, x);
    out.push_back(' ');
    AppendFloat(out, y);
}

// Appends a strictly CCW circle in right-handed (Y-up) coordinates using 4 cubic Beziers.
void AppendCcwCircle(std::string& out, float cx, float cy, float r)
{
    const float k = r * kCircleKappa;
    // Start at (cx + r, cy), go CCW: top -> left -> bottom -> right.
    AppendPoint(out, cx + r, cy);
    out.append(" m ");

    AppendPoint(out, cx + r, cy + k);
    out.push_back(' ');
    AppendPoint(out, cx + k, cy + r);
    out.push_back(' ');
    AppendPoint(out, cx, cy + r);
    out.append(" c ");

    AppendPoint(out, cx - k, cy + r);
    out.push_back(' ');
    AppendPoint(out, cx - r, cy + k);
    out.push_back(' ');
    AppendPoint(out, cx - r, cy);
    out.append(" c ");

    AppendPoint(out, cx - r, cy - k);
    out.push_back(' ');
    AppendPoint(out, cx - k, cy - r);
    out.push_back(' ');
    AppendPoint(out, cx, cy - r);
    out.append(" c ");

    AppendPoint(out, cx + k, cy - r);
    out.push_back(' ');
    AppendPoint(out, cx + r, cy - k);
    out.push_back(' ');
    AppendPoint(out, cx + r, cy);
    out.append(" c h\n");
}

// Appends a strictly CCW convex quad in right-handed (Y-up) coordinates.
void AppendCcwQuad(std::string& out, Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    // Verify positive signed area (CCW); reverse if needed.
    const float area2 =
        (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) +
        (c.x - a.x) * (d.y - a.y) - (c.y - a.y) * (d.x - a.x);

    if (area2 < 0.0f)
    {
        std::swap(b, d);
    }

    AppendPoint(out, a.x, a.y);
    out.append(" m ");
    AppendPoint(out, b.x, b.y);
    out.append(" l ");
    AppendPoint(out, c.x, c.y);
    out.append(" l ");
    AppendPoint(out, d.x, d.y);
    out.append(" l h\n");
}

} // namespace

std::vector<OutlineSample> SimplifyStrokeSamples(
    const InkStroke& stroke,
    float minDistPt,
    float maxRadiusDeltaPt)
{
    std::vector<OutlineSample> out;
    if (stroke.points.empty())
    {
        return out;
    }

    out.reserve(stroke.points.size());
    const auto pushIdx = [&](size_t idx)
    {
        const auto& pt = stroke.points[idx];
        out.push_back(OutlineSample{ pt.xPt, pt.yPt, stroke.EffectiveRadiusPt(pt.pressure) });
    };

    pushIdx(0);
    if (stroke.points.size() == 1)
    {
        return out;
    }

    const float minDistSq = minDistPt * minDistPt;
    for (size_t i = 1; i + 1 < stroke.points.size(); ++i)
    {
        const auto& prev = out.back();
        const auto& cur = stroke.points[i];
        const float r = stroke.EffectiveRadiusPt(cur.pressure);
        const float dx = cur.xPt - prev.x;
        const float dy = cur.yPt - prev.y;
        const float distSq = dx * dx + dy * dy;
        const float dr = std::abs(r - prev.radius);

        if (distSq >= minDistSq || dr >= maxRadiusDeltaPt)
        {
            out.push_back(OutlineSample{ cur.xPt, cur.yPt, r });
        }
    }

    // Always preserve the exact final endpoint.
    const auto& lastPt = stroke.points.back();
    const float lastR = stroke.EffectiveRadiusPt(lastPt.pressure);
    const float dx = lastPt.xPt - out.back().x;
    const float dy = lastPt.yPt - out.back().y;
    if (dx * dx + dy * dy > 1e-4f || std::abs(lastR - out.back().radius) > 1e-3f)
    {
        out.push_back(OutlineSample{ lastPt.xPt, lastPt.yPt, lastR });
    }

    return out;
}

std::string BuildPdfVariableWidthPathOps(
    const InkStroke& stroke,
    const PointTransformFn& toTargetSpace,
    float radiusScale)
{
    const auto samples = SimplifyStrokeSamples(stroke);
    if (samples.empty())
    {
        return {};
    }

    std::vector<OutlineSample> transformed;
    transformed.reserve(samples.size());
    for (const auto& s : samples)
    {
        const Vec2 p = toTargetSpace(s.x, s.y);
        transformed.push_back(OutlineSample{ p.x, p.y, std::max(0.1f, s.radius * radiusScale) });
    }

    std::string ops;
    ops.reserve(transformed.size() * 140);

    // Emit the start cap circle.
    AppendCcwCircle(ops, transformed[0].x, transformed[0].y, transformed[0].radius);

    for (size_t i = 0; i + 1 < transformed.size(); ++i)
    {
        const auto& a = transformed[i];
        const auto& b = transformed[i + 1];

        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float dist = std::hypot(dx, dy);

        // Always emit the endpoint circle at b (joins + endcap).
        AppendCcwCircle(ops, b.x, b.y, b.radius);

        if (dist <= 1e-4f)
        {
            continue;
        }

        // If one circle encloses the other, no outer tangent quad exists.
        const float dr = a.radius - b.radius;
        if (std::abs(dr) >= dist - 1e-4f)
        {
            continue;
        }

        const float ux = dx / dist;
        const float uy = dy / dist;
        const float vx = -uy;
        const float vy = ux;

        const float sinA = std::clamp(dr / dist, -0.9999f, 0.9999f);
        const float cosA = std::sqrt(std::max(0.0f, 1.0f - sinA * sinA));

        const Vec2 nL{ sinA * ux + cosA * vx, sinA * uy + cosA * vy };
        const Vec2 nR{ sinA * ux - cosA * vx, sinA * uy - cosA * vy };

        const Vec2 r0{ a.x + a.radius * nR.x, a.y + a.radius * nR.y };
        const Vec2 r1{ b.x + b.radius * nR.x, b.y + b.radius * nR.y };
        const Vec2 l1{ b.x + b.radius * nL.x, b.y + b.radius * nL.y };
        const Vec2 l0{ a.x + a.radius * nL.x, a.y + a.radius * nL.y };

        AppendCcwQuad(ops, r0, r1, l1, l0);
    }

    return ops;
}

} // namespace brink
