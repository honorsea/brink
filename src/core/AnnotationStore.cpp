#include "AnnotationStore.h"

#include <algorithm>
#include <cmath>

namespace brink
{

namespace
{

bool SegmentHitsRect(float ax, float ay, float bx, float by, const PdfRect& r, float pad) noexcept
{
    if (std::max(ax, bx) + pad < r.x0 || std::min(ax, bx) - pad > r.x1 ||
        std::max(ay, by) + pad < r.y0 || std::min(ay, by) - pad > r.y1)
        return false;
    return r.Contains(ax, ay, pad) || r.Contains(bx, by, pad) || r.Contains((ax + bx) * 0.5f, (ay + by) * 0.5f, pad);
}

bool SegmentsWithinRadius(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy, float r) noexcept
{
    if (std::max(ax, bx) + r < std::min(cx, dx) || std::min(ax, bx) - r > std::max(cx, dx) ||
        std::max(ay, by) + r < std::min(cy, dy) || std::min(ay, by) - r > std::max(cy, dy))
        return false;
    const float rSq = r * r;
    if (PointToSegmentDistSq(ax, ay, cx, cy, dx, dy) <= rSq ||
        PointToSegmentDistSq(bx, by, cx, cy, dx, dy) <= rSq ||
        PointToSegmentDistSq(cx, cy, ax, ay, bx, by) <= rSq ||
        PointToSegmentDistSq(dx, dy, ax, ay, bx, by) <= rSq)
        return true;
    auto cross = [](float x1, float y1, float x2, float y2) noexcept { return x1 * y2 - y1 * x2; };
    const float d1 = cross(bx - ax, by - ay, cx - ax, cy - ay);
    const float d2 = cross(bx - ax, by - ay, dx - ax, dy - ay);
    const float d3 = cross(dx - cx, dy - cy, ax - cx, ay - cy);
    const float d4 = cross(dx - cx, dy - cy, bx - cx, by - cy);
    return ((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
           ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f));
}

bool ShapeHitBySegment(const ShapeAnnot& sh, float ax, float ay, float bx, float by, float eraserR) noexcept
{
    const float pad = eraserR + sh.strokeWidthPt * 0.5f + 2.0f;
    const PdfRect b = sh.Bounds();
    if (std::max(ax, bx) + pad < b.x0 || std::min(ax, bx) - pad > b.x1 ||
        std::max(ay, by) + pad < b.y0 || std::min(ay, by) - pad > b.y1)
        return false;
    if (sh.kind == ShapeKind::Line || sh.kind == ShapeKind::Arrow)
        return SegmentsWithinRadius(ax, ay, bx, by, sh.x0, sh.y0, sh.x1, sh.y1, pad);
    if (sh.kind == ShapeKind::Ellipse)
    {
        const float cx = (b.x0 + b.x1) * 0.5f, cy = (b.y0 + b.y1) * 0.5f;
        const float rx = std::max(0.5f, b.Width() * 0.5f), ry = std::max(0.5f, b.Height() * 0.5f);
        constexpr int kSegs = 24;
        float px = cx + rx, py = cy;
        for (int i = 1; i <= kSegs; ++i)
        {
            const float ang = (6.2831853f * static_cast<float>(i)) / kSegs;
            const float nx = cx + rx * std::cos(ang), ny = cy + ry * std::sin(ang);
            if (SegmentsWithinRadius(ax, ay, bx, by, px, py, nx, ny, pad)) return true;
            px = nx; py = ny;
        }
        return false;
    }
    if (sh.kind == ShapeKind::Triangle)
    {
        float vx0 = 0, vy0 = 0, vx1 = 0, vy1 = 0, vx2 = 0, vy2 = 0;
        sh.TriangleVertices(vx0, vy0, vx1, vy1, vx2, vy2);
        return SegmentsWithinRadius(ax, ay, bx, by, vx0, vy0, vx1, vy1, pad) ||
               SegmentsWithinRadius(ax, ay, bx, by, vx1, vy1, vx2, vy2, pad) ||
               SegmentsWithinRadius(ax, ay, bx, by, vx2, vy2, vx0, vy0, pad);
    }
    return SegmentsWithinRadius(ax, ay, bx, by, b.x0, b.y0, b.x1, b.y0, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x1, b.y0, b.x1, b.y1, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x1, b.y1, b.x0, b.y1, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x0, b.y1, b.x0, b.y0, pad);
}

bool PointInTriangle(float px, float py, float ax, float ay, float bx, float by, float cx, float cy) noexcept
{
    auto sign = [](float x1, float y1, float x2, float y2, float x3, float y3) noexcept {
        return (x1 - x3) * (y2 - y3) - (x2 - x3) * (y1 - y3);
    };
    const float d1 = sign(px, py, ax, ay, bx, by);
    const float d2 = sign(px, py, bx, by, cx, cy);
    const float d3 = sign(px, py, cx, cy, ax, ay);
    const bool hasNeg = (d1 < 0.0f) || (d2 < 0.0f) || (d3 < 0.0f);
    const bool hasPos = (d1 > 0.0f) || (d2 > 0.0f) || (d3 > 0.0f);
    return !(hasNeg && hasPos);
}

bool HighlightHitBySegment(const HighlightAnnot& hl, float ax, float ay, float bx, float by, float pad) noexcept
{
    if (!SegmentHitsRect(ax, ay, bx, by, hl.bounds, pad)) return false;
    for (const auto& q : hl.quads)
        if (SegmentHitsRect(ax, ay, bx, by, q.Bounds(), pad)) return true;
    return false;
}

template <typename T>
size_t CountMapItems(const std::unordered_map<uint32_t, std::vector<T>>& m) noexcept
{
    size_t n = 0;
    for (const auto& [_, vec] : m) n += vec.size();
    return n;
}

} // namespace

// --- Templated private helpers ---

template <typename T>
uint64_t AnnotationStore::AddItem(PageMap<T>& map, std::vector<T> UndoEntry::*addedField, T item)
{
    if (item.id == 0) item.id = AllocateStrokeId();
    const uint64_t id = item.id;
    std::lock_guard lock(m_mutex);
    UndoEntry e{};
    (e.*addedField).push_back(item);
    map[item.pageIndex].push_back(std::move(item));
    PushUndoLocked(std::move(e));
    return id;
}

template <typename T>
bool AnnotationStore::RemoveItemById(PageMap<T>& map, std::vector<T> UndoEntry::*removedField, uint64_t id)
{
    std::lock_guard lock(m_mutex);
    for (auto it = map.begin(); it != map.end(); ++it)
    {
        auto& vec = it->second;
        for (auto vit = vec.begin(); vit != vec.end(); ++vit)
        {
            if (vit->id != id) continue;
            UndoEntry e{};
            (e.*removedField).push_back(std::move(*vit));
            vec.erase(vit);
            if (vec.empty()) map.erase(it);
            PushUndoLocked(std::move(e));
            return true;
        }
    }
    return false;
}

template <typename T>
void AnnotationStore::EraseByIdLocked(PageMap<T>& map, uint32_t pageIndex, uint64_t id)
{
    auto it = map.find(pageIndex);
    if (it == map.end()) return;
    auto& vec = it->second;
    std::erase_if(vec, [id](const T& x) { return x.id == id; });
    if (vec.empty()) map.erase(it);
}

template <typename T>
std::vector<T> AnnotationStore::GetPageItems(const PageMap<T>& map, uint32_t pageIndex) const
{
    if (m_totalCount.load(std::memory_order_acquire) == 0) return {};
    std::lock_guard lock(m_mutex);
    auto it = map.find(pageIndex);
    return (it != map.end()) ? it->second : std::vector<T>{};
}

template <typename T>
bool AnnotationStore::TryGetItem(const PageMap<T>& map, uint64_t id, T& out) const
{
    std::lock_guard lock(m_mutex);
    for (const auto& [_, vec] : map)
        for (const auto& x : vec)
            if (x.id == id) { out = x; return true; }
    return false;
}

template <typename T, typename Pred>
std::optional<uint64_t> AnnotationStore::HitTestItem(const PageMap<T>& map, uint32_t pageIndex, Pred&& pred) const
{
    if (m_totalCount.load(std::memory_order_acquire) == 0) return std::nullopt;
    std::lock_guard lock(m_mutex);
    auto it = map.find(pageIndex);
    if (it == map.end()) return std::nullopt;
    for (auto rit = it->second.rbegin(); rit != it->second.rend(); ++rit)
        if (pred(*rit)) return rit->id;
    return std::nullopt;
}

template <typename T>
void AnnotationStore::RemapMapLocked(
    PageMap<T>& map, const std::unordered_map<uint32_t, uint32_t>& oldToNew, std::unordered_set<std::string>& dropped)
{
    PageMap<T> next;
    for (auto& [oldPage, list] : map)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& x : list) dropped.insert(x.PdfAnnotName());
            continue;
        }
        for (auto& x : list) x.pageIndex = it->second;
        next[it->second] = std::move(list);
    }
    map = std::move(next);
}

