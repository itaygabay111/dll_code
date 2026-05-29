#include "LoopbackCapturer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

// ── COM helper macros ─────────────────────────────────────────────────────────

// Convenience: release a COM pointer and null it.
template<typename T>
static void safeRelease(T*& ptr) noexcept
{
    if (ptr) { ptr->Release(); ptr = nullptr; }
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

LoopbackCapturer::LoopbackCapturer()
{
    LARGE_INTEGER freq;
    ::QueryPerformanceFrequency(&freq);
    m_qpcFrequency = static_cast<uint64_t>(freq.QuadPart);
}

LoopbackCapturer::~LoopbackCapturer() noexcept
{
    stop();
}

// ── Static helpers ────────────────────────────────────────────────────────────

uint64_t LoopbackCapturer::nowMs() noexcept
{
    LARGE_INTEGER freq{}, counter{};
    ::QueryPerformanceFrequency(&freq);
    ::QueryPerformanceCounter(&counter);
    return static_cast<uint64_t>((counter.QuadPart * 1000ULL) /
        static_cast<uint64_t>(freq.QuadPart));
}

std::string LoopbackCapturer::hrString(HRESULT hr)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "HRESULT 0x%08X", static_cast<unsigned>(hr));
    return std::string(buf);
}

void LoopbackCapturer::checkHR(HRESULT hr, const char* context)
{
    if (FAILED(hr))
        throw std::runtime_error(std::string(context) + " failed: " + hrString(hr));
}

// ── Lifecycle ─────────────────────────────────────────────────────────────────

bool LoopbackCapturer::start()
{
    if (m_running.load()) return true;  // Idempotent

    // ── 1. Initialise COM (MTA — matches the capture thread's apartment) ──────
    //
    //  CoInitializeEx must be called on every thread that uses COM.
    //  We call it here on the calling thread and again inside captureLoop()
    //  for the worker thread.  COINIT_MULTITHREADED is required for WASAPI
    //  loopback — STA causes GetBuffer to deadlock on some drivers.
    //
    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
        throw std::runtime_error("LoopbackCapturer::start: CoInitializeEx failed: " +
            hrString(hr));

    // ── 2. Create device enumerator ───────────────────────────────────────────
    hr = ::CoCreateInstance(
        __uuidof(MMDeviceEnumerator), nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(&m_enumerator));
    checkHR(hr, "LoopbackCapturer::start: CoCreateInstance(MMDeviceEnumerator)");

    // ── 3. Get the default render (output/playback) endpoint ─────────────────
    //
    //  eRender + eConsole = the default audio playback device.
    //  We open a loopback on it, not a microphone.
    //
    hr = m_enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &m_device);
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
    {
        // No default output device — machine may have no sound card.
        ::CoUninitialize();
        return false;
    }
    checkHR(hr, "LoopbackCapturer::start: GetDefaultAudioEndpoint");

    // ── 4. Activate IAudioClient ──────────────────────────────────────────────
    hr = m_device->Activate(
        __uuidof(IAudioClient), CLSCTX_ALL, nullptr,
        reinterpret_cast<void**>(&m_audioClient));
    checkHR(hr, "LoopbackCapturer::start: IMMDevice::Activate(IAudioClient)");

    // ── 5. Query the device mix format ────────────────────────────────────────
    //
    //  WASAPI loopback MUST be initialised with the device's own mix format.
    //  We cannot request an arbitrary format here — conversion happens in
    //  software after GetBuffer().
    //
    hr = m_audioClient->GetMixFormat(&m_mixFormat);
    checkHR(hr, "LoopbackCapturer::start: IAudioClient::GetMixFormat");

    // ── 6. Initialise the audio client in loopback mode ───────────────────────
    //
    //  AUDCLNT_STREAMFLAGS_LOOPBACK — tap the render stream (system audio).
    //  Buffer duration: 200 ms (hnsBufferDuration is in 100-ns units).
    //  Periodicity: 0 — event-driven / polling both work; we poll here.
    //
    const REFERENCE_TIME bufferDuration = 2000000;  // 200 ms in 100-ns units

    hr = m_audioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        bufferDuration,
        0,
        m_mixFormat,
        nullptr);
    checkHR(hr, "LoopbackCapturer::start: IAudioClient::Initialize");

    // ── 7. Get the capture client ─────────────────────────────────────────────
    hr = m_audioClient->GetService(
        __uuidof(IAudioCaptureClient),
        reinterpret_cast<void**>(&m_captureClient));
    checkHR(hr, "LoopbackCapturer::start: IAudioClient::GetService(IAudioCaptureClient)");

    // ── 8. Start the audio stream ─────────────────────────────────────────────
    hr = m_audioClient->Start();
    checkHR(hr, "LoopbackCapturer::start: IAudioClient::Start");

    // ── 9. Spawn the capture thread ───────────────────────────────────────────
    m_running.store(true);
    m_thread = std::thread(&LoopbackCapturer::captureLoop, this);

    return true;
}

