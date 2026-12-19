#pragma once

#include "AnnotationStore.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace brink
{

struct PageSize
{
    float widthPt = 612.0f;   // 8.5 in at 72 DPI
    float heightPt = 792.0f;  // 11.0 in at 72 DPI
};

// Premultiplied BGRA8 buffer ready for direct Direct2D/D3D11 upload.
struct PixelBuffer
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    std::vector<uint8_t> bgra;

    bool Empty() const noexcept
    {
        return width == 0 || height == 0 || bgra.empty();
    }
};

struct DocumentMetadata
{
    std::wstring filePath;
    uint32_t pageCount = 0;
    std::vector<PageSize> pageSizes;
    bool hasDigitalSignatures = false;
};

struct SaveRequest
{
    std::wstring targetPath;       // Empty => save in-place over opened document
    bool saveAsCopy = false;       // True => write to targetPath without replacing opened doc
    AnnotationSavePayload payload; // Delta for in-place save, or all live markups for copy
};

struct SaveResult
{
    bool success = false;
    bool incremental = false;
    bool savedAsCopy = false;
    std::wstring savedPath;
    std::string error;
};

// Abstract document engine boundary (MuPDF in v1; EPUB/CBZ/XPS in v2+).
// Implementations are single-thread-affine (owned by DocumentWorker).
class IDocumentEngine
{
public:
    virtual ~IDocumentEngine() = default;

    virtual bool Open(const std::wstring& filePath, std::string& outError) = 0;
    virtual void Close() = 0;
    virtual bool IsOpen() const = 0;

    virtual uint32_t PageCount() const = 0;
    virtual PageSize GetPageSize(uint32_t pageIndex) const = 0;
    virtual const std::vector<PageSize>& GetAllPageSizes() const = 0;
    virtual bool HasDigitalSignatures() const = 0;

    // Render a pixel rectangle of a page at `scale` (pixels per 72-DPI PDF point).
    // `originXPx` / `originYPx` are in scaled page pixel coordinates.
    virtual bool RenderTile(
        uint32_t pageIndex,
        float scale,
        int32_t originXPx,
        int32_t originYPx,
        uint32_t widthPx,
        uint32_t heightPx,
        PixelBuffer& outPixels) = 0;

    // Render a low-resolution full-page bitmap (Pass 1, zero white flash, or sidebar thumbnail).
    virtual bool RenderLowResPage(
        uint32_t pageIndex,
        uint32_t maxDimensionPx,
        PixelBuffer& outPixels) = 0;

    // On-demand structured text extraction (never parsed eagerly on open).
    virtual bool ExtractPageText(uint32_t pageIndex, PageTextData& outText) = 0;

    // Substring search on a single page (returns quads + context snippets).
    virtual bool SearchPageText(
        uint32_t pageIndex,
        const std::string& queryUtf8,
        std::vector<SearchMatch>& outMatches,
        bool matchCase = false) = 0;

    // Load PDF Table of Contents (outline) flattened with depth.
    virtual bool GetOutline(std::vector<OutlineItem>& outOutline) = 0;

    // Serialize /Ink, /Highlight, /FreeText, and /Text annotations and atomically save.
    virtual bool SaveWithAnnotations(const SaveRequest& request, SaveResult& outResult) = 0;

    // Hide in-session live-edited annotations by /NM name during page display-list rendering
    // so saved markups remain editable/undoable without double-rendering.
    virtual void SetHiddenAnnotNames(std::unordered_set<std::string> names) = 0;

    // --- Milestone 4: Structural Page Operations ---
    // `newToOld` must be a permutation of [0, PageCount()).
    virtual bool ReorderPages(const std::vector<uint32_t>& /*newToOld*/, std::string& outError)
    {
        outError = "Page reordering is not supported for this document format.";
        return false;
    }

    virtual bool RotatePages(const std::vector<uint32_t>& /*pageIndices*/, int /*deltaDegreesCW*/, std::string& outError)
    {
        outError = "Page rotation is not supported for this document format.";
        return false;
    }

    virtual bool DeletePages(const std::vector<uint32_t>& /*pageIndices*/, std::string& outError)
    {
        outError = "Page deletion is not supported for this document format.";
        return false;
    }

    virtual bool MergePdf(const std::wstring& /*srcPath*/, uint32_t /*insertAtIndex*/, uint32_t& outInsertedCount, std::string& outError)
    {
        outInsertedCount = 0;
        outError = "PDF merging is not supported for this document format.";
        return false;
    }

    virtual bool ExtractPages(const std::vector<uint32_t>& /*pageIndices*/, const std::wstring& /*targetPath*/, std::string& outError)
    {
        outError = "Page extraction is not supported for this document format.";
        return false;
    }

    virtual bool DuplicatePages(const std::vector<uint32_t>& /*pageIndices*/, std::string& outError)
    {
        outError = "Page duplication is not supported for this document format.";
        return false;
    }

    virtual bool InsertBlankPage(uint32_t /*insertAtIndex*/, float /*widthPt*/, float /*heightPt*/, std::string& outError)
    {
        outError = "Inserting blank pages is not supported for this document format.";
        return false;
    }

    virtual bool GetDocumentProperties(DocumentProperties& outProps) const
    {
        outProps = DocumentProperties{};
        outProps.pageCount = PageCount();
        outProps.hasDigitalSignatures = HasDigitalSignatures();
        return true;
    }

    // --- Milestone 4: Lightweight AcroForms (No JS / XFA) ---
    virtual bool GetPageFormFields(uint32_t /*pageIndex*/, std::vector<FormFieldInfo>& outFields)
    {
        outFields.clear();
        return true;
    }

    virtual bool SetFormFieldValue(
        uint32_t /*pageIndex*/,
        uint32_t /*widgetIndex*/,
        const std::string& /*valueUtf8*/,
        bool /*isToggle*/,
        std::vector<uint32_t>& outAffectedPages,
        std::string& outError)
    {
        outAffectedPages.clear();
        outError = "Form editing is not supported for this document format.";
        return false;
    }

    virtual bool HasUnsavedStructuralOrFormEdits() const { return false; }

    virtual size_t DisplayListCacheBytes() const = 0;
    virtual void TrimDisplayListCache(size_t maxBytes) = 0;
    virtual void RequestAbort() noexcept {}
    virtual void ResetAbort() noexcept {}
};

} // namespace brink