template <typename T>
void AnnotationStore::CollectSaveItems(
    const PageMap<T>& map, std::vector<T>& outAdd, std::unordered_set<std::string>& allLive,
    const std::unordered_set<std::string>* committed)
{
    for (const auto& [_, vec] : map)
    {
        for (const auto& x : vec)
        {
            const std::string nm = x.PdfAnnotName();
            allLive.insert(nm);
            if (!committed || !committed->contains(nm)) outAdd.push_back(x);
        }
    }
}

template <typename T, typename Pred>
bool AnnotationStore::EraseMatchingLocked(
    PageMap<T>& map, uint32_t pageIndex, Pred&& pred,
    std::unordered_map<uint64_t, T>& touched, std::vector<T>& standaloneRemoved,
    const std::unordered_set<uint64_t>* skipIfCreated)
{
    auto it = map.find(pageIndex);
    if (it == map.end()) return false;
    auto& vec = it->second;
    bool any = false;
    for (const auto& x : vec) if (pred(x)) { any = true; break; }
    if (!any) return false;

    std::vector<T> survivors;
    survivors.reserve(vec.size());
    for (auto& x : vec)
    {
        if (!pred(x)) { survivors.push_back(std::move(x)); continue; }
        if (m_inEraseGesture)
        {
            if (!skipIfCreated || !skipIfCreated->contains(x.id))
                touched.try_emplace(x.id, std::move(x));
        }
        else
        {
            standaloneRemoved.push_back(std::move(x));
        }
    }
    if (survivors.empty()) map.erase(it);
    else vec = std::move(survivors);
    return true;
}

