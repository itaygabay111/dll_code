#pragma once

#include <cstdint>
#include <vector>
#include <memory>
#include <mutex>
#include <wrl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>

// bug check
#include <Unknwn.h> // חובה עבור IUnknown ו-Release
#include <wrl/client.h> // אם אתה משתמש ב-Microsoft::WRL::ComPtr

#include "Buffer.h"

class VideoEncoder final
{
public:
    VideoEncoder();
    ~VideoEncoder();

    
    bool initialize(UINT32 width, UINT32 height, UINT32 bitrate, UINT32 fps = 30);

    void shutdown();


    bool encodeFrame(const std::shared_ptr<Buffer>& inputFrame,
        std::vector<uint8_t>& outputBitstream,
        bool& isKeyFrame);

    bool isInitialized() const noexcept { return m_initialized; }

private:
    bool createEncoderMFT();
    bool configureInputType();
    bool configureOutputType();

    bool extractEncodedData(IMFSample* sample,
        std::vector<uint8_t>& outputBitstream,
        bool& isKeyFrame);

    mutable std::mutex m_mutex;

    Microsoft::WRL::ComPtr<IMFTransform> m_encoder;
    bool   m_initialized = false;
    UINT32 m_width = 0;
    UINT32 m_height = 0;
    UINT32 m_bitrate = 0;
    UINT32 m_fps = 0;

    DWORD  m_inputStreamId = 0;
    DWORD  m_outputStreamId = 0;
};