void LoopbackCapturer::stop() noexcept
{
    if (!m_running.exchange(false))
        return;  // Already stopped

    // Wake any thread blocked in getAudioFrame().
    m_frameReady.notify_all();

    if (m_thread.joinable())
        m_thread.join();

    // ── Release WASAPI resources ──────────────────────────────────────────────
    if (m_audioClient)
        m_audioClient->Stop();

    safeRelease(m_captureClient);
    safeRelease(m_audioClient);
    safeRelease(m_device);
    safeRelease(m_enumerator);

    if (m_mixFormat)
    {
        ::CoTaskMemFree(m_mixFormat);
        m_mixFormat = nullptr;
    }

    ::CoUninitialize();
}

// ── Consumer API ──────────────────────────────────────────────────────────────

bool LoopbackCapturer::getAudioFrame(std::vector<uint8_t>& outBuffer,
    uint64_t& outTimestamp,
    DWORD                 timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_queueMutex);

    const bool signalled = m_frameReady.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] { return !m_frameQueue.empty() || !m_running.load(); });

    if (!signalled || m_frameQueue.empty())
        return false;

    AudioFrame frame = std::move(m_frameQueue.front());
    m_frameQueue.pop();
    lock.unlock();

    outBuffer = std::move(frame.pcm);
    outTimestamp = frame.timestamp;
    return true;
}

// ── Capture thread ────────────────────────────────────────────────────────────

void LoopbackCapturer::captureLoop() noexcept
{
    // COM must be initialised on every thread that uses WASAPI.
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    while (m_running.load())
    {
        // ── Poll for available packets ────────────────────────────────────────
        UINT32  packetFrames = 0;
        HRESULT hr = m_captureClient->GetNextPacketSize(&packetFrames);
        if (FAILED(hr)) break;

        if (packetFrames == 0)
        {
            // No data yet — sleep for half the target buffer period to avoid
            // busy-spinning while still keeping latency low.
            std::this_thread::sleep_for(
                std::chrono::milliseconds(kLoopbackBufferMs / 2));
            continue;
        }

        // ── Drain all available packets in a single pass ──────────────────────
        while (packetFrames > 0 && m_running.load())
        {
            BYTE* pData = nullptr;
            UINT32 numFrames = 0;
            DWORD  flags = 0;
            UINT64 qpcPos = 0;   // driver QPC position (100-ns units)

            hr = m_captureClient->GetBuffer(
                &pData, &numFrames, &flags,
                nullptr,   // device position — not needed
                &qpcPos);
            if (FAILED(hr)) break;

            // Convert driver QPC (100-ns) → milliseconds.
            // Fall back to our own QPC reading if the driver didn't fill qpcPos.
            const uint64_t ts = (qpcPos != 0)
                ? static_cast<uint64_t>(qpcPos / 10000ULL)
                : nowMs();

            // AUDCLNT_BUFFERFLAGS_SILENT: driver asks us to treat as silence.
            // We still call convertAndEnqueue with a zeroed buffer so the
            // accumulator advances correctly and frame timestamps stay aligned.
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
            {
                // Build a zeroed buffer of the correct byte size.
                const std::size_t silenceBytes =
                    static_cast<std::size_t>(numFrames) *
                    m_mixFormat->nBlockAlign;
                const std::vector<uint8_t> silence(silenceBytes, 0);
                convertAndEnqueue(silence.data(), numFrames, m_mixFormat, ts);
            }
            else
            {
                convertAndEnqueue(pData, numFrames, m_mixFormat, ts);
            }

            m_captureClient->ReleaseBuffer(numFrames);

            hr = m_captureClient->GetNextPacketSize(&packetFrames);
            if (FAILED(hr)) break;
        }
    }

    ::CoUninitialize();
}

