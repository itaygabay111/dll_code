#pragma once

#include "CommonTypes.h"
#include "JitterBuffer.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <vector>



//struct AudioFrame
//{
//    std::vector<uint8_t> pcm;        ///< Raw 16-bit signed PCM bytes
//    uint64_t             timestamp;  ///< QPC-derived milliseconds at capture time
//};

/**
 * VideoFrame
 * Carries one decoded JPEG or raw BGRA frame from the network.
 */


// ── SyncManager ───────────────────────────────────────────────────────────────

/**
 * SyncManager
 *
 * Orchestrates Audio/Video synchronisation on the **receiver** side using two
 * internal JitterBuffer instances and a shared master clock baseline.
 *
 * Synchronisation model
 * ─────────────────────
 *
 *   Baseline capture (first addAudio / addVideo call):
 *     m_firstSystemTimeMs   = current wall-clock (QPC ms)
 *     m_firstStreamTimestamp = timestamp of the very first arriving frame
 *
 *   At each getSyncedFrames() call:
 *     elapsedMs = nowMs() - m_firstSystemTimeMs
 *
 *   A frame with stream timestamp `ts` is "due" when:
 *     elapsedMs >= (ts - m_firstStreamTimestamp) + m_globalDelayMs
 *
 *   Equivalently, a frame is eligible if its stream timestamp is less than:
 *     eligibleBeforeTs = m_firstStreamTimestamp + elapsedMs - m_globalDelayMs
 *
 * This means the global delay is a **jitter buffer hold time**: every frame
 * waits at least `globalDelayMs` milliseconds before being released, giving
 * late-arriving packets time to be reordered before the consumer needs them.
 *
 * Independence guarantee
 * ──────────────────────
 *   Audio and video are popped independently.  If one buffer is empty or its
 *   oldest frame is not yet due, its std::optional is left empty — the other
 *   stream is never blocked.
 *
 * Thread safety
 * ─────────────
 *   addAudio() and addVideo() may be called from any thread (e.g. network
 *   receive thread).  getSyncedFrames() is called from the render/playback
 *   thread.  A single m_clockMutex guards the master-clock baseline state;
 *   each JitterBuffer has its own internal mutex.
 *
 * Usage
 * ─────
 *   SyncManager sync(80);   // 80 ms jitter buffer
 *
 *   // Network thread:
 *   sync.addAudio(audioFrame);
 *   sync.addVideo(videoFrame);
 *
 *   // Render thread (e.g. 10 ms tick):
 *   std::optional<AudioFrame> audio;
 *   std::optional<VideoFrame> video;
 *   if (sync.getSyncedFrames(audio, video)) {
 *       if (audio) playAudio(*audio);
 *       if (video) renderVideo(*video);
 *   }
 */
class SyncManager
{
public:
    /**
     * @param globalDelayMs  Jitter buffer hold time in milliseconds.
     *                       Typical values: 40–120 ms.
     *                       Lower = less latency, more susceptible to jitter.
     *                       Higher = more resilient, more latency.
     */
    explicit SyncManager(uint64_t globalDelayMs);

    ~SyncManager() = default;

    // Non-copyable (owns JitterBuffer state and mutexes)
    SyncManager(const SyncManager&) = delete;
    SyncManager& operator=(const SyncManager&) = delete;

    // ── Producers (network / receive thread) ──────────────────────────────────

    /// Push an incoming audio frame into the audio jitter buffer.
    void addAudio(const AudioFrame& frame);

    /// Push an incoming video frame into the video jitter buffer.
    void addVideo(const VideoFrame& frame);

    // ── Consumer (render / playback thread) ───────────────────────────────────

    /**
     * Pop zero, one, or both frames that are due for playback right now.
     *
     * @param outAudio  Receives an AudioFrame if one is due; empty otherwise.
     * @param outVideo  Receives a VideoFrame  if one is due; empty otherwise.
     *
     * @return true  if at least one of outAudio / outVideo was populated.
     * @return false if nothing is due yet (caller should sleep briefly and retry).
     */
    bool getSyncedFrames(std::optional<AudioFrame>& outAudio,
        std::optional<VideoFrame>& outVideo);

    // ── Diagnostics ───────────────────────────────────────────────────────────

    /// Depth of the audio jitter buffer (number of held frames).
    [[nodiscard]] std::size_t audioBufferSize() const { return m_audioBuffer.size(); }

    /// Depth of the video jitter buffer (number of held frames).
    [[nodiscard]] std::size_t videoBufferSize() const { return m_videoBuffer.size(); }

    /// Reset the master clock baseline and drain both buffers.
    void reset();

private:
    // ── Master clock helpers ──────────────────────────────────────────────────

    /// Current wall-clock time as QPC milliseconds.
    static uint64_t nowMs() noexcept;

    /**
     * Record the baseline on the very first arriving frame (either stream).
     * Must be called under m_clockMutex.
     *
     * @param frameTimestamp  The timestamp of the first frame.
     */
    void initBaseline(uint64_t frameTimestamp) noexcept;

    /**
     * Compute the stream-timestamp threshold below which frames are eligible.
     *
     *   eligibleBeforeTs = m_firstStreamTimestamp
     *                    + (nowMs() - m_firstSystemTimeMs)
     *                    - m_globalDelayMs
     *
     * Returns 0 if the baseline has not been set yet (nothing is eligible).
     * Must be called under m_clockMutex.
     */
    [[nodiscard]] uint64_t eligibleThreshold() const noexcept;

    // ── Jitter buffers ────────────────────────────────────────────────────────
    JitterBuffer<AudioFrame> m_audioBuffer;
    JitterBuffer<VideoFrame> m_videoBuffer;

    // ── Master clock baseline ─────────────────────────────────────────────────
    mutable std::mutex m_clockMutex;
    uint64_t           m_firstSystemTimeMs = 0;
    uint64_t           m_firstStreamTimestamp = 0;
    bool               m_isStarted = false;

    // ── Configuration ─────────────────────────────────────────────────────────
    uint64_t           m_globalDelayMs;
};