#pragma once

/**
 * StreamingEngine.h
 *
 * Internal header — NOT part of the public DLL surface.
 * DLL consumers only see IStreamingEngine.h.
 *
 * Included only by StreamingEngine.cpp.
 */

#include "IStreamingEngine.h"
#include "CaptureEngine.h"
#include "MemoryPool.h"
#include "SocketManager.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

 // ── StreamingEngine ───────────────────────────────────────────────────────────

 /**
  * StreamingEngine  (concrete implementation of IStreamingEngine)
  *
  * Responsibilities
  * ────────────────
  *  • Receive mode (client/viewer):
  *      SocketManager listens on the given port.
  *      NetworkLoop() reads fully-framed packets, parses them, acquires a
  *      MemoryPool buffer, copies pixel data in, and fires the host callback.
  *
  *  • Capture mode (server/controlled machine):
  *      CaptureEngine captures NV12 frames from the webcam into pool buffers.
  *      The same video loop fires the host callback with the captured frame.
  *
  *  • Input forwarding:
  *      SendInput() forwards raw input packets back to the server over the
  *      same SocketManager connection.
  *
  *  • Memory ownership:
  *      Every buffer handed to the host via a callback is a raw pointer into
  *      a MemoryPool-managed Buffer.  The DLL keeps a map of pointer → Buffer
  *      so ReleaseFrame() can return the Buffer to the pool safely.
  *
  * Thread model
  * ────────────
  *  • _networkThread  — receives packets, fires _videoCallback / _audioCallback
  *  • Callbacks are invoked from _networkThread.  They must return quickly;
  *    the host should copy the data and call ReleaseFrame immediately.
  *
  * ABI safety
  * ──────────
  *  • Only primitive types and raw pointers cross the DLL boundary.
  *  • No STL containers or exceptions are thrown across the boundary.
  */
class StreamingEngine final : public IStreamingEngine
{
public:
    StreamingEngine();
    ~StreamingEngine() noexcept override;

    // ── IStreamingEngine interface ────────────────────────────────────────────

    /**
     * Start the engine.
     *
     * Receiver mode  (port > 0):  listens on TCP port, waits for a sender.
     * Capture mode   (port == 0): starts the local webcam capture pipeline.
     *
     * @param port  TCP port to listen on.  Pass 0 to start in capture-only mode.
     * @return true on success, false if already running or initialisation fails.
     */
    bool Start(int port) override;

    /// Stop all threads, disconnect sockets, release capture resources.
    void Stop() override;

    void SetVideoCallback(OnVideoFrameCallback callback) override;
    void SetAudioCallback(OnAudioFrameCallback callback) override;

    /**
     * Send a raw input packet to the remote end (keyboard, mouse events, etc.).
     * Thread-safe — may be called from any thread at any time.
     */
    void SendInput(const std::vector<uint8_t>& inputPacket) override;

    /**
     * Return a frame buffer to the DLL's memory pool.
     *
     * MUST be called by the host after every callback once the host has
     * finished reading the data.  Failing to call this will exhaust the pool.
     *
     * @param buffer  The buffer pointer originally received in FrameData.buffer.
     */
    void ReleaseFrame(uint8_t* buffer) override;

private:
    // ── Internal helpers ──────────────────────────────────────────────────────

    /// Main network receive loop — runs on _networkThread.
    void NetworkLoop() noexcept;

    /// Local capture loop — runs on _networkThread when port == 0.
    void CaptureLoop() noexcept;

    /**
     * Acquire a pool buffer, copy `src` bytes into it, register the raw
     * pointer in _bufferRegistry, and fire `callback` with a filled FrameData.
     *
     * Called from the network / capture thread.
     * Returns false if the pool is exhausted (frame is dropped).
     */
    bool dispatchFrame(OnVideoFrameCallback callback,
        const uint8_t* src,
        size_t                byteCount,
        uint32_t              timestamp,
        int                   width,
        int                   height);

    bool dispatchAudio(OnAudioFrameCallback callback,
        const uint8_t* src,
        size_t                byteCount,
        uint32_t              timestamp);

    // ── Configuration ─────────────────────────────────────────────────────────

    static constexpr UINT32 kCaptureWidth = 1280;
    static constexpr UINT32 kCaptureHeight = 720;
    static constexpr UINT32 kCaptureFps = 30;

    // Pool sizing: 10 video frames + 8 audio frames at NV12 720p size
    static constexpr size_t kVideoFrameBytes = kCaptureWidth * kCaptureHeight * 3 / 2;
    static constexpr size_t kPoolCount = 18;

    // ── State ─────────────────────────────────────────────────────────────────

    std::atomic<bool> _running{ false };
    int               _port = 0;         ///< 0 = capture mode, >0 = receiver mode

    std::thread _networkThread;

    // Callbacks — written once before Start(), read on network thread.
    // No mutex needed: writes happen-before the thread is spawned.
    OnVideoFrameCallback _videoCallback = nullptr;
    OnAudioFrameCallback _audioCallback = nullptr;

    // ── Socket ────────────────────────────────────────────────────────────────
    // Unique_ptr so it can be constructed lazily and destroyed on Stop().
    std::unique_ptr<SocketManager> _socket;
    mutable std::mutex             _socketMutex; ///< Guards SendInput vs NetworkLoop

    // ── Buffer registry ───────────────────────────────────────────────────────
    //
    //  When we hand a raw uint8_t* to the host via a callback, we must keep
    //  the shared_ptr alive until the host calls ReleaseFrame().  This map
    //  ties the raw pointer back to its owning shared_ptr so we can erase it
    //  (and thereby trigger the pool's custom deleter) on ReleaseFrame().
    //
    std::mutex                                          _registryMutex;
    std::unordered_map<uint8_t*, std::shared_ptr<Buffer>> _bufferRegistry;
};