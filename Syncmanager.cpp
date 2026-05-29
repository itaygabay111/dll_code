#include "SyncManager.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

// ── Static helpers ────────────────────────────────────────────────────────────

uint64_t SyncManager::nowMs() noexcept
{
    // QueryPerformanceCounter gives the highest-resolution clock on Windows.
    // We cache nothing here — this function is called infrequently enough
    // that the QPC overhead (≈ 10–30 ns) is irrelevant.
    LARGE_INTEGER freq{}, counter{};
    ::QueryPerformanceFrequency(&freq);
    ::QueryPerformanceCounter(&counter);
    return static_cast<uint64_t>(
        (counter.QuadPart * 1000ULL) / static_cast<uint64_t>(freq.QuadPart));
}

// ── Constructor ───────────────────────────────────────────────────────────────

SyncManager::SyncManager(uint64_t globalDelayMs)
    : m_audioBuffer()          // JitterBuffer default-constructed; eligibility
    , m_videoBuffer()          // is driven externally by eligibleThreshold()
    , m_globalDelayMs(globalDelayMs)
{
}

// ── Master clock ──────────────────────────────────────────────────────────────

void SyncManager::initBaseline(uint64_t frameTimestamp) noexcept
{
    // Called only once — on the very first push to either buffer.
    // Records the system wall-clock and the stream timestamp together so
    // we can map any later stream timestamp to an expected wall-clock time.
    m_firstSystemTimeMs = nowMs();
    m_firstStreamTimestamp = frameTimestamp;
    m_isStarted = true;
}

uint64_t SyncManager::eligibleThreshold() const noexcept
{
    // Nothing is eligible until the baseline is set.
    if (!m_isStarted) return 0;

    const uint64_t elapsedMs = nowMs() - m_firstSystemTimeMs;

    // Guard against underflow: if globalDelayMs > elapsedMs, the threshold
    // would be before the baseline — no frames are eligible yet.
    if (m_globalDelayMs > elapsedMs)
        return 0;

    // A frame with stream-timestamp `ts` is due when:
    //   elapsedMs >= (ts - m_firstStreamTimestamp) + m_globalDelayMs
    //   → ts <= m_firstStreamTimestamp + elapsedMs - m_globalDelayMs
    //
    // So any frame whose timestamp is ≤ eligibleThreshold is ready to pop.
    return m_firstStreamTimestamp + (elapsedMs - m_globalDelayMs);
}

// ── Producers ─────────────────────────────────────────────────────────────────

void SyncManager::addAudio(const AudioFrame& frame)
{
    {
        std::lock_guard<std::mutex> lock(m_clockMutex);
        if (!m_isStarted)
            initBaseline(frame.timestamp);
    }
    // JitterBuffer::push is internally thread-safe.
    m_audioBuffer.push(frame.timestamp, frame);
}

void SyncManager::addVideo(const VideoFrame& frame)
{
    {
        std::lock_guard<std::mutex> lock(m_clockMutex);
        if (!m_isStarted)
            initBaseline(frame.timestamp);
    }
    m_videoBuffer.push(frame.timestamp, frame);
}

// ── Consumer ──────────────────────────────────────────────────────────────────

bool SyncManager::getSyncedFrames(std::optional<AudioFrame>& outAudio,
    std::optional<VideoFrame>& outVideo)
{
    outAudio.reset();
    outVideo.reset();

    // ── 1. Compute the current eligibility threshold ──────────────────────────
    //
    //  Any frame whose stream-timestamp <= threshold is "due" right now.
    //  We take the clock mutex only for the brief threshold calculation —
    //  the actual pop calls use the JitterBuffer's own internal mutex.
    //
    uint64_t threshold = 0;
    {
        std::lock_guard<std::mutex> lock(m_clockMutex);
        threshold = eligibleThreshold();
    }

    // Baseline not set yet (no frames ever pushed) — nothing to do.
    if (threshold == 0) return false;

    // ── 2. Try to pop the oldest due audio frame ──────────────────────────────
    //
    //  Independence: we pop at most one audio and one video frame per call.
    //  If either buffer is empty or its oldest frame is not yet due, we
    //  leave that optional empty and continue — we never block one stream
    //  waiting for the other.
    //
    {
        AudioFrame audio;
        uint64_t   audioTs = 0;
        if (m_audioBuffer.pop(threshold, audio, audioTs))
            outAudio = std::move(audio);
    }

    // ── 3. Try to pop the oldest due video frame ──────────────────────────────
    {
        VideoFrame video;
        uint64_t   videoTs = 0;
        if (m_videoBuffer.pop(threshold, video, videoTs))
            outVideo = std::move(video);
    }

    // ── 4. Report whether anything was released this tick ─────────────────────
    return outAudio.has_value() || outVideo.has_value();
}

// ── Reset ─────────────────────────────────────────────────────────────────────

void SyncManager::reset()
{
    std::lock_guard<std::mutex> lock(m_clockMutex);
    m_isStarted = false;
    m_firstSystemTimeMs = 0;
    m_firstStreamTimestamp = 0;
    m_audioBuffer.clear();
    m_videoBuffer.clear();
}