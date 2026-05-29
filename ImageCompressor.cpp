#include "ImageCompressor.h"

#include <stdexcept>
#include <string>

// ── Internal helper ───────────────────────────────────────────────────────────

/**
 * Retrieve the last error string from TurboJPEG and wrap it in a
 * std::runtime_error.  tjGetErrorStr2 is preferred over the older
 * tjGetErrorStr because it reads from the per-handle error state,
 * making it thread-safe when multiple handles are used concurrently.
 */
static std::runtime_error makeTjError(tjhandle handle, const char* context)
{
    const char* detail = (handle != nullptr)
        ? ::tjGetErrorStr2(handle)
        : ::tjGetErrorStr();          // fallback for handle-creation failures

    return std::runtime_error(
        std::string(context) + ": " + (detail ? detail : "(unknown TurboJPEG error)"));
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

ImageCompressor::ImageCompressor()
{
    m_handle = ::tjInitCompress();
    if (!m_handle)
        throw makeTjError(nullptr, "ImageCompressor: tjInitCompress failed");
}

ImageCompressor::~ImageCompressor() noexcept
{
    if (m_handle)
    {
        ::tjDestroy(m_handle);
        m_handle = nullptr;
    }
}

// ── Public API ────────────────────────────────────────────────────────────────

void ImageCompressor::compress(const std::vector<uint8_t>& input,
    int                          width,
    int                          height,
    int                          quality,
    std::vector<uint8_t>& output)
{
    // ── 1. Parameter validation ───────────────────────────────────────────────
    if (width <= 0) throw std::invalid_argument("ImageCompressor::compress: width must be > 0");
    if (height <= 0) throw std::invalid_argument("ImageCompressor::compress: height must be > 0");
    if (quality < 1 || quality > 100)
        throw std::invalid_argument("ImageCompressor::compress: quality must be in [1, 100]");

    const std::size_t expectedBytes =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u;

    if (input.size() < expectedBytes)
        throw std::invalid_argument(
            "ImageCompressor::compress: input buffer too small "
            "(expected " + std::to_string(expectedBytes) +
            " bytes, got " + std::to_string(input.size()) + ")");

    // ── 2. Prepare the destination buffer ────────────────────────────────────
    //
    //  Strategy: We pre-size `output` to the TurboJPEG worst-case bound
    //  (tjBufSize) and pass its raw pointer directly as the destination.
    //  This lets us skip the extra memcpy that would be needed if we let
    //  TurboJPEG allocate its own buffer with tjAlloc/tjFree.
    //
    //  tjCompress2 interprets a non-null *jpegBuf as "write here; don't
    //  realloc" when we also pass TJFLAG_NOREALLOC.  We then shrink the
    //  vector to the actual compressed size via resize() — which never
    //  reallocates because the new size ≤ current capacity.
    //
    const unsigned long worstCaseSize =
        ::tjBufSize(width, height, TJSAMP_420);

    // Grow the vector only when needed; never shrink capacity.
    if (output.size() < static_cast<std::size_t>(worstCaseSize))
        output.resize(static_cast<std::size_t>(worstCaseSize));

    unsigned char* jpegBuf = output.data();
    unsigned long  jpegSize = worstCaseSize;   // in: capacity; out: actual size

    // ── 3. Compress ───────────────────────────────────────────────────────────
    //
    //  Pixel format: TJPF_BGRA  — matches the 32-bit BGRA buffer from GDI.
    //  Subsampling:  TJSAMP_420 — 4:2:0 chroma, ~50 % less chroma data;
    //                             visually transparent at quality ≥ 70.
    //  Pitch:        0          — tells TurboJPEG the row stride is width×4
    //                             (no padding), which is what GDI produces.
    //  Flags:        TJFLAG_NOREALLOC — honour the buffer we supplied; never
    //                             call tjAlloc/tjFree internally.
    //                TJFLAG_FASTDCT  — use the fast integer DCT (small quality
    //                             trade-off, significant speed gain on x86).
    //
    const int rc = ::tjCompress2(
        m_handle,
        input.data(),                  // source BGRA pixels
        width,
        0,                             // pitch (0 = tightly packed)
        height,
        TJPF_BGRA,                     // source pixel format
        &jpegBuf,                      // destination buffer (our vector's storage)
        &jpegSize,                     // in: capacity; out: bytes written
        TJSAMP_420,                    // chroma subsampling
        quality,                       // JPEG quality [1-100]
        TJFLAG_NOREALLOC | TJFLAG_FASTDCT
    );

    if (rc != 0)
        throw makeTjError(m_handle, "ImageCompressor::compress: tjCompress2 failed");

    // ── 4. Trim output to the actual compressed size ──────────────────────────
    //  resize() to a smaller value never reallocates; it only updates size().
    output.resize(static_cast<std::size_t>(jpegSize));
}