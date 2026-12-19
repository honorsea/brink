#include "DocumentWorker.h"

#include <algorithm>

namespace brink
{

DocumentWorker::DocumentWorker(std::unique_ptr<IDocumentEngine> engine)
    : m_engine(std::move(engine))
{
    m_thread = std::thread([this]() { WorkerLoop(); });
}

DocumentWorker::~DocumentWorker()
{
    Shutdown();
}

void DocumentWorker::SetCallbacks(
    OpenCallback onOpen,
    LowResCallback onLowRes,
    TileCallback onTile,
    SaveCallback onSave)
{
    std::lock_guard lock(m_mutex);
    m_onOpen = std::move(onOpen);
    m_onLowRes = std::move(onLowRes);
    m_onTile = std::move(onTile);
    m_onSave = std::move(onSave);
}

void DocumentWorker::SetAuxiliaryCallbacks(
    TextCallback onText,
    OutlineCallback onOutline,
    ThumbnailCallback onThumbnail,
    SearchCallback onSearch)
{
    std::lock_guard lock(m_mutex);
    m_onText = std::move(onText);
    m_onOutline = std::move(onOutline);
    m_onThumbnail = std::move(onThumbnail);
    m_onSearch = std::move(onSearch);
}

void DocumentWorker::SetMilestone4Callbacks(
    PageOpCallback onPageOp,
    PageWidgetsCallback onPageWidgets,
    FormUpdateCallback onFormUpdate)
{
    std::lock_guard lock(m_mutex);
    m_onPageOp = std::move(onPageOp);
    m_onPageWidgets = std::move(onPageWidgets);
    m_onFormUpdate = std::move(onFormUpdate);
}

uint64_t DocumentWorker::RequestOpen(const std::wstring& filePath)
{
    const uint64_t newDocId = m_activeDocId.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    m_searchId.fetch_add(1, std::memory_order_acq_rel);

    {
        std::lock_guard lock(m_mutex);
        std::priority_queue<Job, std::vector<Job>, JobCompare> empty;
        std::swap(m_queue, empty);

        Job job{};
        job.priority = RenderPriority::Open;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::Open;
        job.docId = newDocId;
        job.filePath = filePath;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
    return newDocId;
}

void DocumentWorker::RequestSave(uint64_t docId, SaveRequest request)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::Save;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::Save;
        job.docId = docId;
        job.saveRequest = std::move(request);
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

uint64_t DocumentWorker::BumpGeneration()
{
    return m_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void DocumentWorker::UpdateVisiblePageRange(uint32_t firstPage, uint32_t lastPage) noexcept
{
    m_visibleFirstPage.store(firstPage, std::memory_order_release);
    m_visibleLastPage.store(lastPage, std::memory_order_release);
}

void DocumentWorker::RequestLowResPage(
    uint64_t docId,
    uint32_t pageIndex,
    uint32_t maxDimensionPx,
    RenderPriority priority)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = priority;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::LowRes;
        job.docId = docId;
        job.pageIndex = pageIndex;
        job.maxDimensionPx = maxDimensionPx;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestThumbnail(uint64_t docId, uint32_t pageIndex, uint32_t maxDimensionPx)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::Thumbnail;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::Thumbnail;
        job.docId = docId;
        job.pageIndex = pageIndex;
        job.maxDimensionPx = maxDimensionPx;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestTile(
    uint64_t docId,
    uint64_t generation,
    TileKey key,
    float scale,
    int32_t originXPx,
    int32_t originYPx,
    uint32_t widthPx,
    uint32_t heightPx,
    RenderPriority priority)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = priority;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::Tile;
        job.docId = docId;
        job.generation = generation;
        job.pageIndex = key.pageIndex;
        job.tileKey = key;
        job.scale = scale;
        job.originXPx = originXPx;
        job.originYPx = originYPx;
        job.widthPx = widthPx;
        job.heightPx = heightPx;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestTextExtract(uint64_t docId, uint32_t pageIndex)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::TextExtract;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::TextExtract;
        job.docId = docId;
        job.pageIndex = pageIndex;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestOutline(uint64_t docId)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::Outline;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::Outline;
        job.docId = docId;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

uint64_t DocumentWorker::RequestSearch(uint64_t docId, const std::string& queryUtf8, bool matchCase)
{
    const uint64_t sid = m_searchId.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (queryUtf8.empty())
    {
        return sid;
    }

    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return sid;
        }
        Job job{};
        job.priority = RenderPriority::Search;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::SearchChunk;
        job.docId = docId;
        job.searchId = sid;
        job.searchQuery = queryUtf8;
        job.searchMatchCase = matchCase;
        job.searchNextPage = 0;
        job.searchTotalMatches = 0;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
    return sid;
}

void DocumentWorker::RequestDocumentProperties(uint64_t docId, PropertiesCallback cb)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::TextExtract;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::DocProperties;
        job.docId = docId;
        job.propertiesCallback = std::move(cb);
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::CancelSearch()
{
    m_searchId.fetch_add(1, std::memory_order_acq_rel);
}

void DocumentWorker::RequestPageOp(uint64_t docId, PageOpRequest request)
{
    // Bump generation & cancel search on mutating ops so stale renders don't race past structural edits.
    if (request.kind != PageOpKind::Extract)
    {
        m_generation.fetch_add(1, std::memory_order_acq_rel);
        m_searchId.fetch_add(1, std::memory_order_acq_rel);
    }
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::Save;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::PageOp;
        job.docId = docId;
        job.pageOpRequest = std::move(request);
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestPageWidgets(uint64_t docId, uint32_t pageIndex)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::TextExtract;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::PageWidgets;
        job.docId = docId;
        job.pageIndex = pageIndex;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestSetWidgetValue(
    uint64_t docId,
    uint32_t pageIndex,
    uint32_t widgetIndex,
    std::string valueUtf8,
    bool isToggle)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop || docId != m_activeDocId.load(std::memory_order_acquire))
        {
            return;
        }
        Job job{};
        job.priority = RenderPriority::Save;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::SetWidgetValue;
        job.docId = docId;
        job.pageIndex = pageIndex;
        job.widgetIndex = widgetIndex;
        job.widgetValue = std::move(valueUtf8);
        job.widgetIsToggle = isToggle;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::RequestTrimCache(size_t maxBytes)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop) return;
        Job job{};
        job.priority = RenderPriority::Search;
        job.sequence = m_nextSequence++;
        job.kind = JobKind::TrimCache;
        job.docId = m_activeDocId.load(std::memory_order_acquire);
        job.trimMaxBytes = maxBytes;
        m_queue.push(std::move(job));
    }
    m_cv.notify_one();
}