// --- Public API ---

void AnnotationStore::Clear()
{
    std::lock_guard lock(m_mutex);
    m_pages.clear(); m_highlights.clear(); m_freeTexts.clear(); m_notes.clear(); m_shapes.clear();
    m_undoStack.clear(); m_redoStack.clear();
    m_savedUndoIndex = 0;
    m_committedPdfNames.clear();
    ClearEraseScratchLocked();
    m_totalCount.store(0, std::memory_order_release);
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

uint64_t AnnotationStore::AllocateStrokeId() noexcept { return m_nextId.fetch_add(1, std::memory_order_relaxed); }

uint64_t AnnotationStore::AddStroke(InkStroke stroke)
{
    if (stroke.points.empty()) return 0;
    stroke.RecomputeBounds();
    return AddItem(m_pages, &UndoEntry::addedStrokes, std::move(stroke));
}

uint64_t AnnotationStore::UpdateStrokeFull(uint64_t id, const InkStroke& updated)
{
    std::lock_guard lock(m_mutex);
    for (auto& [_, vec] : m_pages)
    {
        for (auto& s : vec)
        {
            if (s.id != id) continue;
            InkStroke fresh = updated;
            fresh.id = AllocateStrokeId();
            fresh.pageIndex = s.pageIndex;
            fresh.RecomputeBounds();
            const uint64_t newId = fresh.id;
            UndoEntry e{};
            e.removedStrokes.push_back(s);
            e.addedStrokes.push_back(fresh);
            s = std::move(fresh);
            PushUndoLocked(std::move(e));
            return newId;
        }
    }
    return 0;
}

bool AnnotationStore::RemoveStroke(uint64_t id) { return RemoveItemById(m_pages, &UndoEntry::removedStrokes, id); }
bool AnnotationStore::TryGetStroke(uint64_t id, InkStroke& out) const { return TryGetItem(m_pages, id, out); }
std::optional<uint64_t> AnnotationStore::HitTestStroke(uint32_t p, float x, float y, float pad) const
{
    return HitTestItem(m_pages, p, [&](const InkStroke& s) {
        return HitTestStrokeCapsule(s, x, y, x, y, pad);
    });
}

size_t AnnotationStore::ClearInk(std::optional<uint32_t> pageIndex)
{
    std::lock_guard lock(m_mutex);
    FlushEraseGestureLocked();
    UndoEntry e{};
    if (pageIndex.has_value())
    {
        if (auto it = m_pages.find(*pageIndex); it != m_pages.end())
        {
            e.removedStrokes = std::move(it->second);
            m_pages.erase(it);
        }
        if (auto it = m_highlights.find(*pageIndex); it != m_highlights.end())
        {
            e.removedHighlights = std::move(it->second);
            m_highlights.erase(it);
        }
    }
    else
    {
        for (auto& [_, vec] : m_pages)
            for (auto& s : vec) e.removedStrokes.push_back(std::move(s));
        m_pages.clear();
        for (auto& [_, vec] : m_highlights)
            for (auto& h : vec) e.removedHighlights.push_back(std::move(h));
        m_highlights.clear();
    }
    const size_t removed = e.removedStrokes.size() + e.removedHighlights.size();
    if (removed > 0) PushUndoLocked(std::move(e));
    return removed;
}

uint64_t AnnotationStore::ReplaceStrokeWithShape(uint64_t strokeId, ShapeAnnot shape)
{
    if (shape.id == 0) shape.id = AllocateStrokeId();
    const uint64_t shapeId = shape.id;
    std::lock_guard lock(m_mutex);
    UndoEntry e{};
    for (auto it = m_pages.begin(); it != m_pages.end(); ++it)
    {
        auto& vec = it->second;
        for (auto vit = vec.begin(); vit != vec.end(); ++vit)
        {
            if (vit->id == strokeId)
            {
                e.removedStrokes.push_back(std::move(*vit));
                vec.erase(vit);
                if (vec.empty()) m_pages.erase(it);
                break;
            }
        }
        if (!e.removedStrokes.empty()) break;
    }
    e.addedShapes.push_back(shape);
    m_shapes[shape.pageIndex].push_back(std::move(shape));
    PushUndoLocked(std::move(e));
    return shapeId;
}

std::vector<InkStroke> AnnotationStore::GetPageStrokes(uint32_t pageIndex) const { return GetPageItems(m_pages, pageIndex); }
std::vector<InkStroke> AnnotationStore::GetAllStrokesSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<InkStroke> all;
    for (const auto& [_, vec] : m_pages) all.insert(all.end(), vec.begin(), vec.end());
    return all;
}

