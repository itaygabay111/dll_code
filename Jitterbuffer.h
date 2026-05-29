#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <optional>

/**
 * JitterBuffer<T>
 *
 * A thread-safe, timestamp-ordered holding buffer.
 *
 * Frames are inserted with push() and retrieved with pop().
 * pop() will only hand back a frame whose timestamp has "come due"
 * according to the caller-supplied system-clock value — frames that
 * arrived early sit in the buffer until the right moment.
 *
 * Storage: std::map<uint64_t, T> keeps frames sorted by timestamp,
 * so pop() always returns the oldest eligible frame first (FIFO within
 * the eligibility window).
 *
 * Thread safety: a single std::mutex guards both push() and pop().
 *
 * Template parameter T must be movable (AudioFrame / VideoFrame qualify).
 */
template<typename T>
class JitterBuffer
{
public:
    /**
     * @param delayMs  Minimum hold time in milliseconds.
     *                 A frame is eligible for pop() only when
     *                 systemTimeMs >= frameTimestamp + delayMs.
     */
    explicit JitterBuffer(uint64_t delayMs = 0)
        : m_delayMs(delayMs)
    {
    }

    // ── Producer ──────────────────────────────────────────────────────────────

    /**
     * Insert a frame into the buffer.
     *
     * @param timestamp  The frame's own capture/render timestamp (ms).
     * @param data       Frame payload — moved into the buffer.
     */
    void push(uint64_t timestamp, T data)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // If two frames share a timestamp, offset the second by 1 µs-equivalent
        // so the map key is unique and neither frame is dropped.
        while (m_frames.count(timestamp))
            ++timestamp;
        m_frames.emplace(timestamp, std::move(data));
    }

    // ── Consumer ──────────────────────────────────────────────────────────────

    /**
     * Attempt to pop the oldest eligible frame.
     *
     * A frame with timestamp `ts` is eligible when:
     *   systemTimeMs >= ts + m_delayMs
     *
     * This condition is evaluated by SyncManager using its own master-clock
     * offset (see SyncManager::getSyncedFrames), so delayMs may be 0 here
     * when SyncManager drives eligibility externally.
     *
     * @param eligibleBeforeTs  Pop any frame whose timestamp is strictly
     *                          less than this value.  Computed by SyncManager
     *                          as: elapsedMs - globalDelayMs + baselineTs.
     * @param outData           Receives the popped frame on success.
     * @param outTimestamp      Receives the frame's timestamp on success.
     *
     * @return true  if a frame was popped.
     * @return false if the buffer is empty or no frame is yet eligible.
     */
    bool pop(uint64_t            eligibleBeforeTs,
        T& outData,
        uint64_t& outTimestamp)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_frames.empty()) return false;

        auto it = m_frames.begin();  // oldest frame
        if (it->first > eligibleBeforeTs) return false;  // not yet due

        outTimestamp = it->first;
        outData = std::move(it->second);
        m_frames.erase(it);
        return true;
    }

    // ── Inspection ────────────────────────────────────────────────────────────

    [[nodiscard]] bool     empty() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_frames.empty();
    }

    [[nodiscard]] std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_frames.size();
    }

    /// Timestamp of the oldest held frame, or 0 if empty.
    [[nodiscard]] uint64_t oldestTimestamp() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_frames.empty()) return 0;
        return m_frames.begin()->first;
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_frames.clear();
    }

private:
    mutable std::mutex         m_mutex;
    std::map<uint64_t, T>      m_frames;   ///< Sorted by timestamp
    uint64_t                   m_delayMs;
};