#include "VideoEncoder.h"
#include <codecapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <iostream>


/**
 * Constructor: Initializes members to default values.
 * Internal mutex ensures thread-safe access during construction.
 */
VideoEncoder::VideoEncoder() : m_initialized(false), m_width(0), m_height(0), m_bitrate(0), m_fps(0)
{}

/**
 * Destructor: Automatically shuts down the encoder to release hardware resources.
 */
VideoEncoder::~VideoEncoder()
{
    shutdown();
}

/**
 * Initializes the H.264 encoder by finding a suitable MFT and configuring
 * input/output stream parameters (Resolution, Bitrate, Frame Rate).
 */
bool VideoEncoder::initialize(UINT32 width, UINT32 height, UINT32 bitrate, UINT32 fps)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_initialized) return true;

    m_width = width;
    m_height = height;
    m_bitrate = bitrate;
    m_fps = fps;

    // 1. אתחול Media Foundation
    MFStartup(MF_VERSION);

    MFT_REGISTER_TYPE_INFO outputTypeInfo = { MFMediaType_Video, MFVideoFormat_H264 };
    IMFActivate** ppActivate = nullptr;
    UINT32 count = 0;

    // חיפוש מקודדים זמינים במערכת
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER, // שימוש ב-ALL כדי למצוא גם Software
        nullptr, &outputTypeInfo, &ppActivate, &count);

    if (FAILED(hr) || count == 0) {
        std::cerr << "[Encoder Error] No H.264 encoders found." << std::endl;
        return false;
    }

    bool success = false;
    for (UINT32 i = 0; i < count; i++) {
        m_encoder.Reset();

        hr = ppActivate[i]->ActivateObject(IID_PPV_ARGS(&m_encoder));
        if (FAILED(hr) || !m_encoder) continue;

        // --- שלב קריטי: זיהוי ה-Stream IDs הנכונים של המקודד הספציפי ---
        DWORD inCount = 0, outCount = 0;
        if (SUCCEEDED(m_encoder->GetStreamCount(&inCount, &outCount))) {
            std::vector<DWORD> inIDs(inCount), outIDs(outCount);
            if (SUCCEEDED(m_encoder->GetStreamIDs(inCount, inIDs.data(), outCount, outIDs.data()))) {
                m_inputStreamId = inIDs[0];
                m_outputStreamId = outIDs[0];
            }
            else {
                // אם המקודד לא תומך ב-GetStreamIDs, ברירת המחדל היא 0
                m_inputStreamId = 0;
                m_outputStreamId = 0;
            }
        }

        // --- חוק הזהב: קודם Output אחר כך Input ---
        if (configureOutputType()) {
            if (configureInputType()) {
                success = true;
                std::cout << "[Encoder] Successfully initialized Encoder #" << i << std::endl;
                break;
            }
            else {
                std::cout << "[Encoder] Index " << i << " accepted H264 but rejected NV12." << std::endl;
            }
        }
        else {
            std::cout << "[Encoder] Index " << i << " rejected H264 output." << std::endl;
        }

        m_encoder.Reset();
    }

    // ניקוי מערך ה-Activation
    for (UINT32 i = 0; i < count; i++) {
        if (ppActivate[i]) ppActivate[i]->Release();
    }
    CoTaskMemFree(ppActivate);

    if (!success) {
        std::cerr << "CRITICAL: Could not find any encoder that supports NV12 -> H264" << std::endl;
        return false;
    }

    // הודעה למקודד שהתחלנו להזרים
    m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    m_initialized = true;
    return true;
}
/**
 * Releases the MFT object and cleans up all Media Foundation resources.
 * Essential for preventing GPU memory leaks.
 */
void VideoEncoder::shutdown()
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if (!m_initialized)
    {
        return;
    }

    if (m_encoder)
    {
        m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_encoder->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        m_encoder.Reset();
    }

    m_initialized = false;
    m_width = m_height = m_bitrate = m_fps = 0;
    m_inputStreamId = m_outputStreamId = 0;
}

/**
 * The core encoding loop: Converts a raw frame from the MemoryPool into an H.264 bitstream.
 * Handles both providing input to the MFT and pulling the compressed output.
 */
