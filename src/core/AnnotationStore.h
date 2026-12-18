#pragma once

#include "InkTypes.h"
#include "StrokeSplitter.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace brink
{

// Delta sent to MuPdfEngine when saving incremental updates to a PDF.
struct AnnotationSavePayload
{
    std::unordered_set<std::string> annotNamesToDelete;
    std::vector<InkStroke> strokesToAdd;
    std::unordered_set<std::string> allLiveAnnotNames;
    size_t undoIndexAtSnapshot = 0;
};

// Thread-safe per-document dry-ink store with Undo/Redo stack, whole-stroke & precision
// erasing gestures, and exact multi-save diff tracking.
class AnnotationStore
{
public:
    AnnotationStore() = default;

    void Clear();

    uint64_t AllocateStrokeId() noexcept;

    // Adds a completed stroke (assigns an ID if stroke.id == 0 and recomputes bounds).
    uint64_t AddStroke(InkStroke stroke);

    // Erase gesture lifecycle (batches an entire pointer drag into a single Undo entry).
    void BeginEraseGesture();
    bool ApplyWholeStrokeErase(
        uint32_t pageIndex,
        float ax, float ay,
        float bx, float by,
        float eraserRadiusPt);
    bool ApplyPrecisionErase(
        uint32_t pageIndex,
        float ax, float ay,
        float bx, float by,
        float eraserRadiusPt);
    bool EndEraseGesture();

    bool CanUndo() const;
    bool CanRedo() const;
    bool Undo();
    bool Redo();

    bool IsDirty() const;
    size_t TotalStrokeCount() const;
    uint64_t Revision() const noexcept { return m_revision.load(std::memory_order_acquire); }

    // Copy strokes for a given page (fast snapshot for rendering).
    std::vector<InkStroke> GetPageStrokes(uint32_t pageIndex) const;
    bool PageHasStrokes(uint32_t pageIndex) const;

    // Snapshot all current strokes (for Save a Copy, which includes all live strokes).
    std::vector<InkStroke> GetAllStrokesSnapshot() const;

    // Build delta relative to the last committed save on this file.
    AnnotationSavePayload BuildSavePayload() const;
    void MarkSaved(const AnnotationSavePayload& committedPayload);

private:
    struct UndoEntry
    {
        std::vector<InkStroke> removed;
        std::vector<InkStroke> added;
    };

    void RemoveStrokeByIdLocked(uint32_t pageIndex, uint64_t strokeId);
    void InsertStrokeLocked(const InkStroke& stroke);
    void InvalidateRedoAndSaveIndexLocked();

    mutable std::mutex m_mutex;
    std::atomic<uint64_t> m_nextId{ 1 };
    std::atomic<uint64_t> m_revision{ 1 };

    std::unordered_map<uint32_t, std::vector<InkStroke>> m_pages;
    std::vector<UndoEntry> m_undoStack;
    std::vector<UndoEntry> m_redoStack;

    // Tracks which undo stack depth matches the on-disk file, and which /NM annot names are on disk.
    std::optional<size_t> m_savedUndoIndex{ 0 };
    std::unordered_set<std::string> m_committedPdfNames;

    // Active erase gesture scratch state (batched into one UndoEntry on EndEraseGesture).
    bool m_inEraseGesture = false;
    std::unordered_map<uint64_t, InkStroke> m_eraseTouchedOriginals;
    std::unordered_set<uint64_t> m_eraseCreatedIds;
};

} // namespace brink
