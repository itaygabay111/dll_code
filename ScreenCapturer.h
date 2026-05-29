#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdint>
#include <stdexcept>
#include <vector>

/**
 * ScreenCapturer
 *
 * High-performance GDI-based screen capturer for the primary monitor.
 * Acquires all persistent GDI resources once at construction and reuses
 * them every frame.  Built-in FPS pacing via shouldCapture() means the
 * caller's loop can be unconditional — capture() returns false when it is
 * called too early and nothing needs to be sent.
 *
 * Output format: 32-bit BGRA, top-down row order.
 */
class ScreenCapturer
{
public:
    ScreenCapturer();
    ~ScreenCapturer() noexcept;

    // Non-copyable (owns raw GDI handles)
    ScreenCapturer(const ScreenCapturer&) = delete;
    ScreenCapturer& operator=(const ScreenCapturer&) = delete;

    /**
     * Capture the primary monitor.
     *
     * @param outBuffer  Receives raw BGRA pixels.  Resized only on resolution change.
     * @param timestamp  Set to the QPC-derived capture time in milliseconds
     *                   (taken after BitBlt completes — tightest AV-sync anchor).
     *
     * @return true   Frame was captured and outBuffer is valid.
     * @return false  Called too early for the current target FPS — skip this tick.
     *
     * @throws std::runtime_error on any GDI failure.
     */
    bool capture(std::vector<uint8_t>& outBuffer, uint64_t& timestamp);

    // ── Configuration ─────────────────────────────────────────────────────────

    /// Set the target capture rate.  capture() returns false when called faster.
    void setTargetFPS(int fps)   noexcept { m_targetFPS = fps; }

    /// JPEG quality hint [1–100] stored here so StreamManager can read it.
    void setQuality(int quality) noexcept { m_quality = quality; }
    int  getQuality()      const noexcept { return m_quality; }

    /// Dimensions of the last successfully initialised frame.
    int  getWidth()        const noexcept { return m_width; }
    int  getHeight()       const noexcept { return m_height; }

private:
    void     init(int width, int height);
    void     cleanup() noexcept;

    uint64_t getCurrentTimestamp() const noexcept;
    bool     shouldCapture(uint64_t now) noexcept;

    // ── GDI handles ───────────────────────────────────────────────────────────
    HDC     m_screenDC = nullptr;
    HDC     m_memDC = nullptr;
    HBITMAP m_bitmap = nullptr;
    HBITMAP m_oldBitmap = nullptr;

    // ── State ─────────────────────────────────────────────────────────────────
    int      m_width = 0;
    int      m_height = 0;
    int      m_targetFPS = 30;
    int      m_quality = 70;

    // ── Timing ────────────────────────────────────────────────────────────────
    uint64_t m_lastCaptureTime = 0;
    uint64_t m_qpcFrequency = 0;   ///< Cached once in constructor — never call QPC freq again
};