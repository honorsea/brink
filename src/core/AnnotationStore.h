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

class AnnotationStore
{
public:
    AnnotationStore() = default;

    void Clear();
    uint64_t AllocateStrokeId() noexcept;

    // Ink strokes + ClearInk (undoable) + Auto-Shape replacement (undoable)
    uint64_t AddStroke(InkStroke stroke);
    uint64_t UpdateStrokeFull(uint64_t id, const InkStroke& updated);
    bool RemoveStroke(uint64_t id);
    bool TryGetStroke(uint64_t id, InkStroke& out) const;
    std::optional<uint64_t> HitTestStroke(uint32_t pageIndex, float xPt, float yPt, float pad = 6.0f) const;
    size_t ClearInk(std::optional<uint32_t> pageIndex = std::nullopt);
    uint64_t ReplaceStrokeWithShape(uint64_t strokeId, ShapeAnnot shape);
    std::vector<InkStroke> GetPageStrokes(uint32_t pageIndex) const;
    std::vector<InkStroke> GetAllStrokesSnapshot() const;

    // Smart text /Highlight
    uint64_t AddHighlight(HighlightAnnot highlight);
    bool RemoveHighlight(uint64_t id);
    std::vector<HighlightAnnot> GetPageHighlights(uint32_t pageIndex) const;

    // /FreeText
    uint64_t AddFreeText(FreeTextAnnot ft);
    bool UpdateFreeTextFull(uint64_t id, const FreeTextAnnot& updated);
    bool RemoveFreeText(uint64_t id);
    std::vector<FreeTextAnnot> GetPageFreeTexts(uint32_t pageIndex) const;
    bool TryGetFreeText(uint64_t id, FreeTextAnnot& out) const;
    std::optional<uint64_t> HitTestFreeText(uint32_t pageIndex, float xPt, float yPt, float pad = 2.0f) const;

    // /Text sticky note
    uint64_t AddStickyNote(StickyNoteAnnot note);
    bool UpdateStickyNote(uint64_t id, const std::string& newText);
    bool RemoveStickyNote(uint64_t id);
    std::vector<StickyNoteAnnot> GetPageStickyNotes(uint32_t pageIndex) const;
    bool TryGetStickyNote(uint64_t id, StickyNoteAnnot& out) const;
    std::optional<uint64_t> HitTestStickyNote(uint32_t pageIndex, float xPt, float yPt, float pad = 4.0f) const;

    // Vector Shapes
    uint64_t AddShape(ShapeAnnot shape);
    uint64_t UpdateShapeFull(uint64_t id, const ShapeAnnot& updated);
    bool RemoveShape(uint64_t id);
    std::vector<ShapeAnnot> GetPageShapes(uint32_t pageIndex) const;
    bool TryGetShape(uint64_t id, ShapeAnnot& out) const;
    std::optional<uint64_t> HitTestShape(uint32_t pageIndex, float xPt, float yPt, float pad = 6.0f) const;

    // Unified sidebar summary & removal
    bool RemoveMarkup(MarkupKind kind, uint64_t id);
    std::vector<MarkupSummary> GetAllMarkupSummaries() const;

    // Gesture-batched erasing
    void BeginEraseGesture();
    bool ApplyWholeStrokeErase(uint32_t pageIndex, float ax, float ay, float bx, float by, float eraserRadiusPt);
    bool ApplyPrecisionErase(uint32_t pageIndex, float ax, float ay, float bx, float by, float eraserRadiusPt);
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

    void RemapPages(const std::vector<uint32_t>& newToOld);
    void RotatePageAnnotations(uint32_t pageIndex, int deltaDegreesCW, float oldWidthPt, float oldHeightPt);

    AnnotationSavePayload BuildSavePayload() const;
    AnnotationSavePayload BuildFullCopyPayload() const;
    void MarkSaved(const AnnotationSavePayload& committedPayload);

private:
    template <typename T>
    using PageMap = std::unordered_map<uint32_t, std::vector<T>>;

    struct UndoEntry
    {
        std::vector<InkStroke> removedStrokes, addedStrokes;
        std::vector<HighlightAnnot> removedHighlights, addedHighlights;
        std::vector<FreeTextAnnot> removedFreeTexts, addedFreeTexts;
        std::vector<StickyNoteAnnot> removedNotes, addedNotes;
        std::vector<ShapeAnnot> removedShapes, addedShapes;
    };

    template <typename T> uint64_t AddItem(PageMap<T>& map, std::vector<T> UndoEntry::*addedField, T item);
    template <typename T> bool RemoveItemById(PageMap<T>& map, std::vector<T> UndoEntry::*removedField, uint64_t id);
    template <typename T> void EraseByIdLocked(PageMap<T>& map, uint32_t pageIndex, uint64_t id);
    template <typename T> std::vector<T> GetPageItems(const PageMap<T>& map, uint32_t pageIndex) const;
    template <typename T> bool TryGetItem(const PageMap<T>& map, uint64_t id, T& out) const;
    template <typename T, typename Pred>
    std::optional<uint64_t> HitTestItem(const PageMap<T>& map, uint32_t pageIndex, Pred&& pred) const;
    template <typename T>
    void RemapMapLocked(PageMap<T>& map, const std::unordered_map<uint32_t, uint32_t>& oldToNew,
                        std::unordered_set<std::string>& dropped);
    template <typename T>
    static void CollectSaveItems(const PageMap<T>& map, std::vector<T>& outAdd,
                                 std::unordered_set<std::string>& allLive,
                                 const std::unordered_set<std::string>* committed);
    template <typename T, typename Pred>
    bool EraseMatchingLocked(PageMap<T>& map, uint32_t pageIndex, Pred&& pred,
                             std::unordered_map<uint64_t, T>& touched,
                             std::vector<T>& standaloneRemoved,
                             const std::unordered_set<uint64_t>* skipIfCreated = nullptr);

    void ApplyUndoEntryLocked(const UndoEntry& e, bool isRedo);
    void PushUndoLocked(UndoEntry&& e);
    void FlushEraseGestureLocked();
    void ClearEraseScratchLocked();
    void InvalidateRedoAndSaveIndexLocked();
    void UpdateTotalCountLocked() noexcept;

    mutable std::mutex m_mutex;
    std::atomic<uint64_t> m_nextId{ 1 };
    std::atomic<uint64_t> m_revision{ 1 };
    std::atomic<size_t> m_totalCount{ 0 };

    PageMap<InkStroke> m_pages;
    PageMap<HighlightAnnot> m_highlights;
    PageMap<FreeTextAnnot> m_freeTexts;
    PageMap<StickyNoteAnnot> m_notes;
    PageMap<ShapeAnnot> m_shapes;

    std::vector<UndoEntry> m_undoStack;
    std::vector<UndoEntry> m_redoStack;
    std::optional<size_t> m_savedUndoIndex{ 0 };
    std::unordered_set<std::string> m_committedPdfNames;

    bool m_inEraseGesture = false;
    std::unordered_map<uint64_t, InkStroke> m_eraseTouchedOriginals;
    std::unordered_map<uint64_t, HighlightAnnot> m_eraseTouchedHighlights;
    std::unordered_map<uint64_t, ShapeAnnot> m_eraseTouchedShapes;
    std::unordered_set<uint64_t> m_eraseCreatedIds;
};

} // namespace brink