uint64_t AnnotationStore::AddHighlight(HighlightAnnot hl)
{
    if (hl.quads.empty()) return 0;
    hl.RecomputeBounds();
    return AddItem(m_highlights, &UndoEntry::addedHighlights, std::move(hl));
}
bool AnnotationStore::RemoveHighlight(uint64_t id) { return RemoveItemById(m_highlights, &UndoEntry::removedHighlights, id); }
std::vector<HighlightAnnot> AnnotationStore::GetPageHighlights(uint32_t pageIndex) const { return GetPageItems(m_highlights, pageIndex); }

uint64_t AnnotationStore::AddFreeText(FreeTextAnnot ft) { return AddItem(m_freeTexts, &UndoEntry::addedFreeTexts, std::move(ft)); }
bool AnnotationStore::UpdateFreeTextFull(uint64_t id, const FreeTextAnnot& updated)
{
    std::lock_guard lock(m_mutex);
    for (auto& [_, vec] : m_freeTexts)
    {
        for (auto& ft : vec)
        {
            if (ft.id != id) continue;
            FreeTextAnnot fresh = updated;
            fresh.id = AllocateStrokeId();
            fresh.pageIndex = ft.pageIndex;
            UndoEntry e{};
            e.removedFreeTexts.push_back(ft);
            e.addedFreeTexts.push_back(fresh);
            ft = std::move(fresh);
            PushUndoLocked(std::move(e));
            return true;
        }
    }
    return false;
}
bool AnnotationStore::RemoveFreeText(uint64_t id) { return RemoveItemById(m_freeTexts, &UndoEntry::removedFreeTexts, id); }
std::vector<FreeTextAnnot> AnnotationStore::GetPageFreeTexts(uint32_t pageIndex) const { return GetPageItems(m_freeTexts, pageIndex); }
bool AnnotationStore::TryGetFreeText(uint64_t id, FreeTextAnnot& out) const { return TryGetItem(m_freeTexts, id, out); }
std::optional<uint64_t> AnnotationStore::HitTestFreeText(uint32_t p, float x, float y, float pad) const
{
    return HitTestItem(m_freeTexts, p, [&](const FreeTextAnnot& ft) { return ft.rect.Contains(x, y, pad); });
}

uint64_t AnnotationStore::AddStickyNote(StickyNoteAnnot n) { return AddItem(m_notes, &UndoEntry::addedNotes, std::move(n)); }
bool AnnotationStore::UpdateStickyNote(uint64_t id, const std::string& newText)
{
    std::lock_guard lock(m_mutex);
    for (auto& [_, vec] : m_notes)
    {
        for (auto& n : vec)
        {
            if (n.id != id) continue;
            StickyNoteAnnot fresh = n;
            fresh.id = AllocateStrokeId();
            fresh.text = newText;
            UndoEntry e{};
            e.removedNotes.push_back(n);
            e.addedNotes.push_back(fresh);
            n = std::move(fresh);
            PushUndoLocked(std::move(e));
            return true;
        }
    }
    return false;
}
bool AnnotationStore::RemoveStickyNote(uint64_t id) { return RemoveItemById(m_notes, &UndoEntry::removedNotes, id); }
std::vector<StickyNoteAnnot> AnnotationStore::GetPageStickyNotes(uint32_t pageIndex) const { return GetPageItems(m_notes, pageIndex); }
bool AnnotationStore::TryGetStickyNote(uint64_t id, StickyNoteAnnot& out) const { return TryGetItem(m_notes, id, out); }
std::optional<uint64_t> AnnotationStore::HitTestStickyNote(uint32_t p, float x, float y, float pad) const
{
    return HitTestItem(m_notes, p, [&](const StickyNoteAnnot& n) { return n.PinRect().Contains(x, y, pad); });
}