bool VideoEncoder::encodeFrame(const std::shared_ptr<Buffer>& inputFrame,
    std::vector<uint8_t>& outputBitstream,
    bool& isKeyFrame)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    outputBitstream.clear(); // וודא שהוקטור נקי בתחילת כל סבב
    isKeyFrame = false;

    if (!m_initialized || !m_encoder || !inputFrame) return false;

    // --- שלב 1: הכנסת פריים למקודד ---
    Microsoft::WRL::ComPtr<IMFSample> sample;
    HRESULT hr = MFCreateSample(&sample);
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IMFMediaBuffer> mediaBuffer;
    hr = MFCreateMemoryBuffer(static_cast<DWORD>(inputFrame->getBufferSize()), &mediaBuffer);
    if (FAILED(hr)) return false;

    BYTE* pData = nullptr;
    hr = mediaBuffer->Lock(&pData, nullptr, nullptr);
    if (SUCCEEDED(hr)) {
        std::memcpy(pData, inputFrame->getData(), inputFrame->getBufferSize());
        mediaBuffer->Unlock();
    }
    mediaBuffer->SetCurrentLength(static_cast<DWORD>(inputFrame->getBufferSize()));
    sample->AddBuffer(mediaBuffer.Get());
    sample->SetSampleTime(inputFrame->timestamp);
    sample->SetSampleDuration(10'000'000LL / m_fps);

    hr = m_encoder->ProcessInput(m_inputStreamId, sample.Get(), 0);
    if (FAILED(hr)) return false;

    // --- שלב 2: הוצאת מידע מקודד (בלולאה) ---
    MFT_OUTPUT_STREAM_INFO streamInfo = {};
    m_encoder->GetOutputStreamInfo(m_outputStreamId, &streamInfo);

    MFT_OUTPUT_DATA_BUFFER outputData = {};
    outputData.dwStreamID = m_outputStreamId;
    
    // הכנת באפר ליציאה
    Microsoft::WRL::ComPtr<IMFSample> outSample;
    hr = MFCreateSample(&outSample);
    Microsoft::WRL::ComPtr<IMFMediaBuffer> outBuffer;
    hr = MFCreateMemoryBuffer(streamInfo.cbSize, &outBuffer);
    outSample->AddBuffer(outBuffer.Get());
    outputData.pSample = outSample.Get();

    DWORD status = 0;
    hr = m_encoder->ProcessOutput(0, 1, &outputData, &status);

    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
        // מצב תקין! המקודד אגר את הפריים אבל עדיין לא שיחרר דאטה.
        return true; 
    }

    if (FAILED(hr)) return false;

    // שחרור אירועים אם קיימים (קריטי למניעת קריסות)
    if (outputData.pEvents) {
        outputData.pEvents->Release();
    }

    // חילוץ הדאטה הקיים
    return extractEncodedData(outSample.Get(), outputBitstream, isKeyFrame);
}
/**
 * Searches the system for an H.264 Encoder MFT.
 * Prioritizes Hardware Acceleration (NVENC, QuickSync, etc.) for performance.
 */
bool VideoEncoder::createEncoderMFT()
{
    MFT_REGISTER_TYPE_INFO outputType = { MFMediaType_Video, MFVideoFormat_H264 };

    // חיפוש מקודדים: חומרה תחילה, אם אין אז תוכנה (LOCALMFT)
    const UINT32 flags = MFT_ENUM_FLAG_HARDWARE |
        MFT_ENUM_FLAG_ASYNCMFT |
        MFT_ENUM_FLAG_LOCALMFT |
        MFT_ENUM_FLAG_SORTANDFILTER;

    IMFActivate** ppActivate = nullptr;
    UINT32 count = 0;

    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        flags,
        nullptr,
        &outputType,
        &ppActivate,
        &count
    );

    if (FAILED(hr) || count == 0)
    {
        std::cerr << "[Encoder Error] MFTEnumEx found 0 encoders. Make sure MFStartup(MF_VERSION) is called." << std::endl;
        return false;
    }

    // הפעלת האובייקט
    hr = ppActivate[0]->ActivateObject(IID_PPV_ARGS(&m_encoder));

    // ניקוי משאבי החיפוש
    for (UINT32 i = 0; i < count; i++) ppActivate[i]->Release();
    CoTaskMemFree(ppActivate);

    if (FAILED(hr)) return false;

    // --- קביעת ה-Stream IDs (קריטי להמשך) ---
    DWORD inCount = 0, outCount = 0;
    hr = m_encoder->GetStreamCount(&inCount, &outCount);
    if (FAILED(hr)) return false;

    // בדרך כלל יש רק אחד מכל סוג, אנחנו לוקחים את הראשון
    std::vector<DWORD> inIDs(inCount);
    std::vector<DWORD> outIDs(outCount);

    hr = m_encoder->GetStreamIDs(inCount, inIDs.data(), outCount, outIDs.data());
    if (SUCCEEDED(hr))
    {
        m_inputStreamId = inIDs[0];
        m_outputStreamId = outIDs[0];
    }
    else
    {
        // אם המקודד מחזיר E_NOTIMPL, זה אומר שה-IDs הם פשוט 0 ו-0
        m_inputStreamId = 0;
        m_outputStreamId = 0;
    }

    return true;
}

