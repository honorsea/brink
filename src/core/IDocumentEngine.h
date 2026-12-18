#pragma once

#include <cstdint>
#include <string>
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

    // Render a low-resolution full-page bitmap (Pass 1, zero white flash).
    virtual bool RenderLowResPage(
        uint32_t pageIndex,
        uint32_t maxDimensionPx,
        PixelBuffer& outPixels) = 0;

    virtual size_t DisplayListCacheBytes() const = 0;
    virtual void TrimDisplayListCache(size_t maxBytes) = 0;
};

} // namespace brink
