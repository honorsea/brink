#include "DocumentWorker.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace brink
{

DocumentWorker::DocumentWorker(std::unique_ptr<IDocumentEngine> engine)
    : m_engine(std::move(engine))
{
    m_thread = std::thread(&DocumentWorker::WorkerLoop, this);
}

DocumentWorker::~DocumentWorker() { Shutdown(); }

void DocumentWorker::SetCallbacks(OpenCallback o, LowResCallback l, TileCallback t, SaveCallback s)
{
    std::lock_guard lock(m_mutex);
    m_onOpen = std::move(o); m_onLowRes = std::move(l); m_onTile = std::move(t); m_onSave = std::move(s);
}

void DocumentWorker::SetAuxiliaryCallbacks(TextCallback tx, OutlineCallback ol, ThumbnailCallback th, SearchCallback sc)
{
    std::lock_guard lock(m_mutex);
    m_onText = std::move(tx); m_onOutline = std::move(ol); m_onThumbnail = std::move(th); m_onSearch = std::move(sc);
}

void DocumentWorker::SetMilestone4Callbacks(PageOpCallback po, PageWidgetsCallback pw, FormUpdateCallback fu)
{
    std::lock_guard lock(m_mutex);
    m_onPageOp = std::move(po); m_onPageWidgets = std::move(pw); m_onFormUpdate = std::move(fu);
}

void DocumentWorker::Enqueue(RenderPriority p, uint64_t docId, uint64_t gen, JobPayload&& payload)
{
    {
        std::lock_guard lock(m_mutex);
        if (m_stop) return;
        m_queue.push(Job{ p, m_nextSequence++, docId, gen, std::move(payload) });
    }
    m_cv.notify_one();
}

uint64_t DocumentWorker::RequestOpen(const std::wstring& filePath)
{
    const uint64_t docId = m_activeDocId.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    m_searchId.fetch_add(1, std::memory_order_acq_rel);
    m_visibleFirstPage.store(0, std::memory_order_relaxed);
    m_visibleLastPage.store(0, std::memory_order_relaxed);
    if (m_engine) m_engine->RequestAbort();
    Enqueue(RenderPriority::Open, docId, 0, OpenJob{ filePath });
    return docId;
}

void DocumentWorker::RequestClose()
{
    m_activeDocId.fetch_add(1, std::memory_order_acq_rel);
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    m_searchId.fetch_add(1, std::memory_order_acq_rel);
    if (m_engine) m_engine->RequestAbort();
    Enqueue(RenderPriority::Open, 0, 0, CloseJob{});
}

void DocumentWorker::RequestSave(uint64_t docId, SaveRequest req) { Enqueue(RenderPriority::Save, docId, 0, SaveJob{ std::move(req) }); }
uint64_t DocumentWorker::BumpGeneration() { return m_generation.fetch_add(1, std::memory_order_acq_rel) + 1; }
void DocumentWorker::UpdateVisiblePageRange(uint32_t first, uint32_t last) noexcept
{
    m_visibleFirstPage.store(first, std::memory_order_relaxed);
    m_visibleLastPage.store(last, std::memory_order_relaxed);
}

void DocumentWorker::RequestLowResPage(uint64_t d, uint32_t p, uint32_t maxDim, RenderPriority prio) { Enqueue(prio, d, 0, LowResJob{ p, maxDim }); }
void DocumentWorker::RequestThumbnail(uint64_t d, uint32_t p, uint32_t maxDim) { Enqueue(RenderPriority::Thumbnail, d, 0, ThumbJob{ p, maxDim }); }
void DocumentWorker::RequestTile(uint64_t d, uint64_t gen, TileKey k, float sc, int32_t ox, int32_t oy, uint32_t w, uint32_t h, RenderPriority prio)
{
    Enqueue(prio, d, gen, TileJob{ k, sc, ox, oy, w, h });
}
void DocumentWorker::RequestTextExtract(uint64_t d, uint32_t p) { Enqueue(RenderPriority::TextExtract, d, 0, TextJob{ p }); }
void DocumentWorker::RequestOutline(uint64_t d) { Enqueue(RenderPriority::Outline, d, 0, OutlineJob{}); }

uint64_t DocumentWorker::RequestSearch(uint64_t docId, const std::string& queryUtf8, bool matchCase)
{
    const uint64_t sid = m_searchId.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (!queryUtf8.empty())
        Enqueue(RenderPriority::Search, docId, 0, SearchChunkJob{ sid, queryUtf8, matchCase, 0, 0 });
    return sid;
}

void DocumentWorker::CancelSearch() { m_searchId.fetch_add(1, std::memory_order_acq_rel); }
void DocumentWorker::RequestDocumentProperties(uint64_t d, PropertiesCallback cb) { Enqueue(RenderPriority::Outline, d, 0, PropsJob{ std::move(cb) }); }
void DocumentWorker::RequestPageOp(uint64_t d, PageOpRequest req) { Enqueue(RenderPriority::Save, d, 0, PageOpJob{ std::move(req) }); }
void DocumentWorker::RequestPageWidgets(uint64_t d, uint32_t p) { Enqueue(RenderPriority::TextExtract, d, 0, WidgetsJob{ p }); }
void DocumentWorker::RequestSetWidgetValue(uint64_t d, uint32_t p, uint32_t w, std::string val, bool tog)
{
    Enqueue(RenderPriority::TextExtract, d, 0, SetWidgetJob{ p, w, std::move(val), tog });
}
void DocumentWorker::RequestTrimCache(size_t maxBytes) { Enqueue(RenderPriority::Prefetch, 0, 0, TrimJob{ maxBytes }); }

void DocumentWorker::RequestRenderPageSync(uint64_t docId, uint32_t pageIndex, float scale, PixelBuffer& outPixels)
{
    RequestRenderRegionSync(docId, pageIndex, scale, 0, 0, 0, 0, outPixels);
}

void DocumentWorker::RequestRenderRegionSync(uint64_t docId, uint32_t pageIndex, float scale,
                                             int32_t ox, int32_t oy, uint32_t w, uint32_t h,
                                             PixelBuffer& outPixels)
{
    std::mutex doneMtx;
    std::condition_variable doneCv;
    bool done = false;
    Enqueue(RenderPriority::Page1Immediate, docId, 0, SyncRenderJob{ pageIndex, scale, ox, oy, w, h, &outPixels, &doneCv, &done, &doneMtx });
    std::unique_lock lk(doneMtx);
    doneCv.wait(lk, [&] { return done; });
}

void DocumentWorker::Shutdown()
{
    m_activeDocId.fetch_add(1, std::memory_order_acq_rel);
    m_generation.fetch_add(1, std::memory_order_acq_rel);
    m_searchId.fetch_add(1, std::memory_order_acq_rel);
    if (m_engine) m_engine->RequestAbort();
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        std::priority_queue<Job, std::vector<Job>, JobCompare> empty;
        m_queue.swap(empty);
        m_onOpen = nullptr; m_onLowRes = nullptr; m_onTile = nullptr; m_onSave = nullptr;
        m_onText = nullptr; m_onOutline = nullptr; m_onThumbnail = nullptr; m_onSearch = nullptr;
        m_onPageOp = nullptr; m_onPageWidgets = nullptr; m_onFormUpdate = nullptr;
    }
    m_cv.notify_all();
    if (m_thread.joinable() && m_thread.get_id() != std::this_thread::get_id())
        m_thread.join();
}