uint64_t AnnotationStore::AddShape(ShapeAnnot sh) { return AddItem(m_shapes, &UndoEntry::addedShapes, std::move(sh)); }
uint64_t AnnotationStore::UpdateShapeFull(uint64_t id, const ShapeAnnot& updated)
{
    std::lock_guard lock(m_mutex);
    for (auto& [_, vec] : m_shapes)
    {
        for (auto& sh : vec)
        {
            if (sh.id != id) continue;
            ShapeAnnot fresh = updated;
            fresh.id = AllocateStrokeId();
            fresh.pageIndex = sh.pageIndex;
            const uint64_t newId = fresh.id;
            UndoEntry e{};
            e.removedShapes.push_back(sh);
            e.addedShapes.push_back(fresh);
            sh = std::move(fresh);
            PushUndoLocked(std::move(e));
            return newId;
        }
    }
    return 0;
}
bool AnnotationStore::RemoveShape(uint64_t id) { return RemoveItemById(m_shapes, &UndoEntry::removedShapes, id); }
std::vector<ShapeAnnot> AnnotationStore::GetPageShapes(uint32_t pageIndex) const { return GetPageItems(m_shapes, pageIndex); }
bool AnnotationStore::TryGetShape(uint64_t id, ShapeAnnot& out) const { return TryGetItem(m_shapes, id, out); }
std::optional<uint64_t> AnnotationStore::HitTestShape(uint32_t p, float x, float y, float pad) const
{
    return HitTestItem(m_shapes, p, [&](const ShapeAnnot& sh) {
        if (sh.hasFill && sh.kind != ShapeKind::Line && sh.kind != ShapeKind::Arrow)
        {
            if (sh.kind == ShapeKind::Triangle)
            {
                float ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
                sh.TriangleVertices(ax, ay, bx, by, cx, cy);
                if (PointInTriangle(x, y, ax, ay, bx, by, cx, cy)) return true;
            }
            else if (sh.Bounds().Contains(x, y, pad)) return true;
        }
        return ShapeHitBySegment(sh, x, y, x, y, pad);
    });
}

bool AnnotationStore::RemoveMarkup(MarkupKind kind, uint64_t id)
{
    switch (kind)
    {
    case MarkupKind::InkPen:
    case MarkupKind::InkHighlighter: return RemoveItemById(m_pages, &UndoEntry::removedStrokes, id);
    case MarkupKind::SmartHighlight: return RemoveHighlight(id);
    case MarkupKind::FreeText:       return RemoveFreeText(id);
    case MarkupKind::StickyNote:     return RemoveStickyNote(id);
    case MarkupKind::Shape:          return RemoveShape(id);
    }
    return false;
}

std::vector<MarkupSummary> AnnotationStore::GetAllMarkupSummaries() const
{
    std::lock_guard lock(m_mutex);
    std::vector<MarkupSummary> out;
    for (const auto& [p, vec] : m_pages)
        for (const auto& s : vec)
            out.push_back({ s.kind == InkStrokeKind::Highlighter ? MarkupKind::InkHighlighter : MarkupKind::InkPen,
                s.id, p, s.bounds.minX, s.bounds.minY, s.color,
                s.kind == InkStrokeKind::Highlighter ? "Freehand highlight" : "Ink stroke" });
    for (const auto& [p, vec] : m_highlights)
        for (const auto& h : vec)
            out.push_back({ MarkupKind::SmartHighlight, h.id, p, h.bounds.x0, h.bounds.y0, h.color,
                h.selectedText.empty() ? "Highlight" : h.selectedText });
    for (const auto& [p, vec] : m_freeTexts)
        for (const auto& ft : vec)
            out.push_back({ MarkupKind::FreeText, ft.id, p, ft.rect.x0, ft.rect.y0, ft.textColor,
                ft.text.empty() ? "Text box" : ft.text });
    for (const auto& [p, vec] : m_notes)
        for (const auto& n : vec)
            out.push_back({ MarkupKind::StickyNote, n.id, p, n.xPt, n.yPt, n.color,
                n.text.empty() ? "Sticky note" : n.text });
    static constexpr const char* kShapeNames[] = { "Rectangle", "Rounded rectangle", "Ellipse", "Triangle", "Line", "Arrow" };
    for (const auto& [p, vec] : m_shapes)
        for (const auto& sh : vec)
        {
            const PdfRect b = sh.Bounds();
            const size_t ki = std::min<size_t>(static_cast<size_t>(sh.kind), 5);
            out.push_back({ MarkupKind::Shape, sh.id, p, b.x0, b.y0, sh.strokeColor, kShapeNames[ki] });
        }
    std::sort(out.begin(), out.end(), [](const MarkupSummary& a, const MarkupSummary& b) {
        if (a.pageIndex != b.pageIndex) return a.pageIndex < b.pageIndex;
        if (std::abs(a.anchorYPt - b.anchorYPt) > 1.0f) return a.anchorYPt < b.anchorYPt;
        return a.id < b.id;
    });
    return out;
}

// --- Erase gestures ---

void AnnotationStore::BeginEraseGesture()
{
    std::lock_guard lock(m_mutex);
    ClearEraseScratchLocked();
    m_inEraseGesture = true;
}

