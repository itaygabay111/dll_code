#include "StreamManager.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>

// ── Constructor / Destructor ──────────────────────────────────────────────────

StreamManager::StreamManager(SocketManager& socket)
    : m_socket(socket)
{
}

StreamManager::~StreamManager() noexcept
{
    stop();
}

// ── Configuration ─────────────────────────────────────────────────────────────

void StreamManager::setQuality(int quality) noexcept
{
    m_quality.store(std::clamp(quality, kMinQuality, kMaxQuality));
    m_capturer.setQuality(m_quality.load());
}

void StreamManager::setTargetFps(int fps) noexcept
{
    m_targetFps.store(std::clamp(fps, kMinTargetFps, kMaxTargetFps));
    m_capturer.setTargetFPS(m_targetFps.load());
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

void StreamManager::start()
{
    if (m_running.exchange(true))
        throw std::runtime_error("StreamManager::start: already running");

    // Push current settings into the capturer.
    m_capturer.setTargetFPS(m_targetFps.load());
    m_capturer.setQuality(m_quality.load());

    // Start audio — non-fatal if no device is present.
    if (!m_audio.start(1,1)) // captureSystem=true, captureMic=true (loopback only)
        OutputDebugStringA("[StreamManager] No audio device — video only.\n");

    m_videoThread = std::thread(&StreamManager::videoLoop, this);
    m_audioThread = std::thread(&StreamManager::audioLoop, this);
}

void StreamManager::stop() noexcept
{
    if (!m_running.exchange(false))
        return;

    m_audio.stop();   // Unblocks getAudioFrame() wait in audioLoop

    if (m_videoThread.joinable()) m_videoThread.join();
    if (m_audioThread.joinable()) m_audioThread.join();
}

// ── Statistics ────────────────────────────────────────────────────────────────

StreamStats StreamManager::getStats() const noexcept
{
    StreamStats s;
    s.framesSent = m_framesSent.load();
    s.bytesSent = m_bytesSent.load();
    s.slowSendEvents = m_slowSendEvents.load();
    s.currentQuality = m_quality.load();
    s.currentFps = m_targetFps.load();

    const uint64_t frames = s.framesSent;
    const int64_t  total = m_totalFrameMs.load();
    s.avgFrameMs = (frames > 0)
        ? static_cast<double>(total) / static_cast<double>(frames)
        : 0.0;
    return s;
}

// ── Adaptive bitrate ──────────────────────────────────────────────────────────

void StreamManager::adjustStreamingParameters() noexcept
{
    // Lower quality by 5 points (floor: kMinQuality)
    const int q = m_quality.load();
    if (q > kMinQuality)
    {
        const int newQ = std::max(kMinQuality, q - 5);
        m_quality.store(newQ);
        m_capturer.setQuality(newQ);
    }

    // Lower FPS by 2 (floor: kMinTargetFps)
    const int fps = m_targetFps.load();
    if (fps > kMinTargetFps)
    {
        const int newFps = std::max(kMinTargetFps, fps - 2);
        m_targetFps.store(newFps);
        m_capturer.setTargetFPS(newFps);
    }

    OutputDebugStringA(
        ("[StreamManager] Slow send — quality=" +
            std::to_string(m_quality.load()) +
            " fps=" + std::to_string(m_targetFps.load()) + "\n").c_str());
}

void StreamManager::recoverStreamingParameters() noexcept
{
    const int q = m_quality.load();
    if (q < kMaxQuality)
    {
        const int newQ = std::min(kMaxQuality, q + 2);
        m_quality.store(newQ);
        m_capturer.setQuality(newQ);
    }

    const int fps = m_targetFps.load();
    if (fps < kMaxTargetFps)
    {
        const int newFps = std::min(kMaxTargetFps, fps + 1);
        m_targetFps.store(newFps);
        m_capturer.setTargetFPS(newFps);
    }
}

// ── Video loop ────────────────────────────────────────────────────────────────

void StreamManager::videoLoop() noexcept
{
    std::vector<uint8_t> rawFrame;  // BGRA pixels — reused every frame
    std::vector<uint8_t> jpeg;      // Compressed output — reused every frame

    int consecutiveSlowSends = 0;
    int framesSinceRecover = 0;

    while (m_running.load())
    {
        const auto frameStart = std::chrono::steady_clock::now();

        // ── 1. Capture ────────────────────────────────────────────────────────
        //  capture() returns false if called too early (FPS pacing built in).
        //  No sleep needed here — the capturer handles timing internally.
        uint64_t captureTimestamp = 0;

        try
        {
            if (!m_capturer.capture(rawFrame, captureTimestamp))
            {
                // Too early for the next frame — yield briefly and retry.
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
        }
        catch (const std::exception& e)
        {
            OutputDebugStringA(("[StreamManager] capture error: " +
                std::string(e.what()) + "\n").c_str());
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        // ── 2. Compress ───────────────────────────────────────────────────────
        //  Quality is read from the capturer so adjustStreamingParameters()
        //  only needs to call m_capturer.setQuality() and both sides stay in
        //  sync automatically.
        const int quality = m_capturer.getQuality();
        const int width = m_capturer.getWidth();
        const int height = m_capturer.getHeight();

        try
        {
            m_compressor.compress(rawFrame, width, height, quality, jpeg);
        }
        catch (const std::exception& e)
        {
            OutputDebugStringA(("[StreamManager] compress error: " +
                std::string(e.what()) + "\n").c_str());
            continue;
        }

        // ── 3. Assemble Super Packet ──────────────────────────────────────────
        //
        //  Wire layout:
        //    [TotalSize:4B] [Type:1B][Timestamp:8B][PayloadSize:4B][JPEG:NB]
        //
        const std::size_t reserveHint =
            kTotalSizeFieldBytes + kSubPacketHeaderBytes + jpeg.size();

        m_assembler.beginPacket(reserveHint);
        m_assembler.addSubPacket(PacketType::Screen, jpeg, captureTimestamp);

        // IMPORTANT: copy finalize()'s const-ref to a local vector BEFORE
        // any subsequent beginPacket() call — the ref becomes invalid after it.
        const std::vector<uint8_t> wirePacket = m_assembler.finalize();

        // ── 4. Send ───────────────────────────────────────────────────────────
        const auto sendStart = std::chrono::steady_clock::now();
        bool       sendOk = false;

        try
        {
            sendOk = m_socket.sendPacket(wirePacket);
        }
        catch (const std::exception& e)
        {
            OutputDebugStringA(("[StreamManager] send error: " +
                std::string(e.what()) + "\n").c_str());
            m_running.store(false);
            break;
        }

        if (!sendOk)
        {
            OutputDebugStringA("[StreamManager] Peer disconnected.\n");
            m_running.store(false);
            break;
        }

        const auto sendEnd = std::chrono::steady_clock::now();
        const int  sendMs = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                sendEnd - sendStart).count());

        // ── 5. Adaptive bitrate ───────────────────────────────────────────────
        if (sendMs > kSlowSendMs)
        {
            m_slowSendEvents.fetch_add(1);
            if (++consecutiveSlowSends >= kSlowSendThreshold)
            {
                adjustStreamingParameters();
                consecutiveSlowSends = 0;
                framesSinceRecover = 0;
            }
        }
        else
        {
            consecutiveSlowSends = 0;
            if (++framesSinceRecover >= 60)
            {
                recoverStreamingParameters();
                framesSinceRecover = 0;
            }
        }

        // ── 6. Statistics ─────────────────────────────────────────────────────
        m_framesSent.fetch_add(1);
        m_bytesSent.fetch_add(wirePacket.size());

        const int64_t frameMs = static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - frameStart).count());
        m_totalFrameMs.fetch_add(frameMs);
    }
}

// ── Audio loop ────────────────────────────────────────────────────────────────

void StreamManager::audioLoop() noexcept
{
    std::vector<uint8_t> pcm;
    uint64_t             audioTs = 0;

    while (m_running.load())
    {
        // Blocks up to 100 ms — returns false on timeout or after audio.stop()
        if (!m_audio.getAudioFrame(pcm, audioTs))
            continue;

        const std::size_t reserveHint =
            kTotalSizeFieldBytes + kSubPacketHeaderBytes + pcm.size();

        m_assembler.beginPacket(reserveHint);
        m_assembler.addSubPacket(PacketType::Audio, pcm, audioTs);

        const std::vector<uint8_t> wirePacket = m_assembler.finalize();

        try
        {
            if (!m_socket.sendPacket(wirePacket))
            {
                m_running.store(false);
                break;
            }
        }
        catch (const std::exception& e)
        {
            OutputDebugStringA(("[StreamManager] audio send error: " +
                std::string(e.what()) + "\n").c_str());
            m_running.store(false);
            break;
        }

        m_bytesSent.fetch_add(wirePacket.size());
    }
}