void DocumentWorker::Shutdown()
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop)
        {
            return;
        }
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_thread.joinable())
    {
        m_thread.join();
    }
}

void DocumentWorker::WorkerLoop()
{
    while (true)
    {
        Job job{};
        OpenCallback onOpen;
        LowResCallback onLowRes;
        TileCallback onTile;
        SaveCallback onSave;
        TextCallback onText;
        OutlineCallback onOutline;
        ThumbnailCallback onThumbnail;
        SearchCallback onSearch;
        PageOpCallback onPageOp;
        PageWidgetsCallback onPageWidgets;
        FormUpdateCallback onFormUpdate;

        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stop || !m_queue.empty(); });
            if (m_stop)
            {
                break;
            }
            job = std::move(const_cast<Job&>(m_queue.top()));
            m_queue.pop();
            onOpen = m_onOpen;
            onLowRes = m_onLowRes;
            onTile = m_onTile;
            onSave = m_onSave;
            onText = m_onText;
            onOutline = m_onOutline;
            onThumbnail = m_onThumbnail;
            onSearch = m_onSearch;
            onPageOp = m_onPageOp;
            onPageWidgets = m_onPageWidgets;
            onFormUpdate = m_onFormUpdate;
        }

        if (job.docId != m_activeDocId.load(std::memory_order_acquire))
        {
            continue;
        }

        if (job.kind == JobKind::Open)
        {
            OpenResult result{};
            result.metadata.filePath = job.filePath;
            result.success = m_engine->Open(job.filePath, result.error);
            if (result.success)
            {
                result.metadata.pageCount = m_engine->PageCount();
                result.metadata.pageSizes = m_engine->GetAllPageSizes();
                result.metadata.hasDigitalSignatures = m_engine->HasDigitalSignatures();
            }

            if (onOpen)
            {
                onOpen(job.docId, std::move(result));
            }

            if (result.success && result.metadata.pageCount > 0)
            {
                LowResResult page1{};
                page1.docId = job.docId;
                page1.pageIndex = 0;
                if (m_engine->RenderLowResPage(0, 384, page1.pixels) && onLowRes)
                {
                    m_initialPage0RenderedDocId = job.docId;
                    onLowRes(std::move(page1));
                }
            }
        }
        else if (job.kind == JobKind::Save)
        {
            SaveResult result{};
            m_engine->SaveWithAnnotations(job.saveRequest, result);
            if (onSave)
            {
                onSave(job.docId, std::move(result), std::move(job.saveRequest.payload));
            }
        }
        else if (job.kind == JobKind::LowRes)
        {
            // Avoid duplicate Page 0 low-res render immediately after Open() already pushed it.
            if (job.pageIndex == 0 && m_initialPage0RenderedDocId == job.docId)
            {
                m_initialPage0RenderedDocId = 0;
                continue;
            }
            const uint32_t visFirst = m_visibleFirstPage.load(std::memory_order_acquire);
            const uint32_t visLast = m_visibleLastPage.load(std::memory_order_acquire);
            const uint32_t keepStart = (visFirst >= 3) ? (visFirst - 3) : 0;
            const uint32_t keepEnd = visLast + 3;
            if (job.pageIndex < keepStart || job.pageIndex > keepEnd)
            {
                continue;
            }

            LowResResult result{};
            result.docId = job.docId;
            result.pageIndex = job.pageIndex;
            m_engine->RenderLowResPage(job.pageIndex, job.maxDimensionPx, result.pixels);
            if (onLowRes)
            {
                onLowRes(std::move(result));
            }
        }
        else if (job.kind == JobKind::Thumbnail)
        {
            ThumbnailResult result{};
            result.docId = job.docId;
            result.pageIndex = job.pageIndex;
            m_engine->RenderLowResPage(job.pageIndex, job.maxDimensionPx, result.pixels);
            if (onThumbnail)
            {
                onThumbnail(std::move(result));
            }
        }
        else if (job.kind == JobKind::Tile)
        {
            if (job.generation != m_generation.load(std::memory_order_acquire))
            {
                continue;
            }

            const uint32_t visFirst = m_visibleFirstPage.load(std::memory_order_acquire);
            const uint32_t visLast = m_visibleLastPage.load(std::memory_order_acquire);
            const uint32_t keepStart = (visFirst >= 2) ? (visFirst - 2) : 0;
            const uint32_t keepEnd = visLast + 2;
            if (job.pageIndex < keepStart || job.pageIndex > keepEnd)
            {
                continue;
            }

            TileResult result{};
            result.docId = job.docId;
            result.key = job.tileKey;
            m_engine->RenderTile(
                job.pageIndex,
                job.scale,
                job.originXPx,
                job.originYPx,
                job.widthPx,
                job.heightPx,
                result.pixels);
            if (onTile)
            {
                onTile(std::move(result));
            }
        }
        else if (job.kind == JobKind::TextExtract)
        {
            TextExtractResult result{};
            result.docId = job.docId;
            result.pageIndex = job.pageIndex;
            m_engine->ExtractPageText(job.pageIndex, result.text);
            if (onText)
            {
                onText(std::move(result));
            }
        }
        else if (job.kind == JobKind::Outline)
        {
            OutlineResult result{};
            result.docId = job.docId;
            m_engine->GetOutline(result.items);
            if (onOutline)
            {
                onOutline(std::move(result));
            }
        }
        else if (job.kind == JobKind::SearchChunk)
        {
            if (job.searchId != m_searchId.load(std::memory_order_acquire))
            {
                continue;
            }

            const uint32_t totalPages = m_engine->PageCount();
            constexpr uint32_t kPagesPerChunk = 8;
            constexpr uint32_t kMaxMatches = 500;

            SearchProgressResult progress{};
            progress.docId = job.docId;
            progress.searchId = job.searchId;
            progress.totalPages = totalPages;

            uint32_t p = job.searchNextPage;
            uint32_t scanned = 0;
            uint32_t totalMatches = job.searchTotalMatches;
            while (p < totalPages && scanned < kPagesPerChunk && totalMatches < kMaxMatches)
            {
                if (job.searchId != m_searchId.load(std::memory_order_acquire))
                {
                    break;
                }
                std::vector<SearchMatch> pageMatches;
                m_engine->SearchPageText(p, job.searchQuery, pageMatches, job.searchMatchCase);
                for (auto& m : pageMatches)
                {
                    if (totalMatches >= kMaxMatches) break;
                    progress.newMatches.push_back(std::move(m));
                    totalMatches++;
                }
                ++p;
                ++scanned;
            }

            if (job.searchId != m_searchId.load(std::memory_order_acquire))
            {
                continue;
            }

            progress.scannedPages = p;
            progress.finished = (p >= totalPages || totalMatches >= kMaxMatches);

            if (onSearch && (!progress.newMatches.empty() || progress.finished))
            {
                onSearch(std::move(progress));
            }

            if (!progress.finished)
            {
                std::lock_guard lock(m_mutex);
                if (!m_stop && job.docId == m_activeDocId.load(std::memory_order_acquire) &&
                    job.searchId == m_searchId.load(std::memory_order_acquire))
                {
                    Job next{};
                    next.priority = RenderPriority::Search;
                    next.sequence = m_nextSequence++;
                    next.kind = JobKind::SearchChunk;
                    next.docId = job.docId;
                    next.searchId = job.searchId;
                    next.searchQuery = std::move(job.searchQuery);
                    next.searchMatchCase = job.searchMatchCase;
                    next.searchNextPage = p;
                    next.searchTotalMatches = totalMatches;
                    m_queue.push(std::move(next));
                }
            }
        }
        else if (job.kind == JobKind::PageOp)
        {
            const auto& req = job.pageOpRequest;
            PageOpResult res{};
            res.docId = job.docId;
            res.kind = req.kind;
            res.pageIndices = req.pageIndices;
            res.rotateDeltaCW = req.rotateDeltaCW;
            res.insertAtIndex = req.insertAtIndex;
            res.path = req.path;
            res.oldPageSizes = m_engine->GetAllPageSizes();

            switch (req.kind)
            {
            case PageOpKind::Reorder:
                res.success = m_engine->ReorderPages(req.pageIndices, res.error);
                break;
            case PageOpKind::Rotate:
                res.success = m_engine->RotatePages(req.pageIndices, req.rotateDeltaCW, res.error);
                break;
            case PageOpKind::Delete:
                res.success = m_engine->DeletePages(req.pageIndices, res.error);
                break;
            case PageOpKind::Merge:
                res.success = m_engine->MergePdf(req.path, req.insertAtIndex, res.insertedCount, res.error);
                break;
            case PageOpKind::Extract:
                res.success = m_engine->ExtractPages(req.pageIndices, req.path, res.error);
                break;
            case PageOpKind::Duplicate:
                res.success = m_engine->DuplicatePages(req.pageIndices, res.error);
                break;
            case PageOpKind::InsertBlank:
                res.success = m_engine->InsertBlankPage(req.insertAtIndex, req.blankWidthPt, req.blankHeightPt, res.error);
                break;
            }

            res.newPageCount = m_engine->PageCount();
            res.newPageSizes = m_engine->GetAllPageSizes();
            res.structureDirty = m_engine->HasUnsavedStructuralOrFormEdits();
            if (onPageOp)
            {
                onPageOp(std::move(res));
            }
        }
        else if (job.kind == JobKind::PageWidgets)
        {
            PageWidgetsResult res{};
            res.docId = job.docId;
            res.pageIndex = job.pageIndex;
            m_engine->GetPageFormFields(job.pageIndex, res.fields);
            if (onPageWidgets)
            {
                onPageWidgets(std::move(res));
            }
        }
        else if (job.kind == JobKind::SetWidgetValue)
        {
            FormUpdateResult res{};
            res.docId = job.docId;
            res.pageIndex = job.pageIndex;
            res.widgetIndex = job.widgetIndex;
            res.success = m_engine->SetFormFieldValue(
                job.pageIndex,
                job.widgetIndex,
                job.widgetValue,
                job.widgetIsToggle,
                res.affectedPages,
                res.error);
            if (res.success)
            {
                m_engine->GetPageFormFields(job.pageIndex, res.refreshedPageFields);
            }
            res.formsDirty = m_engine->HasUnsavedStructuralOrFormEdits();
            if (onFormUpdate)
            {
                onFormUpdate(std::move(res));
            }
        }
        else if (job.kind == JobKind::DocProperties)
        {
            DocumentProperties props{};
            m_engine->GetDocumentProperties(props);
            if (job.propertiesCallback)
            {
                job.propertiesCallback(job.docId, std::move(props));
            }
        }
        else if (job.kind == JobKind::TrimCache)
        {
            m_engine->TrimDisplayListCache(job.trimMaxBytes);
        }
    }
}

} // namespace brink
