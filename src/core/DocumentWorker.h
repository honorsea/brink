#pragma once

#include "IDocumentEngine.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <variant>

namespace brink
{

enum class RenderPriority : uint8_t
{
    Open = 0, Save = 0, Page1Immediate = 1, VisibleLowRes = 2, TextExtract = 2,
    VisibleTile = 3, Outline = 4, Prefetch = 4, Thumbnail = 5, Search = 6
};

struct TileKey
{
    uint32_t pageIndex = 0;
    uint32_t scaleBucket = 0;
    uint16_t tileX = 0;
    uint16_t tileY = 0;
    bool operator==(const TileKey&) const noexcept = default;
};

struct TileKeyHash
{
    size_t operator()(const TileKey& k) const noexcept
    {
        uint64_t v = (uint64_t(k.pageIndex) << 32) ^ (uint64_t(k.scaleBucket) << 16) ^
                     (uint64_t(k.tileX) << 8) ^ uint64_t(k.tileY);
        v ^= v >> 33; v *= 0xff51afd7ed558ccdULL; v ^= v >> 33;
        return static_cast<size_t>(v);
    }
};

struct OpenResult          { bool success = false; std::string error; DocumentMetadata metadata; };
struct LowResResult        { uint64_t docId = 0; uint32_t pageIndex = 0; PixelBuffer pixels; };
struct ThumbnailResult     { uint64_t docId = 0; uint32_t pageIndex = 0; PixelBuffer pixels; };
struct TileResult          { uint64_t docId = 0; TileKey key{}; PixelBuffer pixels; };
struct TextExtractResult   { uint64_t docId = 0; uint32_t pageIndex = 0; PageTextData text; };
struct OutlineResult       { uint64_t docId = 0; std::vector<OutlineItem> items; };
struct SearchProgressResult
{
    uint64_t docId = 0, searchId = 0;
    std::vector<SearchMatch> newMatches;
    bool finished = false;
    uint32_t scannedPages = 0, totalPages = 0;
};

enum class PageOpKind : uint8_t { Reorder = 0, Rotate, Delete, Merge, Extract, Duplicate, InsertBlank };

struct PageOpRequest
{
    PageOpKind kind = PageOpKind::Reorder;
    std::vector<uint32_t> pageIndices;
    int rotateDeltaCW = 0;
    std::wstring path;
    uint32_t insertAtIndex = 0;
    float blankWidthPt = 595.28f, blankHeightPt = 841.89f;
};

struct PageOpResult
{
    uint64_t docId = 0;
    PageOpKind kind = PageOpKind::Reorder;
    bool success = false;
    std::string error;
    std::vector<uint32_t> pageIndices;
    int rotateDeltaCW = 0;
    uint32_t insertAtIndex = 0, insertedCount = 0;
    std::wstring path;
    std::vector<PageSize> oldPageSizes, newPageSizes;
    uint32_t newPageCount = 0;
    bool structureDirty = false;
};

struct PageWidgetsResult { uint64_t docId = 0; uint32_t pageIndex = 0; std::vector<FormFieldInfo> fields; };
struct FormUpdateResult
{
    uint64_t docId = 0; uint32_t pageIndex = 0, widgetIndex = 0;
    bool success = false; std::string error;
    std::vector<uint32_t> affectedPages;
    std::vector<FormFieldInfo> refreshedPageFields;
    bool formsDirty = false;
};

class DocumentWorker
{
public:
    using OpenCallback        = std::function<void(uint64_t, OpenResult&&)>;
    using LowResCallback      = std::function<void(LowResResult&&)>;
    using TileCallback        = std::function<void(TileResult&&)>;
    using SaveCallback        = std::function<void(uint64_t, SaveResult&&, AnnotationSavePayload&&)>;
    using TextCallback        = std::function<void(TextExtractResult&&)>;
    using OutlineCallback     = std::function<void(OutlineResult&&)>;
    using ThumbnailCallback   = std::function<void(ThumbnailResult&&)>;
    using SearchCallback      = std::function<void(SearchProgressResult&&)>;
    using PageOpCallback      = std::function<void(PageOpResult&&)>;
    using PageWidgetsCallback = std::function<void(PageWidgetsResult&&)>;
    using FormUpdateCallback  = std::function<void(FormUpdateResult&&)>;
    using PropertiesCallback  = std::function<void(uint64_t, DocumentProperties&&)>;
    using PrintRenderCallback = std::function<void(uint32_t pageIndex, PixelBuffer&&)>;

    explicit DocumentWorker(std::unique_ptr<IDocumentEngine> engine);
    ~DocumentWorker();
    DocumentWorker(const DocumentWorker&) = delete;
    DocumentWorker& operator=(const DocumentWorker&) = delete;

    void SetCallbacks(OpenCallback onOpen, LowResCallback onLowRes, TileCallback onTile, SaveCallback onSave = nullptr);
    void SetAuxiliaryCallbacks(TextCallback onText, OutlineCallback onOutline, ThumbnailCallback onThumb, SearchCallback onSearch);
    void SetMilestone4Callbacks(PageOpCallback onPageOp, PageWidgetsCallback onWidgets, FormUpdateCallback onForm);