// ── Format conversion ─────────────────────────────────────────────────────────

void LoopbackCapturer::convertAndEnqueue(const BYTE* rawBytes,
    UINT32              numFrames,
    const WAVEFORMATEX* srcFmt,
    uint64_t            timestamp)
{
    if (numFrames == 0 || !rawBytes || !srcFmt) return;

    const WORD  srcChannels = srcFmt->nChannels;
    const DWORD srcSampleRate = srcFmt->nSamplesPerSec;
    const WORD  srcBits = srcFmt->wBitsPerSample;

    // ── Step 1: decode source samples to float32 mono ─────────────────────────

    std::vector<float> monoFloat;
    monoFloat.reserve(numFrames);

    // Determine if the source is IEEE float or PCM integer.
    // WAVEFORMATEXTENSIBLE extends WAVEFORMATEX — check the format tag.
    bool isFloat = (srcFmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);

    if (srcFmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(srcFmt);
        isFloat = (ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }

    if (isFloat && srcBits == 32)
    {
        // Common case: 32-bit float stereo (or multi-channel).
        const float* samples = reinterpret_cast<const float*>(rawBytes);

        for (UINT32 i = 0; i < numFrames; ++i)
        {
            float sum = 0.0f;
            for (WORD ch = 0; ch < srcChannels; ++ch)
                sum += samples[i * srcChannels + ch];
            monoFloat.push_back(sum / static_cast<float>(srcChannels));
        }
    }
    else if (!isFloat && srcBits == 16)
    {
        // 16-bit integer PCM — less common for loopback but handle it.
        const int16_t* samples = reinterpret_cast<const int16_t*>(rawBytes);
        constexpr float kScale = 1.0f / 32768.0f;

        for (UINT32 i = 0; i < numFrames; ++i)
        {
            float sum = 0.0f;
            for (WORD ch = 0; ch < srcChannels; ++ch)
                sum += static_cast<float>(samples[i * srcChannels + ch]) * kScale;
            monoFloat.push_back(sum / static_cast<float>(srcChannels));
        }
    }
    else if (!isFloat && srcBits == 24)
    {
        // 24-bit packed integer — uncommon but some DACs run at 24-bit.
        const uint8_t* raw = rawBytes;
        constexpr float kScale = 1.0f / 8388608.0f;  // 2^23

        for (UINT32 i = 0; i < numFrames; ++i)
        {
            float sum = 0.0f;
            for (WORD ch = 0; ch < srcChannels; ++ch)
            {
                const std::size_t byteIdx = (i * srcChannels + ch) * 3;
                // Little-endian 24-bit → sign-extend to int32
                int32_t val = static_cast<int32_t>(raw[byteIdx])
                    | (static_cast<int32_t>(raw[byteIdx + 1]) << 8)
                    | (static_cast<int32_t>(raw[byteIdx + 2]) << 16);
                if (val & 0x800000) val |= 0xFF000000;  // sign extension
                sum += static_cast<float>(val) * kScale;
            }
            monoFloat.push_back(sum / static_cast<float>(srcChannels));
        }
    }
    else
    {
        // Unsupported format — push silence rather than garbage.
        monoFloat.assign(numFrames, 0.0f);
    }

    // ── Step 2: resample to kLoopbackSampleRate if necessary ──────────────────
    std::vector<float> resampled;
    if (srcSampleRate != kLoopbackSampleRate)
        resampled = resampleMono(monoFloat, srcSampleRate);
    else
        resampled = std::move(monoFloat);

    // ── Step 3: accumulate into 20-ms chunks and enqueue ──────────────────────
    //
    //  kTargetFrameSamples = 44100 * 20 / 1000 = 882 samples per frame.
    //  We accumulate until we have at least one full frame, then flush.
    //
    constexpr UINT32 kTargetFrameSamples =
        kLoopbackSampleRate * kLoopbackBufferMs / 1000;

    // Thread-local accumulator (static inside the conversion function so it
    // survives across calls without being a class member).
    static thread_local std::vector<float> s_accumulator;
    static thread_local uint64_t           s_firstTs = 0;

    if (s_accumulator.empty())
        s_firstTs = timestamp;   // Record timestamp of the first sample in this chunk

    s_accumulator.insert(s_accumulator.end(), resampled.begin(), resampled.end());

    while (s_accumulator.size() >= kTargetFrameSamples)
    {
        // Take exactly kTargetFrameSamples from the front.
        const std::vector<float> chunk(
            s_accumulator.begin(),
            s_accumulator.begin() + kTargetFrameSamples);

        s_accumulator.erase(
            s_accumulator.begin(),
            s_accumulator.begin() + kTargetFrameSamples);

        AudioFrame frame;
        frame.timestamp = s_firstTs;
        frame.pcm = floatToInt16LE(chunk);

        // Update s_firstTs for the next chunk based on chunk duration.
        s_firstTs += kLoopbackBufferMs;

        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_frameQueue.push(std::move(frame));
        }
        m_frameReady.notify_one();
    }
}

