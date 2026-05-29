#include "CaptureEngine.h"
#include <mferror.h>
#include <iostream>

// connect microsoft libraries
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "Propsys.lib")

using Microsoft::WRL::ComPtr;

/**
 * Implements the Singleton pattern to ensure only one CaptureEngine exists.
 * This centralizes camera resource management.
 */
CaptureEngine& CaptureEngine::getInstance()
{
    static CaptureEngine instance;
    return instance;
}

CaptureEngine::CaptureEngine() = default;

/**
 * Destructor ensures that capture is stopped and WMF resources are released
 * to prevent memory leaks or hardware being "locked" by the OS.
 */
CaptureEngine::~CaptureEngine()
{
    stopCapture();
    shutdownMediaFoundation();
}

/**
 * Initializes the Windows Media Foundation platform.
 * Must be called before any media operations can take place.
 */
bool CaptureEngine::initializeMediaFoundation()
{
    if (m_mfInitialized)
    {
        return true;
    }

    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (SUCCEEDED(hr))
    {
        m_mfInitialized = true;
        return true;
    }

    // TODO: log hr
    return false;
}

/**
 * Shuts down the Media Foundation platform and releases system-level resources.
 */
void CaptureEngine::shutdownMediaFoundation()
{
    if (!m_mfInitialized)
    {
        return;
    }

    MFShutdown();
    m_mfInitialized = false;
}


/**
 * Enumerates video devices, activates the camera, and configures the Source Reader.
 * Sets the pipeline to Asynchronous mode for non-blocking frame capture.
 */
bool CaptureEngine::setupSourceReader(UINT32 width, UINT32 height, UINT32 fps)
{
    HRESULT hr = S_OK;

    Microsoft::WRL::ComPtr<IMFAttributes> pConfig;
    Microsoft::WRL::ComPtr<IMFAttributes> pReaderAttributes;
    IMFActivate** ppDevices = nullptr;
    UINT32 count = 0;

    hr = MFCreateAttributes(&pConfig, 1);
    if (FAILED(hr)) return false;

    hr = pConfig->SetGUID(
        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
        MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) return false;

    hr = MFEnumDeviceSources(pConfig.Get(), &ppDevices, &count);
    if (FAILED(hr) || count == 0) return false;

    hr = ppDevices[0]->ActivateObject(IID_PPV_ARGS(&m_mediaSource));

    for (UINT32 i = 0; i < count; ++i) { ppDevices[i]->Release(); }
    CoTaskMemFree(ppDevices);

    if (FAILED(hr)) return false;

    if (!m_callback)
    {
        m_callback = new SourceReaderCallback(this);
    }

    hr = MFCreateAttributes(&pReaderAttributes, 2);
    if (FAILED(hr)) return false;

    hr = pReaderAttributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, m_callback);
    if (FAILED(hr)) return false;

    hr = pReaderAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    if (FAILED(hr)) return false;

    hr = MFCreateSourceReaderFromMediaSource(
        m_mediaSource.Get(),
        pReaderAttributes.Get(),
        &m_sourceReader);
    if (FAILED(hr)) return false;

    hr = m_sourceReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = m_sourceReader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (FAILED(hr)) return false;

    // --- החלק החדש שצריך להוסיף כאן ---
    // הגדרת פורמט יציאה (NV12) כדי שהמצלמה תתאים למקודד
    Microsoft::WRL::ComPtr<IMFMediaType> pType;
    hr = MFCreateMediaType(&pType);
    if (SUCCEEDED(hr)) {
        pType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        pType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(pType.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(pType.Get(), MF_MT_FRAME_RATE, fps, 1);
        pType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

        // מחייבים את ה-Source Reader להשתמש בפורמט הזה
        hr = m_sourceReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, pType.Get());
        if (FAILED(hr)) {
            std::cerr << "[CaptureEngine] Failed to set NV12 media type" << std::endl;
            return false;
        }
    }
    // --- סוף החלק החדש ---

    requestNextSample();

    return true;
}

/**
 * Releases the Source Reader and COM interfaces associated with the camera.
 */
void CaptureEngine::releaseSourceReader()
{
    m_sourceReader.Reset();
    m_mediaSource.Reset();

    if (m_callback)
    {
        m_callback->Release();
        m_callback = nullptr;
    }
}

/**
 * Starts the capture loop. Initializes the engine and sets the running flag.
 */
