#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include "CommonTypes.h"

#pragma comment(lib, "Ole32.lib")

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// ── Audio target format ───────────────────────────────────────────────────────

inline constexpr DWORD  kLoopbackSampleRate = 44100;
inline constexpr WORD   kLoopbackBitsPerSample = 16;
inline constexpr WORD   kLoopbackChannels = 1;      // Mono
inline constexpr DWORD  kLoopbackBlockAlign = kLoopbackChannels * (kLoopbackBitsPerSample / 8); // 2
inline constexpr DWORD  kLoopbackBytesPerSec = kLoopbackSampleRate * kLoopbackBlockAlign;        // 88200
inline constexpr DWORD  kLoopbackBufferMs = 20;     // 20 ms per frame

// ── AudioFrame (matches AudioCapturer interface) ──────────────────────────────

// ── LoopbackCapturer ──────────────────────────────────────────────────────────

/**
 * LoopbackCapturer
 *
 * Captures system audio (everything playing through the default output device)
 * using WASAPI in Loopback mode and delivers it as 16-bit mono PCM frames.
 *
 * Interface mirrors AudioCapturer so StreamManager can use either class
 * without modification.
 *
 * Architecture
 * ────────────
 *  • WASAPI is opened on the default eRender (playback) endpoint with
 *    AUDCLNT_STREAMFLAGS_LOOPBACK.  The driver delivers data in whatever
 *    format the soundcard runs at — typically 32-bit float stereo.
 *
 *  • A dedicated capture thread polls IAudioCaptureClient::GetBuffer() in a
 *    tight loop and converts each packet:
 *       float32 stereo → float32 mono (average L+R) → int16 mono
 *    Resampling to 44100 Hz is performed when the device runs at a different
 *    rate (linear interpolation).
 *
 *  • Converted frames are pushed onto a thread-safe std::queue<AudioFrame>.
 *    getAudioFrame() blocks on a condition_variable until a frame arrives or
 *    the timeout expires — same behaviour as AudioCapturer::getAudioFrame().
 *
 * Usage
 * ─────
 *   LoopbackCapturer loopback;
 *   loopback.start();
 *
 *   std::vector<uint8_t> pcm;
 *   uint64_t ts;
 *   while (running)
 *       if (loopback.getAudioFrame(pcm, ts))
 *           assembler.addSubPacket(PacketType::Audio, pcm, ts);
 *
 *   loopback.stop();
 */
class LoopbackCapturer
{
public:
    LoopbackCapturer();
    ~LoopbackCapturer() noexcept;

    // Non-copyable, non-movable (owns COM interfaces and a thread)
    LoopbackCapturer(const LoopbackCapturer&) = delete;
    LoopbackCapturer& operator=(const LoopbackCapturer&) = delete;
    LoopbackCapturer(LoopbackCapturer&&) = delete;
    LoopbackCapturer& operator=(LoopbackCapturer&&) = delete;

    /**
     * Initialise WASAPI loopback on the default output device and start the
     * capture thread.
     *
     * @return true   on success.
     * @return false  if no default output device is available.
     * @throws std::runtime_error on WASAPI initialisation failure.
     */
    bool start();

    /**
     * Stop the capture thread and release all COM/WASAPI resources.
     * Safe to call even if start() was never called or already stopped.
     */
    void stop() noexcept;

    /**
     * Retrieve the next captured audio frame.
     *
     * Blocks for up to timeoutMs milliseconds.
     *
     * @param outBuffer     Filled with 16-bit mono PCM bytes on success.
     * @param outTimestamp  QPC millisecond timestamp of the captured chunk.
     * @param timeoutMs     Maximum wait (default 100 ms).
     *
     * @return true  if a frame was retrieved.
     * @return false on timeout or if the capturer has been stopped.
     */
    bool getAudioFrame(std::vector<uint8_t>& outBuffer,
        uint64_t& outTimestamp,
        DWORD                 timeoutMs = 100);

    [[nodiscard]] bool isRunning() const noexcept { return m_running.load(); }

private:
    // ── Capture thread ────────────────────────────────────────────────────────

    void captureLoop() noexcept;

    // ── Format conversion helpers ─────────────────────────────────────────────

    /**
     * Convert a WASAPI capture buffer to our target format and push the result
     * onto m_frameQueue.
     *
     * @param rawBytes     Pointer to the WASAPI capture buffer.
     * @param numFrames    Number of audio frames in the buffer.
     * @param srcFormat    The WAVEFORMATEX describing the WASAPI mix format.
     * @param timestamp    QPC milliseconds at the start of this buffer.
     */
    void convertAndEnqueue(const BYTE* rawBytes,
        UINT32          numFrames,
        const WAVEFORMATEX* srcFormat,
        uint64_t        timestamp);

    /**
     * Resample a float32 mono buffer from srcRate to kLoopbackSampleRate
     * using linear interpolation.
     *
     * @param input    Input samples.
     * @param srcRate  Source sample rate (Hz).
     * @return Resampled float32 samples at kLoopbackSampleRate.
     */
    static std::vector<float> resampleMono(const std::vector<float>& input,
        DWORD                     srcRate);

    /**
     * Convert float32 samples ([-1.0, 1.0]) to int16 PCM bytes.
     * Clamps values outside the range to avoid overflow.
     */
    static std::vector<uint8_t> floatToInt16LE(const std::vector<float>& samples);

    // ── Timestamp helper ──────────────────────────────────────────────────────

    static uint64_t nowMs() noexcept;

    // ── COM error helper ──────────────────────────────────────────────────────

    static std::string hrString(HRESULT hr);
    static void        checkHR(HRESULT hr, const char* context);

    // ── WASAPI interfaces (released in stop()) ────────────────────────────────
    IMMDeviceEnumerator* m_enumerator = nullptr;
    IMMDevice* m_device = nullptr;
    IAudioClient* m_audioClient = nullptr;
    IAudioCaptureClient* m_captureClient = nullptr;

    // ── Device mix format (set during start()) ────────────────────────────────
    WAVEFORMATEX* m_mixFormat = nullptr;  ///< Freed via CoTaskMemFree

    // ── Capture thread ────────────────────────────────────────────────────────
    std::thread           m_thread;
    std::atomic<bool>     m_running{ false };

    // ── Producer-consumer queue ───────────────────────────────────────────────
    std::queue<AudioFrame>  m_frameQueue;
    std::mutex              m_queueMutex;
    std::condition_variable m_frameReady;

    // ── QPC frequency (cached once) ───────────────────────────────────────────
    uint64_t m_qpcFrequency = 0;
};
