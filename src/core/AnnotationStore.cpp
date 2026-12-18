#include "AnnotationStore.h"

#include <algorithm>

namespace brink
{

void AnnotationStore::Clear()
{
    std::lock_guard lock(m_mutex);
    m_pages.clear();
    m_undoStack.clear();
    m_redoStack.clear();
    m_savedUndoIndex = 0;
    m_committedPdfNames.clear();
    m_inEraseGesture = false;
    m_eraseTouchedOriginals.clear();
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
    entry.added.push_back(std::move(stroke));
    m_undoStack.push_back(std::move(entry));

    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return id;
}

void AnnotationStore::BeginEraseGesture()
{
    std::lock_guard lock(m_mutex);
    m_inEraseGesture = true;
    m_eraseTouchedOriginals.clear();
    m_eraseCreatedIds.clear();
}

bool AnnotationStore::ApplyWholeStrokeErase(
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
    bool erasedAny = false;
    UndoEntry standaloneEntry{};

    for (size_t i = 0; i < list.size(); ++i)
    {
        if (!HitTestStrokeCapsule(list[i], ax, ay, bx, by, eraserRadiusPt))
        {
            continue;
        }

        // Lazy allocation: only build `kept` once we know at least one stroke is hit.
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
                    standaloneEntry.removed.push_back(stroke);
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

    if (!erasedAny)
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

        // Lazy allocation: only move untouched strokes once at least one stroke is modified.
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
                standaloneEntry.removed.push_back(orig);
                for (const auto& piece : split.pieces)
                {
                    standaloneEntry.added.push_back(piece);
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

    if (m_eraseTouchedOriginals.empty())
    {
        m_eraseCreatedIds.clear();
        return false;
    }

    UndoEntry entry{};
    entry.removed.reserve(m_eraseTouchedOriginals.size());
    for (auto& [id, orig] : m_eraseTouchedOriginals)
    {
        entry.removed.push_back(std::move(orig));
    }

    // Collect every surviving sub-stroke created during this gesture.
    if (!m_eraseCreatedIds.empty())
    {
        for (const auto& [pageIdx, list] : m_pages)
        {
            for (const auto& stroke : list)
            {
                if (m_eraseCreatedIds.find(stroke.id) != m_eraseCreatedIds.end())
                {
                    entry.added.push_back(stroke);
                }
            }
        }
    }

    m_eraseTouchedOriginals.clear();
    m_eraseCreatedIds.clear();

    InvalidateRedoAndSaveIndexLocked();
    m_undoStack.push_back(std::move(entry));
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void AnnotationStore::RemoveStrokeByIdLocked(uint32_t pageIndex, uint64_t strokeId)
{
    auto it = m_pages.find(pageIndex);
    if (it == m_pages.end())
    {
        return;
    }
    auto& list = it->second;
    std::erase_if(list, [strokeId](const InkStroke& s) { return s.id == strokeId; });
    if (list.empty())
    {
        m_pages.erase(it);
    }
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
    if (m_undoStack.empty())
    {
        return false;
    }

    UndoEntry entry = std::move(m_undoStack.back());
    m_undoStack.pop_back();

    for (const auto& added : entry.added)
    {
        RemoveStrokeByIdLocked(added.pageIndex, added.id);
    }
    for (const auto& removed : entry.removed)
    {
        InsertStrokeLocked(removed);
    }

    m_redoStack.push_back(std::move(entry));
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::Redo()
{
    std::lock_guard lock(m_mutex);
    if (m_redoStack.empty())
    {
        return false;
    }

    UndoEntry entry = std::move(m_redoStack.back());
    m_redoStack.pop_back();

    for (const auto& removed : entry.removed)
    {
        RemoveStrokeByIdLocked(removed.pageIndex, removed.id);
    }
    for (const auto& added : entry.added)
    {
        InsertStrokeLocked(added);
    }

    m_undoStack.push_back(std::move(entry));
    m_revision.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

bool AnnotationStore::IsDirty() const
{
    std::lock_guard lock(m_mutex);
    if (m_inEraseGesture && !m_eraseTouchedOriginals.empty())
    {
        return true;
    }
    if (!m_savedUndoIndex.has_value())
    {
        return true;
    }
    return m_undoStack.size() != *m_savedUndoIndex;
}

size_t AnnotationStore::TotalStrokeCount() const
{
    std::lock_guard lock(m_mutex);
    size_t count = 0;
    for (const auto& [pageIdx, list] : m_pages)
    {
        count += list.size();
    }
    return count;
}

std::vector<InkStroke> AnnotationStore::GetPageStrokes(uint32_t pageIndex) const
{
    std::lock_guard lock(m_mutex);
    auto it = m_pages.find(pageIndex);
    if (it == m_pages.end())
    {
        return {};
    }
    return it->second;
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

    for (const auto& committedName : m_committedPdfNames)
    {
        if (payload.allLiveAnnotNames.find(committedName) == payload.allLiveAnnotNames.end())
        {
            payload.annotNamesToDelete.insert(committedName);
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