bool CaptureEngine::startCapture(UINT32 width, UINT32 height, UINT32 fps)
{
    if (m_running.load(std::memory_order_acquire)) return true;

    if (!initializeMediaFoundation()) return false;

    // 1. חישוב גודל הבאפר (Width * Height * 1.5 עבור פורמט NV12)
    size_t frameSize = static_cast<size_t>(width * height * 1.5);

    // 2. קריאה לפונקציה הנכונה: init (ולא initialize)
    // אנחנו מקצים 10 באפרים מראש
    MemoryPool::getInstance().init(10, frameSize);

    // 3. סימון שהמנוע רץ
    m_running.store(true, std::memory_order_release);

    // 4. הקמת ה-Reader
    if (!setupSourceReader(width, height, fps)) {
        m_running.store(false, std::memory_order_release);
        releaseSourceReader();
        return false;
    }

    return true;
}

/**
 * Stops the capture loop and clears any pending frames in the queue.
 */
void CaptureEngine::stopCapture()
{
    if (!m_running.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }

    releaseSourceReader();

    // Clear any queued frames
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        while (!m_frameQueue.empty())
        {
            m_frameQueue.pop();
        }
    }
}

/**
 * Attempts to retrieve a processed frame from the internal queue.
 * Used by the consumer thread (e.g., the Network/Encoder layer).
 */
bool CaptureEngine::tryGetFrame(std::shared_ptr<Buffer>& outBuffer)
{
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_frameQueue.empty())
    {
        return false;
    }

    outBuffer = m_frameQueue.front();
    m_frameQueue.pop();
    return true;
}

/**
 * Internal logic triggered when a new frame (sample) is ready.
 * Transfers data from WMF memory to the optimized Memory Pool.
 */
void CaptureEngine::onSample(IMFSample* pSample, LONGLONG timestamp, BOOL isKeyFrame)
{
    // 1. Check if the engine is still running and the sample is valid
    if (!m_running.load(std::memory_order_acquire) || !pSample)
    {
        return;
    }

    Microsoft::WRL::ComPtr<IMFMediaBuffer> pMediaBuffer;
    HRESULT hr = pSample->ConvertToContiguousBuffer(&pMediaBuffer);
    if (FAILED(hr) || !pMediaBuffer)
    {
        return;
    }

    auto buffer = MemoryPool::getInstance().acquireBuffer();
    if (!buffer) {
        // אם זה מודפס, הבעיה היא ב-MemoryPool (נגמרו לו הבאפרים או שהוא לא אותחל)
        std::cerr << "[DEBUG] FAILED to acquire buffer from MemoryPool!" << std::endl;
        return;
    }

    BYTE* pData = nullptr;
    DWORD maxLen = 0;
    DWORD currLen = 0;

    // Lock the buffer to get a direct pointer to the raw pixel data
    hr = pMediaBuffer->Lock(&pData, &maxLen, &currLen);
    if (SUCCEEDED(hr) && pData)
    {
        auto buffer = MemoryPool::getInstance().acquireBuffer();
        if (buffer)
        {
            const size_t capacity = buffer->getBufferCapacity();
            const size_t toCopy = (static_cast<size_t>(currLen) <= capacity)
                ? static_cast<size_t>(currLen)
                : capacity;

            // Copy raw bytes into our pool-managed memory
            std::memcpy(buffer->getData(), pData, toCopy);

            buffer->setSize(toCopy);
            buffer->timestamp = timestamp;
            buffer->isKeyFrame = (isKeyFrame != FALSE);

            // Push the ready buffer into the queue for the consumer thread
            {
                std::lock_guard<std::mutex> lock(m_queueMutex);
                m_frameQueue.push(buffer);
            }
        }

        // Unlock the Media Foundation buffer
        pMediaBuffer->Unlock();
    }
    requestNextSample();
}

/**
 * Requests the next sample from the Source Reader to keep the stream moving.
 * Part of the async request-response capture cycle.
 */
void CaptureEngine::requestNextSample()
{
    if (!m_sourceReader) return;

    HRESULT hr = m_sourceReader->ReadSample(
        MF_SOURCE_READER_FIRST_VIDEO_STREAM,
        0, nullptr, nullptr, nullptr, nullptr);

    if (FAILED(hr)) {
        std::cout << "[CaptureEngine] ReadSample failed! HR: " << std::hex << hr << std::endl;
    }
}

