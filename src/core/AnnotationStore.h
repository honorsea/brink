#pragma once

#include "InkTypes.h"
#include "MarkupTypes.h"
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
    std::vector<HighlightAnnot> highlightsToAdd;
    std::vector<FreeTextAnnot> freeTextsToAdd;
    std::vector<StickyNoteAnnot> stickyNotesToAdd;
    std::vector<ShapeAnnot> shapesToAdd;
    std::unordered_set<std::string> allLiveAnnotNames;
    size_t undoIndexAtSnapshot = 0;
};

// Thread-safe per-document markup store with Undo/Redo stack, whole-stroke & precision
// erasing gestures, text highlights, text boxes, sticky notes, and exact multi-save diff tracking.
class AnnotationStore
{
public:
    AnnotationStore() = default;

    void Clear();

    uint64_t AllocateStrokeId() noexcept;

    // Ink strokes
    uint64_t AddStroke(InkStroke stroke);

    // Smart text-snapping /Highlight annotations
    uint64_t AddHighlight(HighlightAnnot highlight);
    bool RemoveHighlight(uint64_t id);
    std::vector<HighlightAnnot> GetPageHighlights(uint32_t pageIndex) const;
    std::vector<HighlightAnnot> GetAllHighlightsSnapshot() const;
    bool PageHasHighlights(uint32_t pageIndex) const;

    // /FreeText text box annotations
    uint64_t AddFreeText(FreeTextAnnot ft);
    bool UpdateFreeText(uint64_t id, const std::string& newText, const PdfRect& newRect);
    bool UpdateFreeTextFull(uint64_t id, const FreeTextAnnot& updated);
    bool RemoveFreeText(uint64_t id);
    std::vector<FreeTextAnnot> GetPageFreeTexts(uint32_t pageIndex) const;
    std::vector<FreeTextAnnot> GetAllFreeTextsSnapshot() const;
    bool TryGetFreeText(uint64_t id, FreeTextAnnot& out) const;
    std::optional<uint64_t> HitTestFreeText(uint32_t pageIndex, float xPt, float yPt, float pad = 2.0f) const;

    // /Text sticky note pin annotations
    uint64_t AddStickyNote(StickyNoteAnnot note);
    bool UpdateStickyNote(uint64_t id, const std::string& newText);
    bool RemoveStickyNote(uint64_t id);
    std::vector<StickyNoteAnnot> GetPageStickyNotes(uint32_t pageIndex) const;
    std::vector<StickyNoteAnnot> GetAllStickyNotesSnapshot() const;
    bool TryGetStickyNote(uint64_t id, StickyNoteAnnot& out) const;
    std::optional<uint64_t> HitTestStickyNote(uint32_t pageIndex, float xPt, float yPt, float pad = 4.0f) const;

    // Vector Shape annotations (Rectangle / RoundedRect / Ellipse / Line / Arrow)
    uint64_t AddShape(ShapeAnnot shape);
    bool RemoveShape(uint64_t id);
    std::vector<ShapeAnnot> GetPageShapes(uint32_t pageIndex) const;
    std::vector<ShapeAnnot> GetAllShapesSnapshot() const;
    std::optional<uint64_t> HitTestShape(uint32_t pageIndex, float xPt, float yPt, float pad = 6.0f) const;

    // Unified delete by MarkupKind + id (for Annotations sidebar list).
    bool RemoveMarkup(MarkupKind kind, uint64_t id);
    std::vector<MarkupSummary> GetAllMarkupSummaries() const;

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
    bool HasAnyAnnotations() const noexcept { return m_totalCount.load(std::memory_order_acquire) > 0; }
    size_t TotalStrokeCount() const;
    size_t TotalMarkupCount() const;
    uint64_t Revision() const noexcept { return m_revision.load(std::memory_order_acquire); }

    // Copy strokes for a given page (fast snapshot for rendering).
    std::vector<InkStroke> GetPageStrokes(uint32_t pageIndex) const;
    bool PageHasStrokes(uint32_t pageIndex) const;

    // Snapshot all current strokes (for Save a Copy, which includes all live strokes).
    std::vector<InkStroke> GetAllStrokesSnapshot() const;

    // Structural page edits (called in lockstep with MuPdfEngine page ops).
    // `newToOld` maps each new page index to its old page index (or kInvalidPageIndex for newly merged pages).
    void RemapPages(const std::vector<uint32_t>& newToOld);
    void RotatePageAnnotations(uint32_t pageIndex, int deltaDegreesCW, float oldWidthPt, float oldHeightPt);

    // Build delta relative to the last committed save on this file.
    AnnotationSavePayload BuildSavePayload() const;
    // Build full live snapshot payload (for Save a Copy).
    AnnotationSavePayload BuildFullCopyPayload() const;
    void MarkSaved(const AnnotationSavePayload& committedPayload);

private:
    struct UndoEntry
    {
        std::vector<InkStroke> removedStrokes;
        std::vector<InkStroke> addedStrokes;
        std::vector<HighlightAnnot> removedHighlights;
        std::vector<HighlightAnnot> addedHighlights;
        std::vector<FreeTextAnnot> removedFreeTexts;
        std::vector<FreeTextAnnot> addedFreeTexts;
        std::vector<StickyNoteAnnot> removedNotes;
        std::vector<StickyNoteAnnot> addedNotes;
        std::vector<ShapeAnnot> removedShapes;
        std::vector<ShapeAnnot> addedShapes;
    };

    void RemoveStrokeByIdLocked(uint32_t pageIndex, uint64_t strokeId);
    void RemoveHighlightByIdLocked(uint32_t pageIndex, uint64_t id);
    void RemoveFreeTextByIdLocked(uint32_t pageIndex, uint64_t id);
    void RemoveNoteByIdLocked(uint32_t pageIndex, uint64_t id);
    void RemoveShapeByIdLocked(uint32_t pageIndex, uint64_t id);
    void InsertStrokeLocked(const InkStroke& stroke);
    void InvalidateRedoAndSaveIndexLocked();
    void UpdateTotalCountLocked() noexcept;

    mutable std::mutex m_mutex;
    std::atomic<uint64_t> m_nextId{ 1 };
    std::atomic<uint64_t> m_revision{ 1 };
    std::atomic<size_t> m_totalCount{ 0 };

    std::unordered_map<uint32_t, std::vector<InkStroke>> m_pages;
    std::unordered_map<uint32_t, std::vector<HighlightAnnot>> m_highlights;
    std::unordered_map<uint32_t, std::vector<FreeTextAnnot>> m_freeTexts;
    std::unordered_map<uint32_t, std::vector<StickyNoteAnnot>> m_notes;
    std::unordered_map<uint32_t, std::vector<ShapeAnnot>> m_shapes;

    std::vector<UndoEntry> m_undoStack;
    std::vector<UndoEntry> m_redoStack;

    // Tracks which undo stack depth matches the on-disk file, and which /NM annot names are on disk.
    std::optional<size_t> m_savedUndoIndex{ 0 };
    std::unordered_set<std::string> m_committedPdfNames;

    // Active erase gesture scratch state (batched into one UndoEntry on EndEraseGesture).
    bool m_inEraseGesture = false;
    std::unordered_map<uint64_t, InkStroke> m_eraseTouchedOriginals;
    std::unordered_map<uint64_t, HighlightAnnot> m_eraseTouchedHighlights;
    std::unordered_map<uint64_t, ShapeAnnot> m_eraseTouchedShapes;
    std::unordered_set<uint64_t> m_eraseCreatedIds;
};

} // namespace brink