    uint64_t RequestOpen(const std::wstring& filePath);
    void RequestClose();
    void RequestSave(uint64_t docId, SaveRequest request);
    uint64_t BumpGeneration();
    void UpdateVisiblePageRange(uint32_t firstPage, uint32_t lastPage) noexcept;

    void RequestLowResPage(uint64_t docId, uint32_t pageIndex, uint32_t maxDimPx, RenderPriority p = RenderPriority::VisibleLowRes);
    void RequestThumbnail(uint64_t docId, uint32_t pageIndex, uint32_t maxDimPx = 160);
    void RequestTile(uint64_t docId, uint64_t gen, TileKey key, float scale, int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                     RenderPriority p = RenderPriority::VisibleTile);
    void RequestTextExtract(uint64_t docId, uint32_t pageIndex);
    void RequestOutline(uint64_t docId);
    uint64_t RequestSearch(uint64_t docId, const std::string& queryUtf8, bool matchCase = false);
    void CancelSearch();
    void RequestDocumentProperties(uint64_t docId, PropertiesCallback cb);
    void RequestPageOp(uint64_t docId, PageOpRequest request);
    void RequestPageWidgets(uint64_t docId, uint32_t pageIndex);
    void RequestSetWidgetValue(uint64_t docId, uint32_t pageIndex, uint32_t widgetIndex, std::string valueUtf8, bool isToggle);
    void RequestTrimCache(size_t maxBytes);
    void RequestRenderPageSync(uint64_t docId, uint32_t pageIndex, float scale, PixelBuffer& outPixels);
    void RequestRenderRegionSync(uint64_t docId, uint32_t pageIndex, float scale,
                                 int32_t originXPx, int32_t originYPx, uint32_t widthPx, uint32_t heightPx,
                                 PixelBuffer& outPixels);
    void Shutdown();

private:
    struct OpenJob        { std::wstring filePath; };
    struct CloseJob       {};
    struct SaveJob        { SaveRequest req; };
    struct LowResJob      { uint32_t pageIndex, maxDimPx; };
    struct ThumbJob       { uint32_t pageIndex, maxDimPx; };
    struct TileJob        { TileKey key; float scale; int32_t ox, oy; uint32_t w, h; };
    struct TextJob        { uint32_t pageIndex; };
    struct OutlineJob     {};
    struct SearchChunkJob { uint64_t searchId; std::string query; bool matchCase; uint32_t nextPage, totalMatches; };
    struct PageOpJob      { PageOpRequest req; };
    struct WidgetsJob     { uint32_t pageIndex; };
    struct SetWidgetJob   { uint32_t pageIndex, widgetIndex; std::string value; bool isToggle; };
    struct PropsJob       { PropertiesCallback cb; };
    struct TrimJob        { size_t maxBytes; };
    struct SyncRenderJob  { uint32_t pageIndex; float scale; int32_t ox, oy; uint32_t w, h; PixelBuffer* out; std::condition_variable* doneCv; bool* done; std::mutex* doneMtx; };

    using JobPayload = std::variant<
        OpenJob, CloseJob, SaveJob, LowResJob, ThumbJob, TileJob, TextJob, OutlineJob,
        SearchChunkJob, PageOpJob, WidgetsJob, SetWidgetJob, PropsJob, TrimJob, SyncRenderJob>;

    struct Job
    {
        RenderPriority priority = RenderPriority::Prefetch;
        uint64_t sequence = 0, docId = 0, generation = 0;
        JobPayload payload;
    };
    struct JobCompare
    {
        bool operator()(const Job& a, const Job& b) const noexcept
        {
            return (a.priority != b.priority) ? (uint8_t(a.priority) > uint8_t(b.priority)) : (a.sequence > b.sequence);
        }
    };

    void Enqueue(RenderPriority p, uint64_t docId, uint64_t gen, JobPayload&& payload);
    void WorkerLoop();

    std::unique_ptr<IDocumentEngine> m_engine;
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::priority_queue<Job, std::vector<Job>, JobCompare> m_queue;
    bool m_stop = false;
    uint64_t m_nextSequence = 1;
    std::atomic<uint64_t> m_activeDocId{ 0 };
    std::atomic<uint64_t> m_generation{ 1 };
    std::atomic<uint64_t> m_searchId{ 0 };
    std::atomic<uint32_t> m_visibleFirstPage{ 0 };
    std::atomic<uint32_t> m_visibleLastPage{ 0 };
    uint64_t m_initialPage0RenderedDocId = 0;

    OpenCallback m_onOpen; LowResCallback m_onLowRes; TileCallback m_onTile; SaveCallback m_onSave;
    TextCallback m_onText; OutlineCallback m_onOutline; ThumbnailCallback m_onThumbnail; SearchCallback m_onSearch;
    PageOpCallback m_onPageOp; PageWidgetsCallback m_onPageWidgets; FormUpdateCallback m_onFormUpdate;
};

} // namespace brink
