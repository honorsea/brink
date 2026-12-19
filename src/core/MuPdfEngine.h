#pragma once

#include "IDocumentEngine.h"

#include <list>
#include <string>
#include <unordered_map>
#include <unordered_set>

struct fz_context;
struct fz_document;
struct fz_display_list;
struct pdf_document;

namespace brink
{

class MuPdfEngine final : public IDocumentEngine
{
public:
    static constexpr size_t kDefaultDisplayListBudgetBytes = 96ull * 1024ull * 1024ull; // 96 MB (~360 parsed pages)
    static constexpr size_t kMaxCachedTextPages = 16;

    explicit MuPdfEngine(size_t displayListBudgetBytes = kDefaultDisplayListBudgetBytes);
    ~MuPdfEngine() override;

    MuPdfEngine(const MuPdfEngine&) = delete;
    MuPdfEngine& operator=(const MuPdfEngine&) = delete;

    bool Open(const std::wstring& filePath, std::string& outError) override;
    void Close() override;
    bool IsOpen() const override;

    uint32_t PageCount() const override;
    PageSize GetPageSize(uint32_t pageIndex) const override;
    const std::vector<PageSize>& GetAllPageSizes() const override;
    bool HasDigitalSignatures() const override;

    bool RenderTile(
        uint32_t pageIndex,
        float scale,
        int32_t originXPx,
        int32_t originYPx,
        uint32_t widthPx,
        uint32_t heightPx,
        PixelBuffer& outPixels) override;

    bool RenderLowResPage(
        uint32_t pageIndex,
        uint32_t maxDimensionPx,
        PixelBuffer& outPixels) override;

    bool ExtractPageText(uint32_t pageIndex, PageTextData& outText) override;

    bool SearchPageText(
        uint32_t pageIndex,
        const std::string& queryUtf8,
        std::vector<SearchMatch>& outMatches,
        bool matchCase = false) override;

    bool GetOutline(std::vector<OutlineItem>& outOutline) override;

    bool SaveWithAnnotations(const SaveRequest& request, SaveResult& outResult) override;
    void SetHiddenAnnotNames(std::unordered_set<std::string> names) override;

    // Structural page ops
    bool ReorderPages(const std::vector<uint32_t>& newToOld, std::string& outError) override;
    bool RotatePages(const std::vector<uint32_t>& pageIndices, int deltaDegreesCW, std::string& outError) override;
    bool DeletePages(const std::vector<uint32_t>& pageIndices, std::string& outError) override;
    bool MergePdf(const std::wstring& srcPath, uint32_t insertAtIndex, uint32_t& outInsertedCount, std::string& outError) override;
    bool ExtractPages(const std::vector<uint32_t>& pageIndices, const std::wstring& targetPath, std::string& outError) override;
    bool DuplicatePages(const std::vector<uint32_t>& pageIndices, std::string& outError) override;
    bool InsertBlankPage(uint32_t insertAtIndex, float widthPt, float heightPt, std::string& outError) override;
    bool GetDocumentProperties(DocumentProperties& outProps) const override;

    // Lightweight AcroForms
    bool GetPageFormFields(uint32_t pageIndex, std::vector<FormFieldInfo>& outFields) override;
    bool SetFormFieldValue(
        uint32_t pageIndex,
        uint32_t widgetIndex,
        const std::string& valueUtf8,
        bool isToggle,
        std::vector<uint32_t>& outAffectedPages,
        std::string& outError) override;

    bool HasUnsavedStructuralOrFormEdits() const override { return m_structureDirty || m_formsDirty; }

    size_t DisplayListCacheBytes() const override;
    void TrimDisplayListCache(size_t maxBytes) override;

private:
    struct CachedDisplayList
    {
        uint32_t pageIndex = 0;
        fz_display_list* list = nullptr;
        size_t estimatedBytes = 0;
    };

    struct CachedTextPage
    {
        uint32_t pageIndex = 0;
        PageTextData data;
    };

    bool OpenInternal(const std::wstring& filePath, bool preserveSessionState, std::string& outError);
    void RefreshPageMetrics();
    void InvalidatePageCaches(uint32_t pageIndex);
    bool DetectDigitalSignatures(pdf_document* pdfDoc) const;
    fz_display_list* GetOrCreateDisplayList(uint32_t pageIndex);
    const PageTextData* GetOrCreateTextPage(uint32_t pageIndex);
    void EvictToBudget(size_t maxBytes);
    void ClearCache();

    fz_context* m_ctx = nullptr;
    fz_document* m_doc = nullptr;
    std::wstring m_filePath;
    bool m_hasDigitalSignatures = false;
    bool m_structureDirty = false;
    bool m_formsDirty = false;
    std::vector<PageSize> m_pageSizes;
    std::vector<std::pair<float, float>> m_pageOrigins; // MediaBox/CropBox (x0, y0) per page

    // Tracks in-session saved annotation names -> pageIndex so deletes don't scan all pages.
    std::unordered_map<std::string, uint32_t> m_savedAnnotPages;
    // Live-edited annotation /NM names suppressed from MuPDF rendering to avoid double-blending.
    std::unordered_set<std::string> m_hiddenAnnotNames;

    size_t m_budgetBytes = kDefaultDisplayListBudgetBytes;
    size_t m_cachedBytes = 0;

    // Display list LRU cache: front = MRU, back = LRU
    std::list<CachedDisplayList> m_lruList;
    std::unordered_map<uint32_t, std::list<CachedDisplayList>::iterator> m_lruMap;

    // On-demand structured text LRU cache (max 16 pages)
    std::list<CachedTextPage> m_textLruList;
    std::unordered_map<uint32_t, std::list<CachedTextPage>::iterator> m_textLruMap;
};

} // namespace brink