/**
 * Sets the desired input format (e.g., NV12) and frame resolution.
 * This must match the format provided by the CaptureEngine.
 */
bool VideoEncoder::configureInputType()
{
    HRESULT hr = S_OK;
    Microsoft::WRL::ComPtr<IMFMediaType> pInputType;

    // בדיקה: האם המקודד מציע פורמטים משלו?
    DWORD index = 0;
    while (SUCCEEDED(m_encoder->GetInputAvailableType(m_inputStreamId, index++, &pInputType)))
    {
        GUID subtype;
        pInputType->GetGUID(MF_MT_SUBTYPE, &subtype);

        if (subtype == MFVideoFormat_NV12) {
            // מצאנו שהמקודד תומך ב-NV12! עכשיו נלביש עליו את הפרמטרים שלנו
            hr = MFSetAttributeSize(pInputType.Get(), MF_MT_FRAME_SIZE, m_width, m_height);
            hr = MFSetAttributeRatio(pInputType.Get(), MF_MT_FRAME_RATE, m_fps, 1);
            hr = pInputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            hr = MFSetAttributeRatio(pInputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

            hr = m_encoder->SetInputType(m_inputStreamId, pInputType.Get(), 0);
            if (SUCCEEDED(hr)) return true;
        }
        pInputType.Reset();
    }

    // אם הגענו לכאן, המקודד לא הציע NV12 מרצונו, ננסה להכריח אותו בדרך הבטוחה ביותר:
    hr = MFCreateMediaType(&pInputType);
    pInputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    pInputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(pInputType.Get(), MF_MT_FRAME_SIZE, m_width, m_height);
    MFSetAttributeRatio(pInputType.Get(), MF_MT_FRAME_RATE, m_fps, 1);
    pInputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    // בלי Stride, בלי Bitrate, בלי כלום - רק המינימום ההכרחי
    hr = m_encoder->SetInputType(m_inputStreamId, pInputType.Get(), 0);

    return SUCCEEDED(hr);
}

/**
 * Sets the output format to H.264 and configures bitrate/compression parameters.
 */
bool VideoEncoder::configureOutputType()
{
    Microsoft::WRL::ComPtr<IMFMediaType> pOutputType;
    HRESULT hr = MFCreateMediaType(&pOutputType);
    if (FAILED(hr)) return false;

    // הגדרות בסיסיות: וידאו בפורמט H.264
    hr = pOutputType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    hr = pOutputType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);

    // הגדרת Bitrate (קריטי למקודדי חומרה)
    hr = pOutputType->SetUINT32(MF_MT_AVG_BITRATE, m_bitrate);

    // הגדרת רזולוציה וקצב פריימים
    hr = MFSetAttributeSize(pOutputType.Get(), MF_MT_FRAME_SIZE, m_width, m_height);
    hr = MFSetAttributeRatio(pOutputType.Get(), MF_MT_FRAME_RATE, m_fps, 1);
    hr = MFSetAttributeRatio(pOutputType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    hr = pOutputType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    // הגדרת Profile - כאן בדרך כלל נפתרת שגיאת 0xC00D6D77
    // Main Profile הוא האיזון המושלם בין תאימות לאיכות
    hr = pOutputType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);

    // שליחת ההגדרות למקודד
    hr = m_encoder->SetOutputType(m_outputStreamId, pOutputType.Get(), 0);
    if (FAILED(hr)) {
        std::cerr << "[Encoder] Failed to set Output Type (H264). HR: " << std::hex << hr << std::endl;
        return false;
    }

    return true;
}

/**
 * Helper: Extracts raw bytes from the MFT output sample and identifies keyframes.
 * Converts the IMFSample internal memory into a standard std::vector.
 */
bool VideoEncoder::extractEncodedData(IMFSample* sample,
    std::vector<uint8_t>& outputBitstream,
    bool& isKeyFrame)
{
    if (!sample)
    {
        return false;
    }

    // Check for clean-point (keyframe) flag.
    UINT32 cleanPoint = FALSE;
    if (SUCCEEDED(sample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint)))
    {
        isKeyFrame = (cleanPoint != FALSE);
    }
    else
    {
        isKeyFrame = false;
    }

    Microsoft::WRL::ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(hr) || !buffer)
    {
        return false;
    }

    BYTE* pData = nullptr;
    DWORD maxLen = 0;
    DWORD currLen = 0;

    hr = buffer->Lock(&pData, &maxLen, &currLen);
    if (FAILED(hr) || !pData)
    {
        return false;
    }

    outputBitstream.resize(currLen);
    if (currLen > 0)
    {
        std::memcpy(outputBitstream.data(), pData, currLen);
    }

    buffer->Unlock();
    buffer->SetCurrentLength(currLen);

    return true;
}