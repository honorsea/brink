#include "DocumentWorker.h"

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

uint64_t DocumentWorker::RequestOpen(const std::wstring& filePath)
{
    const uint64_t newDocId = m_activeDocId.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_generation.fetch_add(1, std::memory_order_acq_rel);

    {
        std::lock_guard lock(m_mutex);
        // Clear pending jobs from previous documents.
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
        }

        // Discard jobs for superseded documents.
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

            // Prioritize Page 1 immediately after open so first paint is instant.
            if (result.success && result.metadata.pageCount > 0)
            {
                LowResResult page1{};
                page1.docId = job.docId;
                page1.pageIndex = 0;
                if (m_engine->RenderLowResPage(0, 512, page1.pixels) && onLowRes)
                {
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
            // Cull pages the user already flew past during rapid scrolling so stopping
            // on a distant page paints immediately without draining a stale backlog.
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
                // Always notify even on failure (empty pixels) so pending tracking never leaks.
                onLowRes(std::move(result));
            }
        }
        else if (job.kind == JobKind::Tile)
        {
            // Skip stale tiles when the viewport has zoomed or scrolled away.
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
    }
}

} // namespace brink