bool AnnotationStore::ApplyWholeStrokeErase(uint32_t pageIndex, float ax, float ay, float bx, float by, float r)
{
    std::lock_guard lock(m_mutex);
    UndoEntry standalone{};
    bool changed = false;
    changed |= EraseMatchingLocked(m_pages, pageIndex,
        [&](const InkStroke& s) { return HitTestStrokeCapsule(s, ax, ay, bx, by, r); },
        m_eraseTouchedOriginals, standalone.removedStrokes, &m_eraseCreatedIds);
    changed |= EraseMatchingLocked(m_highlights, pageIndex,
        [&](const HighlightAnnot& h) { return HighlightHitBySegment(h, ax, ay, bx, by, r); },
        m_eraseTouchedHighlights, standalone.removedHighlights);
    changed |= EraseMatchingLocked(m_shapes, pageIndex,
        [&](const ShapeAnnot& sh) { return ShapeHitBySegment(sh, ax, ay, bx, by, r); },
        m_eraseTouchedShapes, standalone.removedShapes);
    if (!changed) return false;
    if (!m_inEraseGesture) PushUndoLocked(std::move(standalone));
    else { UpdateTotalCountLocked(); m_revision.fetch_add(1, std::memory_order_acq_rel); }
    return true;
}

bool AnnotationStore::ApplyPrecisionErase(uint32_t pageIndex, float ax, float ay, float bx, float by, float r)
{
    std::lock_guard lock(m_mutex);
    UndoEntry standalone{};
    bool changed = false;

    if (auto it = m_pages.find(pageIndex); it != m_pages.end())
    {
        auto& vec = it->second;
        bool anyHit = false;
        for (const auto& stroke : vec)
            if (HitTestStrokeCapsule(stroke, ax, ay, bx, by, r)) { anyHit = true; break; }
        if (anyHit)
        {
            std::vector<InkStroke> next;
            next.reserve(vec.size() + 4);
            bool splitAny = false;
            for (auto& stroke : vec)
            {
                auto split = SplitStrokeByEraser(stroke, ax, ay, bx, by, r, [this]() { return AllocateStrokeId(); });
                if (!split.modified) { next.push_back(std::move(stroke)); continue; }
                splitAny = true;
                if (m_inEraseGesture)
                {
                    if (!m_eraseCreatedIds.contains(stroke.id)) m_eraseTouchedOriginals.try_emplace(stroke.id, std::move(stroke));
                    for (auto& p : split.pieces) { m_eraseCreatedIds.insert(p.id); next.push_back(std::move(p)); }
                }
                else
                {
                    standalone.removedStrokes.push_back(std::move(stroke));
                    for (auto& p : split.pieces) { standalone.addedStrokes.push_back(p); next.push_back(std::move(p)); }
                }
            }
            if (splitAny)
            {
                changed = true;
                if (next.empty()) m_pages.erase(it); else vec = std::move(next);
            }
            else vec = std::move(next);
        }
    }

    changed |= EraseMatchingLocked(m_highlights, pageIndex,
        [&](const HighlightAnnot& h) { return HighlightHitBySegment(h, ax, ay, bx, by, r); },
        m_eraseTouchedHighlights, standalone.removedHighlights);
    changed |= EraseMatchingLocked(m_shapes, pageIndex,
        [&](const ShapeAnnot& sh) { return ShapeHitBySegment(sh, ax, ay, bx, by, r); },
        m_eraseTouchedShapes, standalone.removedShapes);

    if (!changed) return false;
    if (!m_inEraseGesture) PushUndoLocked(std::move(standalone));
    else { UpdateTotalCountLocked(); m_revision.fetch_add(1, std::memory_order_acq_rel); }
    return true;
}

bool AnnotationStore::EndEraseGesture()
{
    std::lock_guard lock(m_mutex);
    if (!m_inEraseGesture) return false;
    const size_t before = m_undoStack.size();
    FlushEraseGestureLocked();
    return m_undoStack.size() > before;
}

// --- Undo / Redo ---

bool AnnotationStore::CanUndo() const { std::lock_guard lock(m_mutex); return !m_undoStack.empty(); }
bool AnnotationStore::CanRedo() const { std::lock_guard lock(m_mutex); return !m_redoStack.empty(); }