void DocumentWorker::WorkerLoop()
{
    while (true)
    {
        Job job{};
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stop || !m_queue.empty(); });
            if (m_stop) break;
            job = std::move(const_cast<Job&>(m_queue.top()));
            m_queue.pop();
        }

        if (!m_engine) continue;
        m_engine->ResetAbort();
        const uint64_t curDoc = m_activeDocId.load(std::memory_order_acquire);

        auto getCb = [&](auto& member) {
            std::lock_guard lock(m_mutex);
            return member;
        };
        auto isStaleDoc = [&]() { return job.docId != curDoc; };

        if (auto* j = std::get_if<CloseJob>(&job.payload))
        {
            (void)j;
            m_engine->Close();
            m_initialPage0RenderedDocId = 0;
        }
        else if (auto* j = std::get_if<TrimJob>(&job.payload))
        {
            m_engine->TrimDisplayListCache(j->maxBytes);
        }
        else if (auto* j = std::get_if<OpenJob>(&job.payload))
        {
            if (isStaleDoc()) continue;
            OpenResult res{};
            res.success = m_engine->Open(j->filePath, res.error);
            if (res.success)
            {
                res.metadata = { j->filePath, m_engine->PageCount(), m_engine->GetAllPageSizes(), m_engine->HasDigitalSignatures() };
                m_initialPage0RenderedDocId = 0;
            }
            if (auto cb = getCb(m_onOpen)) cb(job.docId, std::move(res));

            if (res.success && m_engine->PageCount() > 0 && !isStaleDoc())
            {
                LowResResult lr{ job.docId, 0, {} };
                if (m_engine->RenderLowResPage(0, 384, lr.pixels) && !lr.pixels.Empty() && !isStaleDoc())
                {
                    m_initialPage0RenderedDocId = job.docId;
                    if (auto cb = getCb(m_onLowRes)) cb(std::move(lr));
                }
            }
        }
        else if (auto* j = std::get_if<SaveJob>(&job.payload))
        {
            if (isStaleDoc()) continue;
            SaveResult sr{};
            m_engine->SaveWithAnnotations(j->req, sr);
            if (auto cb = getCb(m_onSave)) cb(job.docId, std::move(sr), std::move(j->req.payload));
        }
        else if (auto* j = std::get_if<LowResJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            if (j->pageIndex == 0 && m_initialPage0RenderedDocId == job.docId && j->maxDimPx <= 384) continue;
            const uint32_t vf = m_visibleFirstPage.load(std::memory_order_relaxed);
            const uint32_t vl = m_visibleLastPage.load(std::memory_order_relaxed);
            if (vl >= vf && (j->pageIndex + 4 < vf || j->pageIndex > vl + 4)) continue;
            LowResResult lr{ job.docId, j->pageIndex, {} };
            if (m_engine->RenderLowResPage(j->pageIndex, j->maxDimPx, lr.pixels) && !lr.pixels.Empty() && !isStaleDoc())
                if (auto cb = getCb(m_onLowRes)) cb(std::move(lr));
        }
        else if (auto* j = std::get_if<ThumbJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            ThumbnailResult tr{ job.docId, j->pageIndex, {} };
            if (m_engine->RenderLowResPage(j->pageIndex, j->maxDimPx, tr.pixels) && !tr.pixels.Empty() && !isStaleDoc())
                if (auto cb = getCb(m_onThumbnail)) cb(std::move(tr));
        }
        else if (auto* j = std::get_if<TileJob>(&job.payload))
        {
            if (isStaleDoc() || job.generation != m_generation.load(std::memory_order_acquire) || !m_engine->IsOpen()) continue;
            const uint32_t vf = m_visibleFirstPage.load(std::memory_order_relaxed);
            const uint32_t vl = m_visibleLastPage.load(std::memory_order_relaxed);
            if (vl >= vf && (j->key.pageIndex + 2 < vf || j->key.pageIndex > vl + 2)) continue;
            TileResult tr{ job.docId, j->key, {} };
            if (m_engine->RenderTile(j->key.pageIndex, j->scale, j->ox, j->oy, j->w, j->h, tr.pixels) &&
                !tr.pixels.Empty() && !isStaleDoc() && job.generation == m_generation.load(std::memory_order_acquire))
                if (auto cb = getCb(m_onTile)) cb(std::move(tr));
        }
        else if (auto* j = std::get_if<TextJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            TextExtractResult tr{ job.docId, j->pageIndex, {} };
            if (m_engine->ExtractPageText(j->pageIndex, tr.text) && !isStaleDoc())
                if (auto cb = getCb(m_onText)) cb(std::move(tr));
        }
        else if (std::holds_alternative<OutlineJob>(job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            OutlineResult r{ job.docId, {} };
            m_engine->GetOutline(r.items);
            if (!isStaleDoc()) if (auto cb = getCb(m_onOutline)) cb(std::move(r));
        }
        else if (auto* j = std::get_if<SearchChunkJob>(&job.payload))
        {
            if (isStaleDoc() || j->searchId != m_searchId.load(std::memory_order_acquire) || !m_engine->IsOpen()) continue;
            const uint32_t total = m_engine->PageCount();
            constexpr uint32_t kChunk = 8, kMaxMatches = 500;
            const uint32_t end = std::min(total, j->nextPage + kChunk);
            SearchProgressResult sr{ job.docId, j->searchId, {}, false, j->nextPage, total };
            uint32_t matchesSoFar = j->totalMatches;
            uint32_t cur = j->nextPage;
            bool aborted = false;
            for (; cur < end; ++cur)
            {
                if (j->searchId != m_searchId.load(std::memory_order_acquire) || m_activeDocId.load(std::memory_order_acquire) != job.docId)
                { aborted = true; break; }
                std::vector<SearchMatch> pm;
                m_engine->SearchPageText(cur, j->query, pm, j->matchCase);
                for (auto& m : pm) { sr.newMatches.push_back(std::move(m)); if (++matchesSoFar >= kMaxMatches) break; }
                sr.scannedPages = cur + 1;
                if (matchesSoFar >= kMaxMatches) { cur = total; break; }
            }
            if (aborted) continue;
            sr.finished = (cur >= total) || (matchesSoFar >= kMaxMatches);
            if (auto cb = getCb(m_onSearch)) cb(std::move(sr));
            if (!sr.finished)
                Enqueue(RenderPriority::Search, job.docId, 0, SearchChunkJob{ j->searchId, std::move(j->query), j->matchCase, cur, matchesSoFar });
        }
        else if (auto* j = std::get_if<PageOpJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            PageOpResult r{};
            r.docId = job.docId; r.kind = j->req.kind; r.pageIndices = j->req.pageIndices;
            r.rotateDeltaCW = j->req.rotateDeltaCW; r.insertAtIndex = j->req.insertAtIndex;
            r.path = j->req.path; r.oldPageSizes = m_engine->GetAllPageSizes();
            switch (j->req.kind)
            {
            case PageOpKind::Reorder:     r.success = m_engine->ReorderPages(j->req.pageIndices, r.error); break;
            case PageOpKind::Rotate:      r.success = m_engine->RotatePages(j->req.pageIndices, j->req.rotateDeltaCW, r.error); break;
            case PageOpKind::Delete:      r.success = m_engine->DeletePages(j->req.pageIndices, r.error); break;
            case PageOpKind::Merge:       r.success = m_engine->MergePdf(j->req.path, j->req.insertAtIndex, r.insertedCount, r.error); break;
            case PageOpKind::Extract:     r.success = m_engine->ExtractPages(j->req.pageIndices, j->req.path, r.error); break;
            case PageOpKind::Duplicate:   r.success = m_engine->DuplicatePages(j->req.pageIndices, r.error); break;
            case PageOpKind::InsertBlank: r.success = m_engine->InsertBlankPage(j->req.insertAtIndex, j->req.blankWidthPt, j->req.blankHeightPt, r.error); r.insertedCount = r.success ? 1 : 0; break;
            }
            if (r.success)
            {
                r.newPageCount = m_engine->PageCount();
                r.newPageSizes = m_engine->GetAllPageSizes();
                r.structureDirty = m_engine->HasUnsavedStructuralOrFormEdits();
            }
            if (auto cb = getCb(m_onPageOp)) cb(std::move(r));
        }
        else if (auto* j = std::get_if<WidgetsJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            PageWidgetsResult r{ job.docId, j->pageIndex, {} };
            m_engine->GetPageFormFields(j->pageIndex, r.fields);
            if (!isStaleDoc()) if (auto cb = getCb(m_onPageWidgets)) cb(std::move(r));
        }
        else if (auto* j = std::get_if<SetWidgetJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            FormUpdateResult r{ job.docId, j->pageIndex, j->widgetIndex, false, {}, {}, {}, false };
            r.success = m_engine->SetFormFieldValue(j->pageIndex, j->widgetIndex, j->value, j->isToggle, r.affectedPages, r.error);
            if (r.success) { m_engine->GetPageFormFields(j->pageIndex, r.refreshedPageFields); r.formsDirty = m_engine->HasUnsavedStructuralOrFormEdits(); }
            if (!isStaleDoc()) if (auto cb = getCb(m_onFormUpdate)) cb(std::move(r));
        }
        else if (auto* j = std::get_if<PropsJob>(&job.payload))
        {
            if (isStaleDoc() || !m_engine->IsOpen()) continue;
            DocumentProperties props{};
            m_engine->GetDocumentProperties(props);
            if (!isStaleDoc() && j->cb) j->cb(job.docId, std::move(props));
        }
        else if (auto* j = std::get_if<SyncRenderJob>(&job.payload))
        {
            if (!isStaleDoc() && m_engine->IsOpen() && j->out)
            {
                const PageSize ps = m_engine->GetPageSize(j->pageIndex);
                const uint32_t fullW = std::max(1u, static_cast<uint32_t>(std::ceil(ps.widthPt * j->scale)));
                const uint32_t fullH = std::max(1u, static_cast<uint32_t>(std::ceil(ps.heightPt * j->scale)));
                const int32_t ox = (j->w > 0 && j->h > 0) ? std::clamp<int32_t>(j->ox, 0, static_cast<int32_t>(fullW) - 1) : 0;
                const int32_t oy = (j->w > 0 && j->h > 0) ? std::clamp<int32_t>(j->oy, 0, static_cast<int32_t>(fullH) - 1) : 0;
                const uint32_t rw = (j->w > 0 && j->h > 0) ? std::min<uint32_t>(j->w, fullW - static_cast<uint32_t>(ox)) : fullW;
                const uint32_t rh = (j->w > 0 && j->h > 0) ? std::min<uint32_t>(j->h, fullH - static_cast<uint32_t>(oy)) : fullH;
                m_engine->RenderTile(j->pageIndex, j->scale, ox, oy, std::max(1u, rw), std::max(1u, rh), *j->out);
            }
            { std::lock_guard lk(*j->doneMtx); *j->done = true; }
            j->doneCv->notify_one();
        }
    }

    // Close MuPDF strictly on the worker thread that owns it before exiting.
    if (m_engine) m_engine->Close();
}

} // namespace brink
