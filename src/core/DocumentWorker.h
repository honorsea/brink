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

namespace brink
{

enum class RenderPriority : uint8_t
{
    Open = 0,
    Save = 0,
    Page1Immediate = 1,
    VisibleLowRes = 2,
    VisibleTile = 3,
    Prefetch = 4
};

struct TileKey
{
    uint32_t pageIndex = 0;
    uint32_t scaleBucket = 0; // round(scale * 100) for clean cache keys
    uint16_t tileX = 0;
    uint16_t tileY = 0;

    bool operator==(const TileKey& other) const noexcept
    {
        return pageIndex == other.pageIndex &&
               scaleBucket == other.scaleBucket &&
               tileX == other.tileX &&
               tileY == other.tileY;
    }
};

struct TileKeyHash
{
    size_t operator()(const TileKey& k) const noexcept
    {
        uint64_t v = (static_cast<uint64_t>(k.pageIndex) << 32) ^
                     (static_cast<uint64_t>(k.scaleBucket) << 16) ^
                     (static_cast<uint64_t>(k.tileX) << 8) ^
                     static_cast<uint64_t>(k.tileY);
        v ^= (v >> 33);
        v *= 0xff51afd7ed558ccdULL;
        v ^= (v >> 33);
        return static_cast<size_t>(v);
    }
};

struct OpenResult
{
    bool success = false;
    std::string error;
    DocumentMetadata metadata;
};

struct LowResResult
{
    uint64_t docId = 0;
    uint32_t pageIndex = 0;
    PixelBuffer pixels;
};

struct TileResult
{
    uint64_t docId = 0;
    TileKey key{};
    PixelBuffer pixels;
};

// Thread 4: Per-document MuPDF worker with strict priority queue and generation cancellation.
class DocumentWorker
{
public:
    using OpenCallback = std::function<void(uint64_t docId, OpenResult&&)>;
    using LowResCallback = std::function<void(LowResResult&&)>;
    using TileCallback = std::function<void(TileResult&&)>;
    using SaveCallback = std::function<void(uint64_t docId, SaveResult&&, AnnotationSavePayload&&)>;

    explicit DocumentWorker(std::unique_ptr<IDocumentEngine> engine);
    ~DocumentWorker();

    DocumentWorker(const DocumentWorker&) = delete;
    DocumentWorker& operator=(const DocumentWorker&) = delete;

    void SetCallbacks(
        OpenCallback onOpen,
        LowResCallback onLowRes,
        TileCallback onTile,
        SaveCallback onSave = nullptr);

    // Returns a new document ID.
    uint64_t RequestOpen(const std::wstring& filePath);

    // Execute crash-safe atomic PDF save on the worker thread owning MuPDF.
    void RequestSave(uint64_t docId, SaveRequest request);

    // Bump viewport generation to cancel stale tile jobs.
    uint64_t BumpGeneration();

    // Update the currently visible page range so stale off-screen jobs queued during
    // high-speed flings are culled in O(1) before rasterizing.
    void UpdateVisiblePageRange(uint32_t firstPage, uint32_t lastPage) noexcept;

    void RequestLowResPage(
        uint64_t docId,
        uint32_t pageIndex,
        uint32_t maxDimensionPx,
        RenderPriority priority = RenderPriority::VisibleLowRes);

    void RequestTile(
        uint64_t docId,
        uint64_t generation,
        TileKey key,
        float scale,
        int32_t originXPx,
        int32_t originYPx,
        uint32_t widthPx,
        uint32_t heightPx,
        RenderPriority priority = RenderPriority::VisibleTile);

    void Shutdown();

private:
    enum class JobKind : uint8_t
    {
        Open,
        Save,
        LowRes,
        Tile
    };

    struct Job
    {
        RenderPriority priority = RenderPriority::Prefetch;
        uint64_t sequence = 0;
        JobKind kind = JobKind::Tile;
        uint64_t docId = 0;
        uint64_t generation = 0;

        // Open
        std::wstring filePath;

        // Save
        SaveRequest saveRequest;

        // LowRes & Tile
        uint32_t pageIndex = 0;
        uint32_t maxDimensionPx = 256;
        TileKey tileKey{};
        float scale = 1.0f;
        int32_t originXPx = 0;
        int32_t originYPx = 0;
        uint32_t widthPx = 0;
        uint32_t heightPx = 0;
    };

    struct JobCompare
    {
        bool operator()(const Job& a, const Job& b) const noexcept
        {
            if (a.priority != b.priority)
            {
                return static_cast<uint8_t>(a.priority) > static_cast<uint8_t>(b.priority);
            }
            return a.sequence > b.sequence;
        }
    };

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
    std::atomic<uint32_t> m_visibleFirstPage{ 0 };
    std::atomic<uint32_t> m_visibleLastPage{ 0 };

    OpenCallback m_onOpen;
    LowResCallback m_onLowRes;
    TileCallback m_onTile;
    SaveCallback m_onSave;
};

} // namespace brink
