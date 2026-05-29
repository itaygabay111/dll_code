/**
 * StreamingEngine.cpp
 *
 * Complete implementation of the IStreamingEngine DLL.
 *
 * Build this file with STREAMING_DLL_EXPORTS defined (project property or
 * /DSTREAMING_DLL_EXPORTS on the command line) to export the factory symbols.
 *
 * Consumers link against the import library and include only IStreamingEngine.h.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
 // ... שאר ה-Includes שלך


#include "StreamingEngine.h"

// Protocol parsing — pulls in kTotalSizeFieldBytes, kSubPacketHeaderBytes,
// PacketType, ParsedPacket, and PacketParser.
#include "PacketParser.h"

#include <cassert>
#include <cstring>
#include <iostream>

// ── Constructor / Destructor ──────────────────────────────────────────────────

StreamingEngine::StreamingEngine()
{
    // Initialise the memory pool once per process.
    // init() is idempotent — repeated calls are ignored.
    MemoryPool::getInstance().init(kPoolCount, kVideoFrameBytes);
}

StreamingEngine::~StreamingEngine() noexcept
{
    Stop();
}

// ── IStreamingEngine — configuration ─────────────────────────────────────────

void StreamingEngine::SetVideoCallback(OnVideoFrameCallback callback)
{
    // Must be called before Start() — no locking needed.
    _videoCallback = callback;
}

void StreamingEngine::SetAudioCallback(OnAudioFrameCallback callback)
{
    _audioCallback = callback;
}

// ── IStreamingEngine — lifecycle ──────────────────────────────────────────────

bool StreamingEngine::Start(int port)
{
    if (_running.exchange(true))
        return false;   // Already running

    _port = port;

    if (port > 0)
    {
        // ── Receiver / viewer mode ────────────────────────────────────────────
        // הפתרון: אנחנו פותחים את ה-Thread מיד! 
        // את כל הלוגיקה החוסמת (כולל ה-listen) נעשה בתוך פונקציית למדא ב-Thread

        _networkThread = std::thread([this, port]() {
            try
            {
                _socket = std::make_unique<SocketManager>();

                std::cout << "[StreamingEngine] Waiting for sender to connect on port " << port << "..." << std::endl;
                _socket->listen(port);

                this->NetworkLoop();
            }
            catch (const std::exception& e)
            {
                std::cerr << "[StreamingEngine] Socket init or listen failed: " << e.what() << std::endl;
                _running.store(false);
                _socket.reset();
            }
            });
    }
    else
    {
        // ── Capture / sender mode ─────────────────────────────────────────────
        if (!CaptureEngine::getInstance().startCapture(
            kCaptureWidth, kCaptureHeight, kCaptureFps))
        {
            std::cerr << "[StreamingEngine] CaptureEngine failed to start." << std::endl;
            _running.store(false);
            return false;
        }
        _networkThread = std::thread(&StreamingEngine::CaptureLoop, this);
    }

    return true; 
}

void StreamingEngine::Stop()
{
    if (!_running.exchange(false))
        return;   // Already stopped

    // Stop capture (safe to call even if not in capture mode).
    CaptureEngine::getInstance().stopCapture();

    // Disconnect the socket so NetworkLoop's blocking recv returns.
    {
        std::lock_guard<std::mutex> lock(_socketMutex);
        if (_socket) _socket->disconnect();
    }

    if (_networkThread.joinable())
        _networkThread.join();

    // Destroy the socket after the thread has exited.
    {
        std::lock_guard<std::mutex> lock(_socketMutex);
        _socket.reset();
    }

    // Any buffers still in the registry have been leaked by the host.
    // We log and forcibly clear to avoid a pool starvation on restart.
    {
        std::lock_guard<std::mutex> lock(_registryMutex);
        if (!_bufferRegistry.empty())
        {
            std::cerr << "[StreamingEngine] WARNING: "
                << _bufferRegistry.size()
                << " buffer(s) not released by host before Stop()."
                << std::endl;
            _bufferRegistry.clear();  // shared_ptrs destroyed → pool reclaims
        }
    }
}

// ── IStreamingEngine — input forwarding ──────────────────────────────────────

void StreamingEngine::SendInput(const std::vector<uint8_t>& inputPacket)
{
    std::lock_guard<std::mutex> lock(_socketMutex);
    if (!_socket || !_socket->isConnected()) return;

    try
    {
        _socket->sendPacket(inputPacket);
    }
    catch (const std::exception& e)
    {
        std::cerr << "[StreamingEngine] SendInput error: " << e.what() << std::endl;
    }
}

// ── IStreamingEngine — memory management ─────────────────────────────────────

void StreamingEngine::ReleaseFrame(uint8_t* buffer)
{
    if (!buffer) return;

    std::lock_guard<std::mutex> lock(_registryMutex);
    auto it = _bufferRegistry.find(buffer);
    if (it != _bufferRegistry.end())
    {
        // Erasing the shared_ptr triggers the MemoryPool's custom deleter,
        // which returns the underlying Buffer* to the free queue.
        _bufferRegistry.erase(it);
    }
    else
    {
        // The host passed a pointer it didn't receive from us — log and ignore.
        std::cerr << "[StreamingEngine] ReleaseFrame: unknown buffer pointer "
            << static_cast<void*>(buffer) << std::endl;
    }
}

// ── Internal: frame dispatch ──────────────────────────────────────────────────

bool StreamingEngine::dispatchFrame(OnVideoFrameCallback callback,
    const uint8_t* src,
    size_t                byteCount,
    uint32_t              timestamp,
    int                   width,
    int                   height)
{
    if (!callback || !src || byteCount == 0) return false;

    // Acquire a pool buffer large enough for the frame data.
    auto poolBuf = MemoryPool::getInstance().acquireBuffer();
    if (!poolBuf)
    {
        std::cerr << "[StreamingEngine] Pool exhausted — video frame dropped."
            << std::endl;
        return false;
    }

    // Copy raw pixel data into the pool buffer.
    const size_t capacity = poolBuf->getBufferCapacity();
    const size_t toCopy = min(byteCount, capacity);
    std::memcpy(poolBuf->getData(), src, toCopy);
    poolBuf->setSize(toCopy);
    poolBuf->timestamp = static_cast<LONGLONG>(timestamp);

    uint8_t* rawPtr = poolBuf->getData();

    // Register the raw pointer → shared_ptr mapping BEFORE firing the
    // callback so that ReleaseFrame() can always find it, even if the
    // host calls it from within the callback.
    {
        std::lock_guard<std::mutex> lock(_registryMutex);
        _bufferRegistry[rawPtr] = poolBuf;
    }

    // Build FrameData — only plain data crosses the DLL boundary.
    FrameData fd{};
    fd.buffer = rawPtr;
    fd.size = toCopy;
    fd.timestamp = timestamp;
    fd.width = width;
    fd.height = height;

    // Fire the callback.  The host MUST call ReleaseFrame(fd.buffer) when done.
    callback(fd);

    return true;
}

bool StreamingEngine::dispatchAudio(OnAudioFrameCallback callback,
    const uint8_t* src,
    size_t                byteCount,
    uint32_t              timestamp)
{
    if (!callback || !src || byteCount == 0) return false;

    auto poolBuf = MemoryPool::getInstance().acquireBuffer();
    if (!poolBuf)
    {
        std::cerr << "[StreamingEngine] Pool exhausted — audio frame dropped."
            << std::endl;
        return false;
    }

    const size_t capacity = poolBuf->getBufferCapacity();
    const size_t toCopy = min(byteCount, capacity);
    std::memcpy(poolBuf->getData(), src, toCopy);
    poolBuf->setSize(toCopy);

    uint8_t* rawPtr = poolBuf->getData();

    {
        std::lock_guard<std::mutex> lock(_registryMutex);
        _bufferRegistry[rawPtr] = poolBuf;
    }

    FrameData fd{};
    fd.buffer = rawPtr;
    fd.size = toCopy;
    fd.timestamp = timestamp;
    fd.width = 0;   // N/A for audio
    fd.height = 0;

    callback(fd);
    return true;
}

// ── NetworkLoop (receiver / viewer mode) ──────────────────────────────────────

void StreamingEngine::NetworkLoop() noexcept
{
    // Register callbacks with PacketParser — one parser instance per thread.
    PacketParser parser;

    // ── Video callback ────────────────────────────────────────────────────────
    // The ParsedPacket carries: type, timestamp (ms), payload (zero-copy span).
    // We copy the payload into a pool buffer and fire the host's video callback.
    parser.registerCallback(PacketType::Screen,
        [this](const ParsedPacket& pkt)
        {
            if (!_videoCallback) return;

            // The protocol encodes width/height as the first 8 bytes of the
            // Screen payload: [width:4 LE][height:4 LE][pixels:N]
            // Minimum payload: 8 bytes header + 1 byte pixel data.
            constexpr size_t kMetaBytes = 8;
            if (pkt.payload.size() < kMetaBytes) return;

            const uint8_t* meta = pkt.payload.data();

            int width = 0;
            int height = 0;
            std::memcpy(&width, meta + 0, 4);
            std::memcpy(&height, meta + 4, 4);

            const uint8_t* pixels = meta + kMetaBytes;
            const size_t   pixelSize = pkt.payload.size() - kMetaBytes;

            dispatchFrame(
                _videoCallback,
                pixels,
                pixelSize,
                static_cast<uint32_t>(pkt.timestamp),
                width,
                height);
        });

    // ── Audio callback ────────────────────────────────────────────────────────
    parser.registerCallback(PacketType::Audio,
        [this](const ParsedPacket& pkt)
        {
            if (!_audioCallback) return;

            dispatchAudio(
                _audioCallback,
                pkt.payload.data(),
                pkt.payload.size(),
                static_cast<uint32_t>(pkt.timestamp));
        });

    // ── Receive loop ──────────────────────────────────────────────────────────
    std::vector<uint8_t> recvBuffer;
    recvBuffer.reserve(kVideoFrameBytes + 64);

    while (_running.load())
    {
        bool ok = false;
        try
        {
            std::lock_guard<std::mutex> lock(_socketMutex);
            if (!_socket || !_socket->isConnected()) break;
            ok = _socket->receivePacket(recvBuffer);
        }
        catch (const std::exception& e)
        {
            std::cerr << "[StreamingEngine] Receive error: " << e.what() << std::endl;
            break;
        }

        if (!ok)
        {
            std::cerr << "[StreamingEngine] Peer disconnected." << std::endl;
            break;
        }

        // Parse the Super Packet — fires the registered callbacks above.
        try
        {
            parser.parse(recvBuffer);
        }
        catch (const std::exception& e)
        {
            std::cerr << "[StreamingEngine] Parse error: " << e.what() << std::endl;
            // Don't break — try the next packet; it may be valid.
        }
    }

    _running.store(false);
}

// ── CaptureLoop (sender / server mode) ───────────────────────────────────────

void StreamingEngine::CaptureLoop() noexcept
{
    CaptureEngine& capture = CaptureEngine::getInstance();

    while (_running.load())
    {
        std::shared_ptr<Buffer> frame;

        if (!capture.tryGetFrame(frame) || !frame)
        {
            // No frame ready yet — yield to avoid busy-spinning.
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }

        if (!_videoCallback)
            continue;   // Host hasn't set a callback — discard the frame.

        // CaptureEngine stores NV12 frames; width and height are embedded in
        // the buffer via the dimensions passed to startCapture().
        dispatchFrame(
            _videoCallback,
            frame->getData(),
            frame->getBufferSize(),
            static_cast<uint32_t>(frame->timestamp),
            static_cast<int>(kCaptureWidth),
            static_cast<int>(kCaptureHeight));
    }
}

// ── Factory functions (C ABI — no name mangling) ──────────────────────────────

extern "C" STREAMING_API IStreamingEngine* CreateStreamingEngine()
{
    return new StreamingEngine();
}

extern "C" STREAMING_API void DestroyStreamingEngine(IStreamingEngine* engine)
{
    delete engine;
}