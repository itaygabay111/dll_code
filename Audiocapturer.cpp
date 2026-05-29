#include "AudioCapturer.h"

#include <stdexcept>
#include <string>

// ?? Private static helpers ????????????????????????????????????????????????????

std::string AudioCapturer::mmErrorString(MMRESULT result)
{
    char buf[256] = {};
    ::waveInGetErrorTextA(result, buf, static_cast<UINT>(sizeof(buf)));
    return std::string(buf) + " (MMRESULT " + std::to_string(result) + ")";
}

uint64_t AudioCapturer::nowMs() noexcept
{
    LARGE_INTEGER counter{};
    ::QueryPerformanceCounter(&counter);

    // Frequency is cached once in the constructor — division is the only cost.
    // We store frequency per-instance, but this static path is fine because
    // QPC frequency is system-global and constant after boot.
    LARGE_INTEGER freq{};
    ::QueryPerformanceFrequency(&freq);

    return static_cast<uint64_t>(
        (counter.QuadPart * 1000LL) / freq.QuadPart);
}

// ?? Constructor / Destructor ??????????????????????????????????????????????????

AudioCapturer::AudioCapturer()
{
    ::QueryPerformanceFrequency(&m_qpcFrequency);
}

AudioCapturer::~AudioCapturer() noexcept
{
    stop();
}

// ?? Lifecycle ?????????????????????????????????????????????????????????????????

bool AudioCapturer::start()
{
    if (m_running.load())
        return true;  // Already running — idempotent.

    // Check that at least one input device exists.
    if (::waveInGetNumDevs() == 0)
        return false;

    // ?? 1. Describe the desired PCM format ???????????????????????????????????
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = kChannels;
    fmt.nSamplesPerSec = kSampleRate;
    fmt.wBitsPerSample = kBitsPerSample;
    fmt.nBlockAlign = kBlockAlign;
    fmt.nAvgBytesPerSec = kAvgBytesPerSec;
    fmt.cbSize = 0;

    // ?? 2. Open the default input device ????????????????????????????????????
    //
    //  CALLBACK_FUNCTION routes WIM_DATA notifications to our static
    //  waveInProc without needing a window or a dedicated thread.
    //  dwInstance carries the 'this' pointer so the static function can
    //  forward calls to the correct instance.
    //
    const MMRESULT openResult = ::waveInOpen(
        &m_hWaveIn,
        WAVE_MAPPER,                              // default input device
        &fmt,
        reinterpret_cast<DWORD_PTR>(&AudioCapturer::waveInProc),
        reinterpret_cast<DWORD_PTR>(this),        // passed back as dwInstance
        CALLBACK_FUNCTION);

    if (openResult != MMSYSERR_NOERROR)
        throw std::runtime_error(
            "AudioCapturer::start: waveInOpen failed — " +
            mmErrorString(openResult));

    // ?? 3. Prepare and queue both double-buffer slots ????????????????????????
    m_running.store(true);

    try
    {
        for (std::size_t i = 0; i < kNumBuffers; ++i)
            prepareAndQueueBuffer(i);
    }
    catch (...)
    {
        m_running.store(false);
        ::waveInClose(m_hWaveIn);
        m_hWaveIn = nullptr;
        throw;
    }

    // ?? 4. Start the hardware capture clock ??????????????????????????????????
    const MMRESULT startResult = ::waveInStart(m_hWaveIn);
    if (startResult != MMSYSERR_NOERROR)
    {
        m_running.store(false);
        releaseBuffers();
        ::waveInClose(m_hWaveIn);
        m_hWaveIn = nullptr;
        throw std::runtime_error(
            "AudioCapturer::start: waveInStart failed — " +
            mmErrorString(startResult));
    }

    return true;
}

void AudioCapturer::stop() noexcept
{
    if (!m_running.exchange(false))
        return;  // Already stopped — nothing to do.

    if (m_hWaveIn)
    {
        // Stop hardware DMA — no more WIM_DATA callbacks after this returns.
        ::waveInStop(m_hWaveIn);

        // Reset flushes any partially-filled buffer back to us so we can
        // unprepare it safely.
        ::waveInReset(m_hWaveIn);

        releaseBuffers();

        ::waveInClose(m_hWaveIn);
        m_hWaveIn = nullptr;
    }

    // Wake any thread blocked in getAudioFrame() so it can observe m_running.
    m_frameReady.notify_all();
}

bool AudioCapturer::isRunning() const noexcept
{
    return m_running.load();
}

// ?? Double-buffer management ??????????????????????????????????????????????????