// ── Resampling ────────────────────────────────────────────────────────────────

/*static*/
std::vector<float> LoopbackCapturer::resampleMono(const std::vector<float>& input,
    DWORD                     srcRate)
{
    if (input.empty() || srcRate == 0) return {};

    const double ratio = static_cast<double>(kLoopbackSampleRate) /
        static_cast<double>(srcRate);

    const std::size_t outputSize =
        static_cast<std::size_t>(std::ceil(input.size() * ratio));

    std::vector<float> output;
    output.reserve(outputSize);

    for (std::size_t i = 0; i < outputSize; ++i)
    {
        const double srcIdx = static_cast<double>(i) / ratio;
        const std::size_t lo = static_cast<std::size_t>(srcIdx);
        const std::size_t hi = lo + 1;

        if (hi >= input.size())
        {
            // Clamp to last sample.
            output.push_back(input.back());
        }
        else
        {
            // Linear interpolation between adjacent samples.
            const float frac = static_cast<float>(srcIdx - static_cast<double>(lo));
            output.push_back(input[lo] * (1.0f - frac) + input[hi] * frac);
        }
    }

    return output;
}

// ── Float → Int16 PCM ─────────────────────────────────────────────────────────

/*static*/
std::vector<uint8_t> LoopbackCapturer::floatToInt16LE(const std::vector<float>& samples)
{
    std::vector<uint8_t> out;
    out.reserve(samples.size() * 2);

    for (float s : samples)
    {
        // Clamp to [-1.0, 1.0] before scaling.
        s = std::fmax(-1.0f, std::fmin(1.0f, s));

        const int16_t pcm = static_cast<int16_t>(s * 32767.0f);

        // Little-endian byte order.
        out.push_back(static_cast<uint8_t>(pcm & 0xFF));
        out.push_back(static_cast<uint8_t>((pcm >> 8) & 0xFF));
    }

    return out;
}