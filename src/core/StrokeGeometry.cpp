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
    if (std::abs(v) < 0.0005f) v = 0.0f;
    char buf[32]{};
    int len = std::snprintf(buf, sizeof(buf), "%.2f", v);
    if (len <= 0) return;
    while (len > 1 && buf[len - 1] == '0') --len;
    if (len > 1 && buf[len - 1] == '.') --len;
    out.append(buf, static_cast<size_t>(len));
}

void AppendPt(std::string& out, float x, float y, const char* suffix = " ")
{
    AppendFloat(out, x);
    out.push_back(' ');
    AppendFloat(out, y);
    out.append(suffix);
}

// Strictly CCW circle in right-handed (Y-up) coordinates using 4 cubic Beziers.
void AppendCcwCircle(std::string& out, float cx, float cy, float r)
{
    const float k = r * kCircleKappa;
    const float q[4][6] = {
        { cx + r, cy + k,  cx + k, cy + r,  cx,     cy + r },
        { cx - k, cy + r,  cx - r, cy + k,  cx - r, cy     },
        { cx - r, cy - k,  cx - k, cy - r,  cx,     cy - r },
        { cx + k, cy - r,  cx + r, cy - k,  cx + r, cy     },
    };
    AppendPt(out, cx + r, cy, " m ");
    for (int i = 0; i < 4; ++i)
    {
        AppendPt(out, q[i][0], q[i][1]);
        AppendPt(out, q[i][2], q[i][3]);
        AppendPt(out, q[i][4], q[i][5], i == 3 ? " c h\n" : " c ");
    }
}

void AppendCcwQuad(std::string& out, Vec2 a, Vec2 b, Vec2 c, Vec2 d)
{
    const float area2 =
        (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) +
        (c.x - a.x) * (d.y - a.y) - (c.y - a.y) * (d.x - a.x);
    if (area2 < 0.0f) std::swap(b, d);
    AppendPt(out, a.x, a.y, " m ");
    AppendPt(out, b.x, b.y, " l ");
    AppendPt(out, c.x, c.y, " l ");
    AppendPt(out, d.x, d.y, " l h\n");
}

} // namespace

std::vector<OutlineSample> SimplifyStrokeSamples(
    const InkStroke& stroke, float minDistPt, float maxRadiusDeltaPt)
{
    std::vector<OutlineSample> out;
    if (stroke.points.empty()) return out;
    out.reserve(stroke.points.size());
    const auto push = [&](const InkPoint& pt) { out.push_back({ pt.xPt, pt.yPt, stroke.EffectiveRadiusPt(pt.pressure) }); };

    push(stroke.points.front());
    if (stroke.points.size() == 1) return out;

    const float minDistSq = minDistPt * minDistPt;
    for (size_t i = 1; i + 1 < stroke.points.size(); ++i)
    {
        const auto& prev = out.back();
        const auto& cur = stroke.points[i];
        const float r = stroke.EffectiveRadiusPt(cur.pressure);
        const float dx = cur.xPt - prev.x, dy = cur.yPt - prev.y;
        if (dx * dx + dy * dy >= minDistSq || std::abs(r - prev.radius) >= maxRadiusDeltaPt)
            out.push_back({ cur.xPt, cur.yPt, r });
    }

    const auto& last = stroke.points.back();
    const float lastR = stroke.EffectiveRadiusPt(last.pressure);
    const float dx = last.xPt - out.back().x, dy = last.yPt - out.back().y;
    if (dx * dx + dy * dy > 1e-4f || std::abs(lastR - out.back().radius) > 1e-3f)
        out.push_back({ last.xPt, last.yPt, lastR });
    return out;
}

std::string BuildPdfVariableWidthPathOps(
    const InkStroke& stroke, const PointTransformFn& toTargetSpace, float radiusScale)
{
    const auto samples = SimplifyStrokeSamples(stroke);
    if (samples.empty()) return {};

    std::vector<OutlineSample> tr;
    tr.reserve(samples.size());
    for (const auto& s : samples)
    {
        const Vec2 p = toTargetSpace(s.x, s.y);
        tr.push_back({ p.x, p.y, std::max(0.1f, s.radius * radiusScale) });
    }

    std::string ops;
    ops.reserve(tr.size() * 140);
    AppendCcwCircle(ops, tr[0].x, tr[0].y, tr[0].radius);

    for (size_t i = 0; i + 1 < tr.size(); ++i)
    {
        const auto& a = tr[i];
        const auto& b = tr[i + 1];
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float dist = std::hypot(dx, dy);
        AppendCcwCircle(ops, b.x, b.y, b.radius);

        const float dr = a.radius - b.radius;
        if (dist <= 1e-4f || std::abs(dr) >= dist - 1e-4f) continue;

        const float ux = dx / dist, uy = dy / dist;
        const float vx = -uy, vy = ux;
        const float sinA = std::clamp(dr / dist, -0.9999f, 0.9999f);
        const float cosA = std::sqrt(std::max(0.0f, 1.0f - sinA * sinA));

        const Vec2 nL{ sinA * ux + cosA * vx, sinA * uy + cosA * vy };
        const Vec2 nR{ sinA * ux - cosA * vx, sinA * uy - cosA * vy };
        AppendCcwQuad(ops,
            { a.x + a.radius * nR.x, a.y + a.radius * nR.y },
            { b.x + b.radius * nR.x, b.y + b.radius * nR.y },
            { b.x + b.radius * nL.x, b.y + b.radius * nL.y },
            { a.x + a.radius * nL.x, a.y + a.radius * nL.y });
    }
    return ops;
}

} // namespace brink