void AnnotationStore::ApplyUndoEntryLocked(const UndoEntry& e, bool isRedo)
{
    auto apply = [&]<typename T>(PageMap<T>& map, const std::vector<T>& rem, const std::vector<T>& add) {
        const auto& toErase = isRedo ? rem : add;
        const auto& toInsert = isRedo ? add : rem;
        for (const auto& x : toErase) EraseByIdLocked(map, x.pageIndex, x.id);
        for (const auto& x : toInsert) map[x.pageIndex].push_back(x);
    };
    apply(m_pages, e.removedStrokes, e.addedStrokes);
    apply(m_highlights, e.removedHighlights, e.addedHighlights);
    apply(m_freeTexts, e.removedFreeTexts, e.addedFreeTexts);
    apply(m_notes, e.removedNotes, e.addedNotes);
    apply(m_shapes, e.removedShapes, e.addedShapes);
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

bool AnnotationStore::Undo()
{
    std::lock_guard lock(m_mutex);
    FlushEraseGestureLocked();
    if (m_undoStack.empty()) return false;
    UndoEntry e = std::move(m_undoStack.back());
    m_undoStack.pop_back();
    ApplyUndoEntryLocked(e, false);
    m_redoStack.push_back(std::move(e));
    return true;
}

bool AnnotationStore::Redo()
{
    std::lock_guard lock(m_mutex);
    FlushEraseGestureLocked();
    if (m_redoStack.empty()) return false;
    UndoEntry e = std::move(m_redoStack.back());
    m_redoStack.pop_back();
    ApplyUndoEntryLocked(e, true);
    m_undoStack.push_back(std::move(e));
    return true;
}

bool AnnotationStore::IsDirty() const
{
    std::lock_guard lock(m_mutex);
    return !m_savedUndoIndex.has_value() || m_undoStack.size() != *m_savedUndoIndex;
}

size_t AnnotationStore::TotalStrokeCount() const { std::lock_guard lock(m_mutex); return CountMapItems(m_pages); }
size_t AnnotationStore::TotalMarkupCount() const { return m_totalCount.load(std::memory_order_acquire); }

// --- Page remap & rotation ---

void AnnotationStore::RemapPages(const std::vector<uint32_t>& newToOld)
{
    std::lock_guard lock(m_mutex);
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    for (uint32_t np = 0; np < static_cast<uint32_t>(newToOld.size()); ++np)
        if (newToOld[np] != kInvalidPageIndex) oldToNew.try_emplace(newToOld[np], np);

    std::unordered_set<std::string> dropped;
    RemapMapLocked(m_pages, oldToNew, dropped);
    RemapMapLocked(m_highlights, oldToNew, dropped);
    RemapMapLocked(m_freeTexts, oldToNew, dropped);
    RemapMapLocked(m_notes, oldToNew, dropped);
    RemapMapLocked(m_shapes, oldToNew, dropped);
    for (const auto& nm : dropped) m_committedPdfNames.erase(nm);

    m_undoStack.clear(); m_redoStack.clear();
    m_savedUndoIndex.reset();
    ClearEraseScratchLocked();
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

void AnnotationStore::RotatePageAnnotations(uint32_t pageIndex, int deltaDegreesCW, float oldW, float oldH)
{
    const int rot = ((deltaDegreesCW % 360) + 360) % 360;
    if (rot == 0) return;
    auto rotPt = [rot, oldW, oldH](float& x, float& y) noexcept {
        const float ox = x, oy = y;
        if (rot == 90)       { x = oldH - oy; y = ox; }
        else if (rot == 180) { x = oldW - ox; y = oldH - oy; }
        else if (rot == 270) { x = oy;        y = oldW - ox; }
    };
    auto rotRect = [&](const PdfRect& r) noexcept -> PdfRect {
        float x[4] = { r.x0, r.x1, r.x0, r.x1 }, y[4] = { r.y0, r.y0, r.y1, r.y1 };
        for (int i = 0; i < 4; ++i) rotPt(x[i], y[i]);
        return { std::min({ x[0], x[1], x[2], x[3] }), std::min({ y[0], y[1], y[2], y[3] }),
                 std::max({ x[0], x[1], x[2], x[3] }), std::max({ y[0], y[1], y[2], y[3] }) };
    };

    std::lock_guard lock(m_mutex);
    bool touched = false;
    if (auto it = m_pages.find(pageIndex); it != m_pages.end())
        for (auto& s : it->second) { for (auto& pt : s.points) rotPt(pt.xPt, pt.yPt); s.RecomputeBounds(); touched = true; }
    if (auto it = m_highlights.find(pageIndex); it != m_highlights.end())
        for (auto& h : it->second)
        {
            for (auto& q : h.quads) { rotPt(q.ulX, q.ulY); rotPt(q.urX, q.urY); rotPt(q.llX, q.llY); rotPt(q.lrX, q.lrY); }
            h.RecomputeBounds(); touched = true;
        }
    if (auto it = m_freeTexts.find(pageIndex); it != m_freeTexts.end())
        for (auto& ft : it->second) { ft.rect = rotRect(ft.rect); touched = true; }
    if (auto it = m_notes.find(pageIndex); it != m_notes.end())
        for (auto& n : it->second) { const PdfRect rr = rotRect(n.PinRect()); n.xPt = rr.x0; n.yPt = rr.y0; touched = true; }
    if (auto it = m_shapes.find(pageIndex); it != m_shapes.end())
        for (auto& sh : it->second)
        {
            if (sh.kind == ShapeKind::Triangle && !sh.hasCustomTriangle)
            {
                float ax = 0, ay = 0, bx = 0, by = 0, cx = 0, cy = 0;
                sh.TriangleVertices(ax, ay, bx, by, cx, cy);
                sh.hasCustomTriangle = true;
                sh.x0 = ax; sh.y0 = ay; sh.x1 = bx; sh.y1 = by; sh.x2 = cx; sh.y2 = cy;
            }
            rotPt(sh.x0, sh.y0); rotPt(sh.x1, sh.y1);
            if (sh.hasCustomTriangle) rotPt(sh.x2, sh.y2);
            touched = true;
        }

    if (touched)
    {
        m_undoStack.clear(); m_redoStack.clear(); m_savedUndoIndex.reset();
        m_revision.fetch_add(1, std::memory_order_acq_rel);
    }
}

// --- Save payloads ---

AnnotationSavePayload AnnotationStore::BuildSavePayload() const
{
    std::lock_guard lock(m_mutex);
    AnnotationSavePayload p{};
    p.undoIndexAtSnapshot = m_undoStack.size();
    CollectSaveItems(m_pages, p.strokesToAdd, p.allLiveAnnotNames, &m_committedPdfNames);
    CollectSaveItems(m_highlights, p.highlightsToAdd, p.allLiveAnnotNames, &m_committedPdfNames);
    CollectSaveItems(m_freeTexts, p.freeTextsToAdd, p.allLiveAnnotNames, &m_committedPdfNames);
    CollectSaveItems(m_notes, p.stickyNotesToAdd, p.allLiveAnnotNames, &m_committedPdfNames);
    CollectSaveItems(m_shapes, p.shapesToAdd, p.allLiveAnnotNames, &m_committedPdfNames);
    for (const auto& c : m_committedPdfNames)
        if (!p.allLiveAnnotNames.contains(c)) p.annotNamesToDelete.insert(c);
    return p;
}

AnnotationSavePayload AnnotationStore::BuildFullCopyPayload() const
{
    std::lock_guard lock(m_mutex);
    AnnotationSavePayload p{};
    p.undoIndexAtSnapshot = m_undoStack.size();
    CollectSaveItems(m_pages, p.strokesToAdd, p.allLiveAnnotNames, nullptr);
    CollectSaveItems(m_highlights, p.highlightsToAdd, p.allLiveAnnotNames, nullptr);
    CollectSaveItems(m_freeTexts, p.freeTextsToAdd, p.allLiveAnnotNames, nullptr);
    CollectSaveItems(m_notes, p.stickyNotesToAdd, p.allLiveAnnotNames, nullptr);
    CollectSaveItems(m_shapes, p.shapesToAdd, p.allLiveAnnotNames, nullptr);
    return p;
}

void AnnotationStore::MarkSaved(const AnnotationSavePayload& committed)
{
    std::lock_guard lock(m_mutex);
    m_committedPdfNames = committed.allLiveAnnotNames;
    m_savedUndoIndex = committed.undoIndexAtSnapshot;
}

// --- Internal helpers ---

void AnnotationStore::PushUndoLocked(UndoEntry&& e)
{
    InvalidateRedoAndSaveIndexLocked();
    m_undoStack.push_back(std::move(e));
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

void AnnotationStore::FlushEraseGestureLocked()
{
    if (!m_inEraseGesture) return;
    UndoEntry e{};
    for (auto& [_, s] : m_eraseTouchedOriginals) e.removedStrokes.push_back(std::move(s));
    for (auto& [_, h] : m_eraseTouchedHighlights) e.removedHighlights.push_back(std::move(h));
    for (auto& [_, sh] : m_eraseTouchedShapes) e.removedShapes.push_back(std::move(sh));
    for (const auto& [_, vec] : m_pages)
        for (const auto& s : vec)
            if (m_eraseCreatedIds.contains(s.id)) e.addedStrokes.push_back(s);
    ClearEraseScratchLocked();
    if (!e.removedStrokes.empty() || !e.addedStrokes.empty() ||
        !e.removedHighlights.empty() || !e.removedShapes.empty())
        PushUndoLocked(std::move(e));
}

void AnnotationStore::ClearEraseScratchLocked()
{
    m_inEraseGesture = false;
    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseTouchedShapes.clear();
    m_eraseCreatedIds.clear();
}

void AnnotationStore::InvalidateRedoAndSaveIndexLocked()
{
    m_redoStack.clear();
    if (m_savedUndoIndex.has_value() && *m_savedUndoIndex > m_undoStack.size()) m_savedUndoIndex.reset();
}

void AnnotationStore::UpdateTotalCountLocked() noexcept
{
    m_totalCount.store(
        CountMapItems(m_pages) + CountMapItems(m_highlights) + CountMapItems(m_freeTexts) +
        CountMapItems(m_notes) + CountMapItems(m_shapes), std::memory_order_release);
}

} // namespace brink
