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
    m_undoStack.clear();
    m_redoStack.clear();
    m_savedUndoIndex = 0;
    m_committedPdfNames.clear();
    m_inEraseGesture = false;
    m_eraseTouchedOriginals.clear();
    m_eraseTouchedHighlights.clear();
    m_eraseCreatedIds.clear();
    m_nextId.store(1, std::memory_order_release);
    m_revision.fetch_add(1, std::memory_order_acq_rel);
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

    if (!erasedAny)
    {
        return false;
    }

    if (!m_inEraseGesture)
    {
        InvalidateRedoAndSaveIndexLocked();
        m_undoStack.push_back(std::move(standaloneEntry));
    }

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

    if (m_eraseTouchedOriginals.empty() && m_eraseTouchedHighlights.empty())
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
    m_eraseCreatedIds.clear();

    InvalidateRedoAndSaveIndexLocked();
    m_undoStack.push_back(std::move(entry));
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

    m_redoStack.push_back(std::move(entry));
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

    m_undoStack.push_back(std::move(entry));
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::IsDirty() const
{
    std::lock_guard lock(m_mutex);
    if (m_inEraseGesture && (!m_eraseTouchedOriginals.empty() || !m_eraseTouchedHighlights.empty()))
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