void AudioCapturer::prepareAndQueueBuffer(std::size_t index)
{
    // Allocate raw storage for this slot.
    m_rawBuffers[index].assign(kBufferBytes, 0);

    WAVEHDR& hdr = m_headers[index];
    hdr = {};                                                    // zero-init
    hdr.lpData = reinterpret_cast<LPSTR>(
        m_rawBuffers[index].data());
    hdr.dwBufferLength = kBufferBytes;
    hdr.dwUser = static_cast<DWORD_PTR>(index);         // slot index

    // waveInPrepareHeader locks the buffer pages in physical memory so the
    // audio DMA engine can write to them without page faults.
    MMRESULT res = ::waveInPrepareHeader(m_hWaveIn, &hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR)
        throw std::runtime_error(
            "AudioCapturer: waveInPrepareHeader[" + std::to_string(index) +
            "] failed — " + mmErrorString(res));

    // Hand the buffer to Windows — it will fill it and send WIM_DATA.
    res = ::waveInAddBuffer(m_hWaveIn, &hdr, sizeof(WAVEHDR));
    if (res != MMSYSERR_NOERROR)
        throw std::runtime_error(
            "AudioCapturer: waveInAddBuffer[" + std::to_string(index) +
            "] failed — " + mmErrorString(res));
}

void AudioCapturer::releaseBuffers() noexcept
{
    for (std::size_t i = 0; i < kNumBuffers; ++i)
    {
        WAVEHDR& hdr = m_headers[i];
        if (hdr.dwFlags & WHDR_PREPARED)
        {
            // Must unprepare before freeing — unlocks the DMA-pinned pages.
            ::waveInUnprepareHeader(m_hWaveIn, &hdr, sizeof(WAVEHDR));
        }
        m_rawBuffers[i].clear();
        hdr = {};
    }
}

// ?? WinMM callback ????????????????????????????????????????????????????????????

/*static*/
void CALLBACK AudioCapturer::waveInProc(HWAVEIN   /*hWave*/,
    UINT      msg,
    DWORD_PTR dwInstance,
    DWORD_PTR dwParam1,
    DWORD_PTR /*dwParam2*/)
{
    // Only WIM_DATA means a buffer has been filled.
    // WIM_OPEN and WIM_CLOSE are informational and need no action here.
    if (msg != WIM_DATA)
        return;

    auto* self = reinterpret_cast<AudioCapturer*>(dwInstance);
    auto* hdr = reinterpret_cast<WAVEHDR*>(dwParam1);

    self->onBufferFilled(hdr);
}

void AudioCapturer::onBufferFilled(WAVEHDR* hdr) noexcept
{
    // ?? 1. Timestamp first — as close to capture time as possible ????????????
    //
    //  QueryPerformanceCounter is async-signal-safe on Windows and executes
    //  in ~10–30 ns.  Taking it here (inside the audio callback) rather than
    //  in getAudioFrame() minimises the jitter between actual capture and
    //  recorded timestamp — essential for A/V sync.
    //
    const uint64_t ts = nowMs();

    // ?? 2. Copy PCM data into a frame and push to the consumer queue ?????????
    if (m_running.load() && hdr->dwBytesRecorded > 0)
    {
        AudioFrame frame;
        frame.timestamp = ts;
        frame.pcm.assign(
            reinterpret_cast<const uint8_t*>(hdr->lpData),
            reinterpret_cast<const uint8_t*>(hdr->lpData) + hdr->dwBytesRecorded);

        {
            std::lock_guard<std::mutex> lock(m_queueMutex);
            m_frameQueue.push(std::move(frame));
        }
        m_frameReady.notify_one();
    }

    // ?? 3. Re-queue this buffer immediately ??????????????????????????????????
    //
    //  This is the core of the double-buffer strategy: the moment Windows
    //  hands a filled buffer back to us, we immediately return it so the
    //  hardware can keep writing into it.  The other buffer is still being
    //  filled in parallel — gapless capture.
    //
    if (m_running.load())
    {
        hdr->dwFlags &= ~WHDR_DONE;   // clear the "done" flag before re-use
        hdr->dwBytesRecorded = 0;
        ::waveInAddBuffer(m_hWaveIn, hdr, sizeof(WAVEHDR));
    }
}


bool AudioCapturer::getAudioFrame(std::vector<uint8_t>& outBuffer,
    uint64_t& outTimestamp,
    DWORD                 timeoutMs)
{
    std::unique_lock<std::mutex> lock(m_queueMutex);

    // Block until a frame is available, the timeout expires, or stop() is called.
    const bool signalled = m_frameReady.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] { return !m_frameQueue.empty() || !m_running.load(); });

    if (!signalled || m_frameQueue.empty())
        return false;   // Timeout or stopped with no pending frames.

    AudioFrame frame = std::move(m_frameQueue.front());
    m_frameQueue.pop();
    lock.unlock();

    outBuffer = std::move(frame.pcm);
    outTimestamp = frame.timestamp;
    return true;
}