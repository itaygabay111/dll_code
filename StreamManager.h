#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

//#include "AudioCapturer.h"
#include "AudioManager.h" // (optional wrapper around AudioCapturer + LoopbackCapturer)
#include "ImageCompressor.h"
#include "PacketAssembler.h"
#include "ScreenCapturer.h"
#include "SocketManager.h"
#include "CommonTypes.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

// ── Adaptive bitrate defaults ─────────────────────────────────────────────────

inline constexpr int kDefaultQuality = 80;
inline constexpr int kMinQuality = 30;
inline constexpr int kMaxQuality = 95;

inline constexpr int kDefaultTargetFps = 30;
inline constexpr int kMinTargetFps = 5;
inline constexpr int kMaxTargetFps = 60;

/// Number of consecutive slow-send events before parameters are lowered.
inline constexpr int kSlowSendThreshold = 3;

/// A send is "slow" if it takes longer than this (milliseconds).
inline constexpr int kSlowSendMs = 50;

// ── StreamStats ───────────────────────────────────────────────────────────────

// ── StreamManager ─────────────────────────────────────────────────────────────

/**
 * StreamManager
 *
 * Orchestrates the full server-side streaming pipeline:
 *
 *   videoLoop  ──► ScreenCapturer::capture()       [bool + timestamp]
 *              ──► ImageCompressor::compress()      [quality from capturer]
 *              ──► PacketAssembler::addSubPacket()  [type, payload, timestamp]
 *              ──► SocketManager::sendPacket()
 *              ──► adjustStreamingParameters()      [on slow send]
 *
 *   audioLoop  ──► AudioCapturer::getAudioFrame()  [pcm + timestamp]
 *              ──► PacketAssembler::addSubPacket()  [type, payload, timestamp]
 *              ──► SocketManager::sendPacket()
 */
class StreamManager
{
public:
    explicit StreamManager(SocketManager& socket);
    ~StreamManager() noexcept;

    // Non-copyable, non-movable
    StreamManager(const StreamManager&) = delete;
    StreamManager& operator=(const StreamManager&) = delete;
    StreamManager(StreamManager&&) = delete;
    StreamManager& operator=(StreamManager&&) = delete;

    // ── Lifecycle ─────────────────────────────────────────────────────────────

    /**
     * Start the video and audio worker threads.
     * @throws std::runtime_error if already running.
     */
    void start();

    /**
     * Signal threads to stop and block until both have exited.
     * Safe to call multiple times.
     */
    void stop() noexcept;

    [[nodiscard]] bool isRunning() const noexcept { return m_running.load(); }

    // ── Configuration ─────────────────────────────────────────────────────────

    void setQuality(int quality) noexcept;   ///< [1–100] — clamped to [kMin, kMax]
    void setTargetFps(int fps)     noexcept;   ///< [1–60]  — clamped to [kMin, kMax]

    // ── Statistics ────────────────────────────────────────────────────────────

    [[nodiscard]] StreamStats getStats() const noexcept;

    // ── Adaptive bitrate ──────────────────────────────────────────────────────

    /**
     * Lower quality and FPS in response to a slow-send event.
     * Called automatically; also exposed for external network monitors.
     */
    void adjustStreamingParameters() noexcept;

private:
    void videoLoop() noexcept;
    void audioLoop() noexcept;

    void recoverStreamingParameters() noexcept;

    // ── Owned components ──────────────────────────────────────────────────────
    ScreenCapturer  m_capturer;
    ImageCompressor m_compressor;
    PacketAssembler m_assembler;
    AudioManager   m_audio;

    // ── External dependency (non-owning) ─────────────────────────────────────
    SocketManager& m_socket;

    // ── Worker threads ────────────────────────────────────────────────────────
    std::thread m_videoThread;
    std::thread m_audioThread;

    // ── Lifecycle ─────────────────────────────────────────────────────────────
    std::atomic<bool> m_running{ false };

    // ── Adaptive bitrate (atomic — written by adjustStreamingParameters,
    //    read by videoLoop on a different thread) ───────────────────────────────
    std::atomic<int> m_quality{ kDefaultQuality };
    std::atomic<int> m_targetFps{ kDefaultTargetFps };

    // ── Statistics ────────────────────────────────────────────────────────────
    std::atomic<uint64_t> m_framesSent{ 0 };
    std::atomic<uint64_t> m_bytesSent{ 0 };
    std::atomic<uint64_t> m_slowSendEvents{ 0 };
    std::atomic<int64_t>  m_totalFrameMs{ 0 };
};