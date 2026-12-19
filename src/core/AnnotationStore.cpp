#include "AnnotationStore.h"

#include <algorithm>

namespace brink
{

namespace
{

bool SegmentHitsRect(float ax, float ay, float bx, float by, const PdfRect& r, float pad) noexcept
{
    const float minX = std::min(ax, bx) - pad;
    const float maxX = std::max(ax, bx) + pad;
    const float minY = std::min(ay, by) - pad;
    const float maxY = std::max(ay, by) + pad;
    if (maxX < r.x0 || minX > r.x1 || maxY < r.y0 || minY > r.y1)
    {
        return false;
    }
    return r.Contains(ax, ay, pad) || r.Contains(bx, by, pad) ||
           r.Contains((ax + bx) * 0.5f, (ay + by) * 0.5f, pad);
}

float DistSqPointToSeg(float px, float py, float ax, float ay, float bx, float by) noexcept
{
    const float abx = bx - ax;
    const float aby = by - ay;
    const float lenSq = abx * abx + aby * aby;
    if (lenSq <= 1e-6f)
    {
        const float dx = px - ax, dy = py - ay;
        return dx * dx + dy * dy;
    }
    const float t = std::clamp(((px - ax) * abx + (py - ay) * aby) / lenSq, 0.0f, 1.0f);
    const float cx = ax + t * abx;
    const float cy = ay + t * aby;
    const float dx = px - cx, dy = py - cy;
    return dx * dx + dy * dy;
}

bool SegmentsWithinRadius(
    float ax, float ay, float bx, float by,
    float cx, float cy, float dx, float dy,
    float radius) noexcept
{
    const float rSq = radius * radius;
    // Fast AABB rejection
    if (std::max(ax, bx) + radius < std::min(cx, dx) ||
        std::min(ax, bx) - radius > std::max(cx, dx) ||
        std::max(ay, by) + radius < std::min(cy, dy) ||
        std::min(ay, by) - radius > std::max(cy, dy))
    {
        return false;
    }
    // Check endpoint distances + midpoint + segment intersection
    if (DistSqPointToSeg(ax, ay, cx, cy, dx, dy) <= rSq ||
        DistSqPointToSeg(bx, by, cx, cy, dx, dy) <= rSq ||
        DistSqPointToSeg(cx, cy, ax, ay, bx, by) <= rSq ||
        DistSqPointToSeg(dx, dy, ax, ay, bx, by) <= rSq)
    {
        return true;
    }
    // Exact 2D proper segment intersection check (for fast crossing swipes)
    auto cross = [](float x1, float y1, float x2, float y2) noexcept { return x1 * y2 - y1 * x2; };
    const float d1 = cross(bx - ax, by - ay, cx - ax, cy - ay);
    const float d2 = cross(bx - ax, by - ay, dx - ax, dy - ay);
    const float d3 = cross(dx - cx, dy - cy, ax - cx, ay - cy);
    const float d4 = cross(dx - cx, dy - cy, bx - cx, by - cy);
    return ((d1 > 0.0f && d2 < 0.0f) || (d1 < 0.0f && d2 > 0.0f)) &&
           ((d3 > 0.0f && d4 < 0.0f) || (d3 < 0.0f && d4 > 0.0f));
}

bool ShapeHitBySegment(const ShapeAnnot& sh, float ax, float ay, float bx, float by, float eraserRadiusPt) noexcept
{
    const float pad = eraserRadiusPt + sh.strokeWidthPt * 0.5f + 2.0f;
    const PdfRect b = sh.Bounds();
    // Fast AABB reject first
    if (std::max(ax, bx) + pad < b.x0 || std::min(ax, bx) - pad > b.x1 ||
        std::max(ay, by) + pad < b.y0 || std::min(ay, by) - pad > b.y1)
    {
        return false;
    }
    if (sh.kind == ShapeKind::Line || sh.kind == ShapeKind::Arrow)
    {
        return SegmentsWithinRadius(ax, ay, bx, by, sh.x0, sh.y0, sh.x1, sh.y1, pad);
    }
    if (sh.kind == ShapeKind::Ellipse)
    {
        const float cx = (b.x0 + b.x1) * 0.5f;
        const float cy = (b.y0 + b.y1) * 0.5f;
        const float rx = std::max(0.5f, b.Width() * 0.5f);
        const float ry = std::max(0.5f, b.Height() * 0.5f);
        // Sample 24-segment polygon around ellipse perimeter for accurate border-only hit-test
        constexpr int kSegs = 24;
        constexpr float kTwoPi = 6.2831853f;
        float px = cx + rx, py = cy;
        for (int i = 1; i <= kSegs; ++i)
        {
            const float ang = (kTwoPi * static_cast<float>(i)) / kSegs;
            const float nx = cx + rx * std::cos(ang);
            const float ny = cy + ry * std::sin(ang);
            if (SegmentsWithinRadius(ax, ay, bx, by, px, py, nx, ny, pad))
            {
                return true;
            }
            px = nx;
            py = ny;
        }
        return false;
    }
    // Rectangle / RoundedRect: test all 4 border edges
    return SegmentsWithinRadius(ax, ay, bx, by, b.x0, b.y0, b.x1, b.y0, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x1, b.y0, b.x1, b.y1, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x1, b.y1, b.x0, b.y1, pad) ||
           SegmentsWithinRadius(ax, ay, bx, by, b.x0, b.y1, b.x0, b.y0, pad);
}

bool HighlightHitBySegment(const HighlightAnnot& hl, float ax, float ay, float bx, float by, float pad) noexcept
{
    if (!SegmentHitsRect(ax, ay, bx, by, hl.bounds, pad))
    {
        return false;
    }
    for (const auto& q : hl.quads)
    {
        if (SegmentHitsRect(ax, ay, bx, by, q.Bounds(), pad))
        {
            return true;
        }
    }
    return false;
}

} // namespace

void AnnotationStore::Clear()
{
    std::lock_guard lock(m_mutex);
    m_pages.clear();
    m_highlights.clear();
    m_freeTexts.clear();
    m_notes.clear();
    m_shapes.clear();
    m_undoStack.clear();
    m_redoStack.clear();
    m_savedUndoIndex = 0;
    m_committedPdfNames.clear();
    m_inEraseGesture = false;
    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseTouchedShapes.clear();
    m_eraseCreatedIds.clear();
    m_nextId.store(1, std::memory_order_release);
    m_totalCount.store(0, std::memory_order_release);
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

void AnnotationStore::UpdateTotalCountLocked() noexcept
{
    size_t count = 0;
    for (const auto& [p, list] : m_pages) count += list.size();
    for (const auto& [p, list] : m_highlights) count += list.size();
    for (const auto& [p, list] : m_freeTexts) count += list.size();
    for (const auto& [p, list] : m_notes) count += list.size();
    for (const auto& [p, list] : m_shapes) count += list.size();
    m_totalCount.store(count, std::memory_order_release);
}

uint64_t AnnotationStore::AllocateStrokeId() noexcept
{
    return m_nextId.fetch_add(1, std::memory_order_acq_rel);
}

void AnnotationStore::InvalidateRedoAndSaveIndexLocked()
{
    m_redoStack.clear();
    if (m_savedUndoIndex.has_value() && *m_savedUndoIndex > m_undoStack.size())
    {
        m_savedUndoIndex.reset();
    }
}

uint64_t AnnotationStore::AddStroke(InkStroke stroke)
{
    if (stroke.points.empty())
    {
        return 0;
    }
    if (stroke.id == 0)
    {
        stroke.id = AllocateStrokeId();
    }
    stroke.RecomputeBounds();

    std::lock_guard lock(m_mutex);
    InvalidateRedoAndSaveIndexLocked();

    const uint64_t id = stroke.id;
    m_pages[stroke.pageIndex].push_back(stroke);

    UndoEntry entry{};
    entry.addedStrokes.push_back(std::move(stroke));
    m_undoStack.push_back(std::move(entry));

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

uint64_t AnnotationStore::AddHighlight(HighlightAnnot highlight)
{
    if (highlight.quads.empty())
    {
        return 0;
    }
    if (highlight.id == 0)
    {
        highlight.id = AllocateStrokeId();
    }
    highlight.RecomputeBounds();

    std::lock_guard lock(m_mutex);
    InvalidateRedoAndSaveIndexLocked();

    const uint64_t id = highlight.id;
    m_highlights[highlight.pageIndex].push_back(highlight);

    UndoEntry entry{};
    entry.addedHighlights.push_back(std::move(highlight));
    m_undoStack.push_back(std::move(entry));

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

bool AnnotationStore::RemoveHighlight(uint64_t id)
{
    std::lock_guard lock(m_mutex);
    for (auto it = m_highlights.begin(); it != m_highlights.end(); ++it)
    {
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].id == id)
            {
                UndoEntry entry{};
                entry.removedHighlights.push_back(list[i]);
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                if (list.empty())
                {
                    m_highlights.erase(it);
                }
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

std::vector<HighlightAnnot> AnnotationStore::GetPageHighlights(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_highlights.find(pageIndex);
    return (it != m_highlights.end()) ? it->second : std::vector<HighlightAnnot>{};
}

std::vector<HighlightAnnot> AnnotationStore::GetAllHighlightsSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<HighlightAnnot> all;
    for (const auto& [pageIdx, list] : m_highlights)
    {
        all.insert(all.end(), list.begin(), list.end());
    }
    return all;
}

bool AnnotationStore::PageHasHighlights(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_highlights.find(pageIndex);
    return it != m_highlights.end() && !it->second.empty();
}

uint64_t AnnotationStore::AddFreeText(FreeTextAnnot ft)
{
    if (ft.id == 0)
    {
        ft.id = AllocateStrokeId();
    }

    std::lock_guard lock(m_mutex);
    InvalidateRedoAndSaveIndexLocked();

    const uint64_t id = ft.id;
    m_freeTexts[ft.pageIndex].push_back(ft);

    UndoEntry entry{};
    entry.addedFreeTexts.push_back(std::move(ft));
    m_undoStack.push_back(std::move(entry));

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

bool AnnotationStore::UpdateFreeText(uint64_t id, const std::string& newText, const PdfRect& newRect)
{
    std::lock_guard lock(m_mutex);
    for (auto& [pageIdx, list] : m_freeTexts)
    {
        for (auto& ft : list)
        {
            if (ft.id == id)
            {
                if (ft.text == newText &&
                    std::abs(ft.rect.x0 - newRect.x0) < 0.01f &&
                    std::abs(ft.rect.y0 - newRect.y0) < 0.01f &&
                    std::abs(ft.rect.x1 - newRect.x1) < 0.01f &&
                    std::abs(ft.rect.y1 - newRect.y1) < 0.01f)
                {
                    return false;
                }
                FreeTextAnnot oldCopy = ft;
                ft.text = newText;
                ft.rect = newRect;
                // Allocate new id so incremental PDF save replaces the old /NM cleanly.
                ft.id = AllocateStrokeId();
                FreeTextAnnot newCopy = ft;

                UndoEntry entry{};
                entry.removedFreeTexts.push_back(std::move(oldCopy));
                entry.addedFreeTexts.push_back(std::move(newCopy));
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

bool AnnotationStore::UpdateFreeTextFull(uint64_t id, const FreeTextAnnot& updated)
{
    std::lock_guard lock(m_mutex);
    for (auto& [pageIdx, list] : m_freeTexts)
    {
        for (auto& ft : list)
        {
            if (ft.id == id)
            {
                const bool unchanged =
                    ft.text == updated.text &&
                    std::abs(ft.rect.x0 - updated.rect.x0) < 0.01f &&
                    std::abs(ft.rect.y0 - updated.rect.y0) < 0.01f &&
                    std::abs(ft.rect.x1 - updated.rect.x1) < 0.01f &&
                    std::abs(ft.rect.y1 - updated.rect.y1) < 0.01f &&
                    std::abs(ft.textColor.r - updated.textColor.r) < 0.005f &&
                    std::abs(ft.textColor.g - updated.textColor.g) < 0.005f &&
                    std::abs(ft.textColor.b - updated.textColor.b) < 0.005f &&
                    ft.hasBackground == updated.hasBackground &&
                    ft.bold == updated.bold &&
                    ft.italic == updated.italic &&
                    std::abs(ft.fontSizePt - updated.fontSizePt) < 0.01f;
                if (unchanged)
                {
                    return false;
                }

                UndoEntry entry{};
                entry.removedFreeTexts.push_back(ft);
                ft.text = updated.text;
                ft.rect = updated.rect;
                ft.textColor = updated.textColor;
                ft.bgColor = updated.bgColor;
                ft.hasBackground = updated.hasBackground;
                ft.bold = updated.bold;
                ft.italic = updated.italic;
                ft.fontSizePt = updated.fontSizePt;
                // Allocate new ID so incremental PDF save deletes old /NM and writes updated /NM!
                ft.id = AllocateStrokeId();
                entry.addedFreeTexts.push_back(ft);
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

bool AnnotationStore::RemoveFreeText(uint64_t id)
{
    std::lock_guard lock(m_mutex);
    for (auto it = m_freeTexts.begin(); it != m_freeTexts.end(); ++it)
    {
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].id == id)
            {
                UndoEntry entry{};
                entry.removedFreeTexts.push_back(list[i]);
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                if (list.empty())
                {
                    m_freeTexts.erase(it);
                }
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

std::vector<FreeTextAnnot> AnnotationStore::GetPageFreeTexts(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_freeTexts.find(pageIndex);
    return (it != m_freeTexts.end()) ? it->second : std::vector<FreeTextAnnot>{};
}

std::vector<FreeTextAnnot> AnnotationStore::GetAllFreeTextsSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<FreeTextAnnot> all;
    for (const auto& [pageIdx, list] : m_freeTexts)
    {
        all.insert(all.end(), list.begin(), list.end());
    }
    return all;
}

bool AnnotationStore::TryGetFreeText(uint64_t id, FreeTextAnnot& out) const
{
    std::lock_guard lock(m_mutex);
    for (const auto& [pageIdx, list] : m_freeTexts)
    {
        for (const auto& ft : list)
        {
            if (ft.id == id)
            {
                out = ft;
                return true;
            }
        }
    }
    return false;
}

std::optional<uint64_t> AnnotationStore::HitTestFreeText(uint32_t pageIndex, float xPt, float yPt, float pad) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_freeTexts.find(pageIndex);
    if (it == m_freeTexts.end()) return std::nullopt;
    const auto& list = it->second;
    for (auto rit = list.rbegin(); rit != list.rend(); ++rit)
    {
        if (rit->rect.Contains(xPt, yPt, pad))
        {
            return rit->id;
        }
    }
    return std::nullopt;
}

uint64_t AnnotationStore::AddStickyNote(StickyNoteAnnot note)
{
    if (note.id == 0)
    {
        note.id = AllocateStrokeId();
    }

    std::lock_guard lock(m_mutex);
    InvalidateRedoAndSaveIndexLocked();

    const uint64_t id = note.id;
    m_notes[note.pageIndex].push_back(note);

    UndoEntry entry{};
    entry.addedNotes.push_back(std::move(note));
    m_undoStack.push_back(std::move(entry));

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

bool AnnotationStore::UpdateStickyNote(uint64_t id, const std::string& newText)
{
    std::lock_guard lock(m_mutex);
    for (auto& [pageIdx, list] : m_notes)
    {
        for (auto& note : list)
        {
            if (note.id == id)
            {
                if (note.text == newText)
                {
                    return false;
                }
                StickyNoteAnnot oldCopy = note;
                note.text = newText;
                // New id so incremental PDF save updates cleanly via delete+add.
                note.id = AllocateStrokeId();
                StickyNoteAnnot newCopy = note;

                UndoEntry entry{};
                entry.removedNotes.push_back(std::move(oldCopy));
                entry.addedNotes.push_back(std::move(newCopy));
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

bool AnnotationStore::RemoveStickyNote(uint64_t id)
{
    std::lock_guard lock(m_mutex);
    for (auto it = m_notes.begin(); it != m_notes.end(); ++it)
    {
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].id == id)
            {
                UndoEntry entry{};
                entry.removedNotes.push_back(list[i]);
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                if (list.empty())
                {
                    m_notes.erase(it);
                }
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

std::vector<StickyNoteAnnot> AnnotationStore::GetPageStickyNotes(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_notes.find(pageIndex);
    return (it != m_notes.end()) ? it->second : std::vector<StickyNoteAnnot>{};
}

std::vector<StickyNoteAnnot> AnnotationStore::GetAllStickyNotesSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<StickyNoteAnnot> all;
    for (const auto& [pageIdx, list] : m_notes)
    {
        all.insert(all.end(), list.begin(), list.end());
    }
    return all;
}

bool AnnotationStore::TryGetStickyNote(uint64_t id, StickyNoteAnnot& out) const
{
    std::lock_guard lock(m_mutex);
    for (const auto& [pageIdx, list] : m_notes)
    {
        for (const auto& n : list)
        {
            if (n.id == id)
            {
                out = n;
                return true;
            }
        }
    }
    return false;
}

std::optional<uint64_t> AnnotationStore::HitTestStickyNote(uint32_t pageIndex, float xPt, float yPt, float pad) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_notes.find(pageIndex);
    if (it == m_notes.end()) return std::nullopt;
    const auto& list = it->second;
    for (auto rit = list.rbegin(); rit != list.rend(); ++rit)
    {
        if (rit->PinRect().Contains(xPt, yPt, pad))
        {
            return rit->id;
        }
    }
    return std::nullopt;
}

bool AnnotationStore::RemoveMarkup(MarkupKind kind, uint64_t id)
{
    if (kind == MarkupKind::SmartHighlight)
    {
        return RemoveHighlight(id);
    }
    if (kind == MarkupKind::FreeText)
    {
        return RemoveFreeText(id);
    }
    if (kind == MarkupKind::StickyNote)
    {
        return RemoveStickyNote(id);
    }
    if (kind == MarkupKind::Shape)
    {
        return RemoveShape(id);
    }

    // InkPen or InkHighlighter
    std::lock_guard lock(m_mutex);
    for (auto it = m_pages.begin(); it != m_pages.end(); ++it)
    {
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].id == id)
            {
                UndoEntry entry{};
                entry.removedStrokes.push_back(list[i]);
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                if (list.empty())
                {
                    m_pages.erase(it);
                }
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

std::vector<MarkupSummary> AnnotationStore::GetAllMarkupSummaries() const
{
    std::lock_guard lock(m_mutex);
    std::vector<MarkupSummary> out;

    for (const auto& [pageIdx, list] : m_pages)
    {
        for (const auto& s : list)
        {
            MarkupSummary item{};
            item.kind = (s.kind == InkStrokeKind::Highlighter) ? MarkupKind::InkHighlighter : MarkupKind::InkPen;
            item.id = s.id;
            item.pageIndex = pageIdx;
            item.anchorXPt = s.bounds.minX;
            item.anchorYPt = s.bounds.minY;
            item.color = s.color;
            item.previewText = (s.kind == InkStrokeKind::Highlighter) ? "Freehand highlight" : "Ink stroke";
            out.push_back(std::move(item));
        }
    }

    for (const auto& [pageIdx, list] : m_highlights)
    {
        for (const auto& hl : list)
        {
            MarkupSummary item{};
            item.kind = MarkupKind::SmartHighlight;
            item.id = hl.id;
            item.pageIndex = pageIdx;
            item.anchorXPt = hl.bounds.x0;
            item.anchorYPt = hl.bounds.y0;
            item.color = hl.color;
            item.previewText = hl.selectedText.empty() ? "Highlight" : hl.selectedText;
            out.push_back(std::move(item));
        }
    }

    for (const auto& [pageIdx, list] : m_freeTexts)
    {
        for (const auto& ft : list)
        {
            MarkupSummary item{};
            item.kind = MarkupKind::FreeText;
            item.id = ft.id;
            item.pageIndex = pageIdx;
            item.anchorXPt = ft.rect.x0;
            item.anchorYPt = ft.rect.y0;
            item.color = ft.textColor;
            item.previewText = ft.text.empty() ? "Text box" : ft.text;
            out.push_back(std::move(item));
        }
    }

    for (const auto& [pageIdx, list] : m_notes)
    {
        for (const auto& n : list)
        {
            MarkupSummary item{};
            item.kind = MarkupKind::StickyNote;
            item.id = n.id;
            item.pageIndex = pageIdx;
            item.anchorXPt = n.xPt;
            item.anchorYPt = n.yPt;
            item.color = n.color;
            item.previewText = n.text.empty() ? "Sticky note" : n.text;
            out.push_back(std::move(item));
        }
    }

    for (const auto& [pageIdx, list] : m_shapes)
    {
        for (const auto& sh : list)
        {
            const PdfRect b = sh.Bounds();
            MarkupSummary item{};
            item.kind = MarkupKind::Shape;
            item.id = sh.id;
            item.pageIndex = pageIdx;
            item.anchorXPt = b.x0;
            item.anchorYPt = b.y0;
            item.color = sh.strokeColor;
            switch (sh.kind)
            {
            case ShapeKind::Rectangle: item.previewText = "Rectangle"; break;
            case ShapeKind::RoundedRect: item.previewText = "Rounded rectangle"; break;
            case ShapeKind::Ellipse: item.previewText = "Ellipse"; break;
            case ShapeKind::Line: item.previewText = "Line"; break;
            case ShapeKind::Arrow: item.previewText = "Arrow"; break;
            }
            out.push_back(std::move(item));
        }
    }

    std::sort(out.begin(), out.end(), [](const MarkupSummary& a, const MarkupSummary& b)
    {
        if (a.pageIndex != b.pageIndex) return a.pageIndex < b.pageIndex;
        if (std::abs(a.anchorYPt - b.anchorYPt) > 1.0f) return a.anchorYPt < b.anchorYPt;
        return a.id < b.id;
    });

    return out;
}

void AnnotationStore::BeginEraseGesture()
{
    std::lock_guard lock(m_mutex);
    m_inEraseGesture = true;
    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseTouchedShapes.clear();
    m_eraseCreatedIds.clear();
}

bool AnnotationStore::ApplyWholeStrokeErase(
    uint32_t pageIndex,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt)
{
    std::lock_guard lock(m_mutex);
    bool erasedAny = false;
    UndoEntry standaloneEntry{};

    // 1. Check ink strokes
    auto pageIt = m_pages.find(pageIndex);
    if (pageIt != m_pages.end() && !pageIt->second.empty())
    {
        auto& list = pageIt->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (!HitTestStrokeCapsule(list[i], ax, ay, bx, by, eraserRadiusPt))
            {
                continue;
            }

            std::vector<InkStroke> kept;
            kept.reserve(list.size());
            for (size_t j = 0; j < i; ++j)
            {
                kept.push_back(std::move(list[j]));
            }

            erasedAny = true;
            for (size_t j = i; j < list.size(); ++j)
            {
                auto& stroke = list[j];
                if (j == i || HitTestStrokeCapsule(stroke, ax, ay, bx, by, eraserRadiusPt))
                {
                    if (m_inEraseGesture)
                    {
                        if (m_eraseCreatedIds.find(stroke.id) == m_eraseCreatedIds.end())
                        {
                            m_eraseTouchedOriginals.try_emplace(stroke.id, stroke);
                        }
                    }
                    else
                    {
                        standaloneEntry.removedStrokes.push_back(stroke);
                    }
                }
                else
                {
                    kept.push_back(std::move(stroke));
                }
            }

            list = std::move(kept);
            break;
        }
        if (list.empty())
        {
            m_pages.erase(pageIt);
        }
    }

    // 2. Check /Highlight smart text highlights
    auto hlIt = m_highlights.find(pageIndex);
    if (hlIt != m_highlights.end() && !hlIt->second.empty())
    {
        auto& list = hlIt->second;
        std::vector<HighlightAnnot> kept;
        bool erasedHl = false;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (HighlightHitBySegment(list[i], ax, ay, bx, by, eraserRadiusPt))
            {
                if (!erasedHl)
                {
                    erasedHl = true;
                    kept.reserve(list.size());
                    for (size_t j = 0; j < i; ++j)
                    {
                        kept.push_back(std::move(list[j]));
                    }
                }
                erasedAny = true;
                if (m_inEraseGesture)
                {
                    m_eraseTouchedHighlights.try_emplace(list[i].id, list[i]);
                }
                else
                {
                    standaloneEntry.removedHighlights.push_back(list[i]);
                }
            }
            else if (erasedHl)
            {
                kept.push_back(std::move(list[i]));
            }
        }
        if (erasedHl)
        {
            list = std::move(kept);
            if (list.empty())
            {
                m_highlights.erase(hlIt);
            }
        }
    }

    // 3. Check vector shapes (exact border/segment hit for closed shapes & lines/arrows)
    auto shIt = m_shapes.find(pageIndex);
    if (shIt != m_shapes.end() && !shIt->second.empty())
    {
        auto& list = shIt->second;
        for (size_t i = 0; i < list.size(); )
        {
            const auto& sh = list[i];
            if (ShapeHitBySegment(sh, ax, ay, bx, by, eraserRadiusPt))
            {
                erasedAny = true;
                if (m_inEraseGesture)
                {
                    m_eraseTouchedShapes.try_emplace(sh.id, sh);
                }
                else
                {
                    standaloneEntry.removedShapes.push_back(sh);
                }
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
        if (list.empty()) m_shapes.erase(shIt);
    }

    if (!erasedAny)
    {
        return false;
    }

    if (!m_inEraseGesture)
    {
        InvalidateRedoAndSaveIndexLocked();
        m_undoStack.push_back(std::move(standaloneEntry));
    }

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::ApplyPrecisionErase(
    uint32_t pageIndex,
    float ax, float ay,
    float bx, float by,
    float eraserRadiusPt)
{
    std::lock_guard lock(m_mutex);
    auto pageIt = m_pages.find(pageIndex);
    if (pageIt == m_pages.end() || pageIt->second.empty())
    {
        return false;
    }

    auto& list = pageIt->second;
    bool modifiedAny = false;
    UndoEntry standaloneEntry{};
    auto idAlloc = [this]() -> uint64_t { return AllocateStrokeId(); };

    for (size_t i = 0; i < list.size(); ++i)
    {
        StrokeSplitResult firstSplit = SplitStrokeByEraser(
            list[i], ax, ay, bx, by, eraserRadiusPt, idAlloc);
        if (!firstSplit.modified)
        {
            continue;
        }

        std::vector<InkStroke> updated;
        updated.reserve(list.size() + 2);
        for (size_t j = 0; j < i; ++j)
        {
            updated.push_back(std::move(list[j]));
        }

        modifiedAny = true;
        auto recordSplit = [&](const InkStroke& orig, StrokeSplitResult&& split)
        {
            if (m_inEraseGesture)
            {
                if (m_eraseCreatedIds.find(orig.id) == m_eraseCreatedIds.end())
                {
                    m_eraseTouchedOriginals.try_emplace(orig.id, orig);
                }
                for (const auto& piece : split.pieces)
                {
                    m_eraseCreatedIds.insert(piece.id);
                }
            }
            else
            {
                standaloneEntry.removedStrokes.push_back(orig);
                for (const auto& piece : split.pieces)
                {
                    standaloneEntry.addedStrokes.push_back(piece);
                }
            }

            for (auto& piece : split.pieces)
            {
                updated.push_back(std::move(piece));
            }
        };

        recordSplit(list[i], std::move(firstSplit));

        for (size_t j = i + 1; j < list.size(); ++j)
        {
            StrokeSplitResult split = SplitStrokeByEraser(
                list[j], ax, ay, bx, by, eraserRadiusPt, idAlloc);
            if (!split.modified)
            {
                updated.push_back(std::move(list[j]));
                continue;
            }
            recordSplit(list[j], std::move(split));
        }

        list = std::move(updated);
        break;
    }

    if (!modifiedAny)
    {
        return false;
    }

    if (list.empty())
    {
        m_pages.erase(pageIt);
    }

    if (!m_inEraseGesture)
    {
        InvalidateRedoAndSaveIndexLocked();
        m_undoStack.push_back(std::move(standaloneEntry));
    }

    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::EndEraseGesture()
{
    std::lock_guard lock(m_mutex);
    if (!m_inEraseGesture)
    {
        return false;
    }
    m_inEraseGesture = false;

    if (m_eraseTouchedOriginals.empty() && m_eraseTouchedHighlights.empty() && m_eraseTouchedShapes.empty())
    {
        m_eraseCreatedIds.clear();
        return false;
    }

    UndoEntry entry{};
    entry.removedStrokes.reserve(m_eraseTouchedOriginals.size());
    for (auto& [id, orig] : m_eraseTouchedOriginals)
    {
        entry.removedStrokes.push_back(std::move(orig));
    }
    entry.removedHighlights.reserve(m_eraseTouchedHighlights.size());
    for (auto& [id, hl] : m_eraseTouchedHighlights)
    {
        entry.removedHighlights.push_back(std::move(hl));
    }
    entry.removedShapes.reserve(m_eraseTouchedShapes.size());
    for (auto& [id, sh] : m_eraseTouchedShapes)
    {
        entry.removedShapes.push_back(std::move(sh));
    }

    if (!m_eraseCreatedIds.empty())
    {
        for (const auto& [pageIdx, list] : m_pages)
        {
            for (const auto& stroke : list)
            {
                if (m_eraseCreatedIds.find(stroke.id) != m_eraseCreatedIds.end())
                {
                    entry.addedStrokes.push_back(stroke);
                }
            }
        }
    }

    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseTouchedShapes.clear();
    m_eraseCreatedIds.clear();

    InvalidateRedoAndSaveIndexLocked();
    m_undoStack.push_back(std::move(entry));
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void AnnotationStore::RemoveStrokeByIdLocked(uint32_t pageIndex, uint64_t strokeId)
{
    auto it = m_pages.find(pageIndex);
    if (it == m_pages.end()) return;
    auto& list = it->second;
    std::erase_if(list, [strokeId](const InkStroke& s) { return s.id == strokeId; });
    if (list.empty()) m_pages.erase(it);
}

void AnnotationStore::RemoveHighlightByIdLocked(uint32_t pageIndex, uint64_t id)
{
    auto it = m_highlights.find(pageIndex);
    if (it == m_highlights.end()) return;
    auto& list = it->second;
    std::erase_if(list, [id](const HighlightAnnot& h) { return h.id == id; });
    if (list.empty()) m_highlights.erase(it);
}

void AnnotationStore::RemoveFreeTextByIdLocked(uint32_t pageIndex, uint64_t id)
{
    auto it = m_freeTexts.find(pageIndex);
    if (it == m_freeTexts.end()) return;
    auto& list = it->second;
    std::erase_if(list, [id](const FreeTextAnnot& f) { return f.id == id; });
    if (list.empty()) m_freeTexts.erase(it);
}

void AnnotationStore::RemoveNoteByIdLocked(uint32_t pageIndex, uint64_t id)
{
    auto it = m_notes.find(pageIndex);
    if (it == m_notes.end()) return;
    auto& list = it->second;
    std::erase_if(list, [id](const StickyNoteAnnot& n) { return n.id == id; });
    if (list.empty()) m_notes.erase(it);
}

void AnnotationStore::RemoveShapeByIdLocked(uint32_t pageIndex, uint64_t id)
{
    auto it = m_shapes.find(pageIndex);
    if (it == m_shapes.end()) return;
    auto& list = it->second;
    std::erase_if(list, [id](const ShapeAnnot& s) { return s.id == id; });
    if (list.empty()) m_shapes.erase(it);
}

uint64_t AnnotationStore::AddShape(ShapeAnnot shape)
{
    if (shape.id == 0) shape.id = AllocateStrokeId();
    std::lock_guard lock(m_mutex);
    InvalidateRedoAndSaveIndexLocked();
    const uint64_t id = shape.id;
    m_shapes[shape.pageIndex].push_back(shape);
    UndoEntry entry{};
    entry.addedShapes.push_back(std::move(shape));
    m_undoStack.push_back(std::move(entry));
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

bool AnnotationStore::RemoveShape(uint64_t id)
{
    std::lock_guard lock(m_mutex);
    for (auto it = m_shapes.begin(); it != m_shapes.end(); ++it)
    {
        auto& list = it->second;
        for (size_t i = 0; i < list.size(); ++i)
        {
            if (list[i].id == id)
            {
                UndoEntry entry{};
                entry.removedShapes.push_back(list[i]);
                list.erase(list.begin() + static_cast<ptrdiff_t>(i));
                if (list.empty()) m_shapes.erase(it);
                InvalidateRedoAndSaveIndexLocked();
                m_undoStack.push_back(std::move(entry));
                UpdateTotalCountLocked();
                m_revision.fetch_add(1, std::memory_order_acq_rel);
                return true;
            }
        }
    }
    return false;
}

std::vector<ShapeAnnot> AnnotationStore::GetPageShapes(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_shapes.find(pageIndex);
    return (it != m_shapes.end()) ? it->second : std::vector<ShapeAnnot>{};
}

std::vector<ShapeAnnot> AnnotationStore::GetAllShapesSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<ShapeAnnot> all;
    for (const auto& [p, list] : m_shapes) all.insert(all.end(), list.begin(), list.end());
    return all;
}

std::optional<uint64_t> AnnotationStore::HitTestShape(uint32_t pageIndex, float xPt, float yPt, float pad) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_shapes.find(pageIndex);
    if (it == m_shapes.end()) return std::nullopt;
    const auto& list = it->second;
    for (auto rit = list.rbegin(); rit != list.rend(); ++rit)
    {
        if (rit->Bounds().Contains(xPt, yPt, pad + rit->strokeWidthPt * 0.5f))
        {
            return rit->id;
        }
    }
    return std::nullopt;
}

void AnnotationStore::InsertStrokeLocked(const InkStroke& stroke)
{
    m_pages[stroke.pageIndex].push_back(stroke);
}

bool AnnotationStore::CanUndo() const
{
    std::lock_guard lock(m_mutex);
    return !m_undoStack.empty();
}

bool AnnotationStore::CanRedo() const
{
    std::lock_guard lock(m_mutex);
    return !m_redoStack.empty();
}

bool AnnotationStore::Undo()
{
    std::lock_guard lock(m_mutex);
    if (m_undoStack.empty()) return false;

    UndoEntry entry = std::move(m_undoStack.back());
    m_undoStack.pop_back();

    for (const auto& added : entry.addedStrokes) RemoveStrokeByIdLocked(added.pageIndex, added.id);
    for (const auto& removed : entry.removedStrokes) InsertStrokeLocked(removed);

    for (const auto& added : entry.addedHighlights) RemoveHighlightByIdLocked(added.pageIndex, added.id);
    for (const auto& removed : entry.removedHighlights) m_highlights[removed.pageIndex].push_back(removed);

    for (const auto& added : entry.addedFreeTexts) RemoveFreeTextByIdLocked(added.pageIndex, added.id);
    for (const auto& removed : entry.removedFreeTexts) m_freeTexts[removed.pageIndex].push_back(removed);

    for (const auto& added : entry.addedNotes) RemoveNoteByIdLocked(added.pageIndex, added.id);
    for (const auto& removed : entry.removedNotes) m_notes[removed.pageIndex].push_back(removed);

    for (const auto& added : entry.addedShapes) RemoveShapeByIdLocked(added.pageIndex, added.id);
    for (const auto& removed : entry.removedShapes) m_shapes[removed.pageIndex].push_back(removed);

    m_redoStack.push_back(std::move(entry));
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::Redo()
{
    std::lock_guard lock(m_mutex);
    if (m_redoStack.empty()) return false;

    UndoEntry entry = std::move(m_redoStack.back());
    m_redoStack.pop_back();

    for (const auto& removed : entry.removedStrokes) RemoveStrokeByIdLocked(removed.pageIndex, removed.id);
    for (const auto& added : entry.addedStrokes) InsertStrokeLocked(added);

    for (const auto& removed : entry.removedHighlights) RemoveHighlightByIdLocked(removed.pageIndex, removed.id);
    for (const auto& added : entry.addedHighlights) m_highlights[added.pageIndex].push_back(added);

    for (const auto& removed : entry.removedFreeTexts) RemoveFreeTextByIdLocked(removed.pageIndex, removed.id);
    for (const auto& added : entry.addedFreeTexts) m_freeTexts[added.pageIndex].push_back(added);

    for (const auto& removed : entry.removedNotes) RemoveNoteByIdLocked(removed.pageIndex, removed.id);
    for (const auto& added : entry.addedNotes) m_notes[added.pageIndex].push_back(added);

    for (const auto& removed : entry.removedShapes) RemoveShapeByIdLocked(removed.pageIndex, removed.id);
    for (const auto& added : entry.addedShapes) m_shapes[added.pageIndex].push_back(added);

    m_undoStack.push_back(std::move(entry));
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::IsDirty() const
{
    std::lock_guard lock(m_mutex);
    if (m_inEraseGesture && (!m_eraseTouchedOriginals.empty() || !m_eraseTouchedHighlights.empty() || !m_eraseTouchedShapes.empty()))
    {
        return true;
    }
    if (!m_savedUndoIndex.has_value()) return true;
    return m_undoStack.size() != *m_savedUndoIndex;
}

size_t AnnotationStore::TotalStrokeCount() const
{
    std::lock_guard lock(m_mutex);
    size_t count = 0;
    for (const auto& [pageIdx, list] : m_pages) count += list.size();
    return count;
}

size_t AnnotationStore::TotalMarkupCount() const
{
    std::lock_guard lock(m_mutex);
    size_t count = 0;
    for (const auto& [p, list] : m_pages) count += list.size();
    for (const auto& [p, list] : m_highlights) count += list.size();
    for (const auto& [p, list] : m_freeTexts) count += list.size();
    for (const auto& [p, list] : m_notes) count += list.size();
    for (const auto& [p, list] : m_shapes) count += list.size();
    return count;
}

std::vector<InkStroke> AnnotationStore::GetPageStrokes(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_pages.find(pageIndex);
    return (it != m_pages.end()) ? it->second : std::vector<InkStroke>{};
}

bool AnnotationStore::PageHasStrokes(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_pages.find(pageIndex);
    return it != m_pages.end() && !it->second.empty();
}

std::vector<InkStroke> AnnotationStore::GetAllStrokesSnapshot() const
{
    std::lock_guard lock(m_mutex);
    std::vector<InkStroke> all;
    for (const auto& [pageIdx, list] : m_pages)
    {
        all.insert(all.end(), list.begin(), list.end());
    }
    return all;
}

void AnnotationStore::RemapPages(const std::vector<uint32_t>& newToOld)
{
    std::lock_guard lock(m_mutex);

    // Build reverse map: oldPage -> newPage.
    std::unordered_map<uint32_t, uint32_t> oldToNew;
    oldToNew.reserve(newToOld.size());
    for (uint32_t newIdx = 0; newIdx < static_cast<uint32_t>(newToOld.size()); ++newIdx)
    {
        const uint32_t oldIdx = newToOld[newIdx];
        if (oldIdx != kInvalidPageIndex)
        {
            oldToNew[oldIdx] = newIdx;
        }
    }

    std::unordered_set<std::string> droppedCommittedNames;

    std::unordered_map<uint32_t, std::vector<InkStroke>> newPages;
    for (auto& [oldPage, list] : m_pages)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& s : list) droppedCommittedNames.insert(s.PdfAnnotName());
            continue;
        }
        const uint32_t np = it->second;
        for (auto& s : list) s.pageIndex = np;
        newPages[np] = std::move(list);
    }
    m_pages = std::move(newPages);

    std::unordered_map<uint32_t, std::vector<HighlightAnnot>> newHighlights;
    for (auto& [oldPage, list] : m_highlights)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& h : list) droppedCommittedNames.insert(h.PdfAnnotName());
            continue;
        }
        const uint32_t np = it->second;
        for (auto& h : list) h.pageIndex = np;
        newHighlights[np] = std::move(list);
    }
    m_highlights = std::move(newHighlights);

    std::unordered_map<uint32_t, std::vector<FreeTextAnnot>> newFreeTexts;
    for (auto& [oldPage, list] : m_freeTexts)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& f : list) droppedCommittedNames.insert(f.PdfAnnotName());
            continue;
        }
        const uint32_t np = it->second;
        for (auto& f : list) f.pageIndex = np;
        newFreeTexts[np] = std::move(list);
    }
    m_freeTexts = std::move(newFreeTexts);

    std::unordered_map<uint32_t, std::vector<StickyNoteAnnot>> newNotes;
    for (auto& [oldPage, list] : m_notes)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& n : list) droppedCommittedNames.insert(n.PdfAnnotName());
            continue;
        }
        const uint32_t np = it->second;
        for (auto& n : list) n.pageIndex = np;
        newNotes[np] = std::move(list);
    }
    m_notes = std::move(newNotes);

    std::unordered_map<uint32_t, std::vector<ShapeAnnot>> newShapes;
    for (auto& [oldPage, list] : m_shapes)
    {
        auto it = oldToNew.find(oldPage);
        if (it == oldToNew.end())
        {
            for (const auto& sh : list) droppedCommittedNames.insert(sh.PdfAnnotName());
            continue;
        }
        const uint32_t np = it->second;
        for (auto& sh : list) sh.pageIndex = np;
        newShapes[np] = std::move(list);
    }
    m_shapes = std::move(newShapes);

    for (const auto& nm : droppedCommittedNames)
    {
        m_committedPdfNames.erase(nm);
    }

    // Structural remapping invalidates prior Undo/Redo history to avoid stale page indices.
    m_undoStack.clear();
    m_redoStack.clear();
    m_savedUndoIndex.reset();
    m_inEraseGesture = false;
    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseTouchedShapes.clear();
    m_eraseCreatedIds.clear();
    UpdateTotalCountLocked();
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

void AnnotationStore::RotatePageAnnotations(uint32_t pageIndex, int deltaDegreesCW, float oldWidthPt, float oldHeightPt)
{
    const int rot = ((deltaDegreesCW % 360) + 360) % 360;
    if (rot == 0)
    {
        return;
    }

    auto rotatePt = [rot, oldWidthPt, oldHeightPt](float x, float y, float& outX, float& outY) noexcept
    {
        switch (rot)
        {
        case 90:
            outX = oldHeightPt - y;
            outY = x;
            break;
        case 180:
            outX = oldWidthPt - x;
            outY = oldHeightPt - y;
            break;
        case 270:
            outX = y;
            outY = oldWidthPt - x;
            break;
        default:
            outX = x;
            outY = y;
            break;
        }
    };

    auto rotateRect = [&rotatePt](const PdfRect& r) noexcept -> PdfRect
    {
        float x0, y0, x1, y1, x2, y2, x3, y3;
        rotatePt(r.x0, r.y0, x0, y0);
        rotatePt(r.x1, r.y0, x1, y1);
        rotatePt(r.x0, r.y1, x2, y2);
        rotatePt(r.x1, r.y1, x3, y3);
        return PdfRect{
            std::min({ x0, x1, x2, x3 }),
            std::min({ y0, y1, y2, y3 }),
            std::max({ x0, x1, x2, x3 }),
            std::max({ y0, y1, y2, y3 })
        };
    };

    std::lock_guard lock(m_mutex);
    bool touched = false;

    if (auto it = m_pages.find(pageIndex); it != m_pages.end())
    {
        for (auto& stroke : it->second)
        {
            for (auto& pt : stroke.points)
            {
                float nx = 0.0f, ny = 0.0f;
                rotatePt(pt.xPt, pt.yPt, nx, ny);
                pt.xPt = nx;
                pt.yPt = ny;
            }
            stroke.RecomputeBounds();
            touched = true;
        }
    }

    if (auto it = m_highlights.find(pageIndex); it != m_highlights.end())
    {
        for (auto& hl : it->second)
        {
            for (auto& q : hl.quads)
            {
                float ulX, ulY, urX, urY, llX, llY, lrX, lrY;
                rotatePt(q.ulX, q.ulY, ulX, ulY);
                rotatePt(q.urX, q.urY, urX, urY);
                rotatePt(q.llX, q.llY, llX, llY);
                rotatePt(q.lrX, q.lrY, lrX, lrY);
                q = TextQuad{ ulX, ulY, urX, urY, llX, llY, lrX, lrY };
            }
            hl.RecomputeBounds();
            touched = true;
        }
    }

    if (auto it = m_freeTexts.find(pageIndex); it != m_freeTexts.end())
    {
        for (auto& ft : it->second)
        {
            ft.rect = rotateRect(ft.rect);
            touched = true;
        }
    }

    if (auto it = m_notes.find(pageIndex); it != m_notes.end())
    {
        for (auto& note : it->second)
        {
            const PdfRect rotated = rotateRect(note.PinRect());
            note.xPt = rotated.x0;
            note.yPt = rotated.y0;
            touched = true;
        }
    }

    if (auto it = m_shapes.find(pageIndex); it != m_shapes.end())
    {
        for (auto& sh : it->second)
        {
            float nx0, ny0, nx1, ny1;
            rotatePt(sh.x0, sh.y0, nx0, ny0);
            rotatePt(sh.x1, sh.y1, nx1, ny1);
            sh.x0 = nx0;
            sh.y0 = ny0;
            sh.x1 = nx1;
            sh.y1 = ny1;
            touched = true;
        }
    }

    if (touched)
    {
        m_undoStack.clear();
        m_redoStack.clear();
        m_savedUndoIndex.reset();
        m_revision.fetch_add(1, std::memory_order_acq_rel);
    }
}

AnnotationSavePayload AnnotationStore::BuildSavePayload() const
{
    std::lock_guard lock(m_mutex);
    AnnotationSavePayload payload{};
    payload.undoIndexAtSnapshot = m_undoStack.size();

    for (const auto& [pageIdx, list] : m_pages)
    {
        for (const auto& stroke : list)
        {
            const std::string name = stroke.PdfAnnotName();
            payload.allLiveAnnotNames.insert(name);
            if (m_committedPdfNames.find(name) == m_committedPdfNames.end())
            {
                payload.strokesToAdd.push_back(stroke);
            }
        }
    }
    for (const auto& [pageIdx, list] : m_highlights)
    {
        for (const auto& hl : list)
        {
            const std::string name = hl.PdfAnnotName();
            payload.allLiveAnnotNames.insert(name);
            if (m_committedPdfNames.find(name) == m_committedPdfNames.end())
            {
                payload.highlightsToAdd.push_back(hl);
            }
        }
    }
    for (const auto& [pageIdx, list] : m_freeTexts)
    {
        for (const auto& ft : list)
        {
            const std::string name = ft.PdfAnnotName();
            payload.allLiveAnnotNames.insert(name);
            if (m_committedPdfNames.find(name) == m_committedPdfNames.end())
            {
                payload.freeTextsToAdd.push_back(ft);
            }
        }
    }
    for (const auto& [pageIdx, list] : m_notes)
    {
        for (const auto& note : list)
        {
            const std::string name = note.PdfAnnotName();
            payload.allLiveAnnotNames.insert(name);
            if (m_committedPdfNames.find(name) == m_committedPdfNames.end())
            {
                payload.stickyNotesToAdd.push_back(note);
            }
        }
    }
    for (const auto& [pageIdx, list] : m_shapes)
    {
        for (const auto& sh : list)
        {
            const std::string name = sh.PdfAnnotName();
            payload.allLiveAnnotNames.insert(name);
            if (m_committedPdfNames.find(name) == m_committedPdfNames.end())
            {
                payload.shapesToAdd.push_back(sh);
            }
        }
    }

    for (const auto& committedName : m_committedPdfNames)
    {
        if (payload.allLiveAnnotNames.find(committedName) == payload.allLiveAnnotNames.end())
        {
            payload.annotNamesToDelete.insert(committedName);
        }
    }

    return payload;
}

AnnotationSavePayload AnnotationStore::BuildFullCopyPayload() const
{
    std::lock_guard lock(m_mutex);
    AnnotationSavePayload payload{};
    payload.undoIndexAtSnapshot = m_undoStack.size();

    for (const auto& [pageIdx, list] : m_pages)
    {
        for (const auto& s : list)
        {
            payload.allLiveAnnotNames.insert(s.PdfAnnotName());
            payload.strokesToAdd.push_back(s);
        }
    }
    for (const auto& [pageIdx, list] : m_highlights)
    {
        for (const auto& h : list)
        {
            payload.allLiveAnnotNames.insert(h.PdfAnnotName());
            payload.highlightsToAdd.push_back(h);
        }
    }
    for (const auto& [pageIdx, list] : m_freeTexts)
    {
        for (const auto& f : list)
        {
            payload.allLiveAnnotNames.insert(f.PdfAnnotName());
            payload.freeTextsToAdd.push_back(f);
        }
    }
    for (const auto& [pageIdx, list] : m_notes)
    {
        for (const auto& n : list)
        {
            payload.allLiveAnnotNames.insert(n.PdfAnnotName());
            payload.stickyNotesToAdd.push_back(n);
        }
    }
    for (const auto& [pageIdx, list] : m_shapes)
    {
        for (const auto& sh : list)
        {
            payload.allLiveAnnotNames.insert(sh.PdfAnnotName());
            payload.shapesToAdd.push_back(sh);
        }
    }

    return payload;
}

void AnnotationStore::MarkSaved(const AnnotationSavePayload& committedPayload)
{
    std::lock_guard lock(m_mutex);
    m_committedPdfNames = committedPayload.allLiveAnnotNames;
    m_savedUndoIndex = committedPayload.undoIndexAtSnapshot;
    m_revision.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace brink
