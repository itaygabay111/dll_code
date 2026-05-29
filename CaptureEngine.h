#pragma once

#include <atomic>
#include <mutex>
#include <queue>
#include <memory>
#include <wrl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include "Buffer.h"
#include "MemoryPool.h"
#include "SourceReaderCallback.h"

class CaptureEngine final {
public:
    static CaptureEngine& getInstance();

    bool startCapture(UINT32 width, UINT32 height, UINT32 fps);
    void stopCapture();

    // Non-blocking; returns false if no frame available
    bool tryGetFrame(std::shared_ptr<Buffer>& outBuffer);

    bool isRunning() const noexcept { return m_running.load(std::memory_order_acquire); }

private:
    friend class SourceReaderCallback;

    CaptureEngine();
    ~CaptureEngine();
    CaptureEngine(const CaptureEngine&) = delete;
    CaptureEngine& operator=(const CaptureEngine&) = delete;

    // Called by internal MF callback when a new sample arrives
    void onSample(IMFSample* pSample, LONGLONG timestamp, BOOL isKeyFrame);

    // Called by callback to request the next sample
    void requestNextSample();

    // Internal helpers
    bool initializeMediaFoundation();
    void shutdownMediaFoundation();
    bool setupSourceReader(UINT32 width, UINT32 height, UINT32 fps);
    void releaseSourceReader();

    std::atomic<bool> m_running{ false };

    Microsoft::WRL::ComPtr<IMFMediaSource> m_mediaSource;
    Microsoft::WRL::ComPtr<IMFSourceReader> m_sourceReader;
    IMFSourceReaderCallback* m_callback = nullptr; // owned via COM ref-count

    // Simple thread-safe queue of ready buffers
    std::mutex m_queueMutex;
    std::queue<std::shared_ptr<Buffer>> m_frameQueue;

    // For MF init reference-counting if needed
    bool m_mfInitialized = false;

};