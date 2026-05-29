#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>

#pragma comment(lib, "winmm.lib")

#include <atomic>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <stdexcept>
#include <string>
#include <vector>
#include "CommonTypes.h"



inline constexpr DWORD  kSampleRate = 44100;  ///< Hz
inline constexpr WORD   kBitsPerSample = 16;     ///< PCM depth
inline constexpr WORD   kChannels = 1;      ///< Mono
inline constexpr WORD   kBlockAlign = kChannels * (kBitsPerSample / 8); // 2
inline constexpr DWORD  kAvgBytesPerSec = kSampleRate * kBlockAlign;      // 88200

/// Capture chunk duration in milliseconds per buffer.
/// 20 ms ? 882 samples ª 2 bytes = 1764 bytes per chunk — low latency, low
/// overhead.  Increase to 40–60 ms if you see xruns under CPU load.
inline constexpr DWORD  kBufferMs = 20;
inline constexpr DWORD  kBufferBytes = kAvgBytesPerSec * kBufferMs / 1000; // 1764

/// Number of double-buffer slots.  Two is the minimum for gapless capture;
/// the callback re-queues a buffer while the other fills.
inline constexpr std::size_t kNumBuffers = 2;


/**
 * A single captured PCM chunk with its AV-sync timestamp.
 *
 * `timestamp` is taken by the waveIn callback (on a system audio thread) at
 * the exact moment Windows signals that the buffer is full — the closest
 * possible point to the real capture time.
 */

// ?? AudioCapturer ?????????????????????????????????????????????????????????????

/**
 * AudioCapturer
 *
 * Captures system/microphone audio using WinMM waveIn with double buffering.
 *
 * Architecture
 * ????????????
 *  • Two WAVEHDR buffers alternate: while Windows fills one, the callback
 *    harvests the completed one and re-queues it.  This is the classic
 *    double-buffer pattern — zero gaps, minimal latency.
 *
 *  • The waveIn callback (CALLBACK_FUNCTION) runs on a dedicated Windows
 *    audio thread.  It timestamps the frame with QueryPerformanceCounter,
 *    copies the PCM into an AudioFrame, pushes it onto a thread-safe queue,
 *    and immediately re-queues the WAVEHDR — all in < 5 µs.
 *
 *  • getAudioFrame() is called from the main/streaming thread.  It blocks
 *    (with a timeout) on the condition variable until a frame is ready.
 *
 * Usage
 * ?????
 *   AudioCapturer audio;
 *   audio.start();
 *
 *   std::vector<uint8_t> pcm;
 *   uint64_t ts;
 *   while (running) {
 *       if (audio.getAudioFrame(pcm, ts))
 *           assembler.addSubPacket(PacketType::Audio, pcm);
 *   }
 *   audio.stop();
 */
class AudioCapturer
{
public:
    AudioCapturer();
    ~AudioCapturer() noexcept;

    // Non-copyable, non-movable (owns HWAVEIN handle and raw buffers)
    AudioCapturer(const AudioCapturer&) = delete;
    AudioCapturer& operator=(const AudioCapturer&) = delete;
    AudioCapturer(AudioCapturer&&) = delete;
    AudioCapturer& operator=(AudioCapturer&&) = delete;

    /**
     * Open the default audio input device and start recording.
     *
     * @return true   on success.
     * @return false  if no audio input device is available.
     * @throws std::runtime_error on a WinMM API failure.
     */
    bool start();

    /**
     * Stop recording and release all WinMM resources.
     * Safe to call even if start() was never called or already stopped.
     */
    void stop() noexcept;

    /**
     * Retrieve the next captured audio frame.
     *
     * Blocks for up to `timeoutMs` milliseconds waiting for a frame.
     *
     * @param outBuffer     Filled with raw PCM bytes on success.
     * @param outTimestamp  QPC-derived capture timestamp in milliseconds.
     * @param timeoutMs     Maximum wait time (default 100 ms).
     *
     * @return true   if a frame was retrieved.
     * @return false  on timeout or if the capturer has been stopped.
     */
    bool getAudioFrame(std::vector<uint8_t>& outBuffer,
        uint64_t& outTimestamp,
        DWORD                 timeoutMs = 100);

    /// Returns true if start() has been called and stop() has not.
    [[nodiscard]] bool isRunning() const noexcept;

private:
    // ?? WinMM callback ????????????????????????????????????????????????????????

    /**
     * Static waveIn callback — called by Windows on a dedicated audio thread.
     * Routes WIM_DATA messages to the instance via the dwInstance pointer.
     */
    static void CALLBACK waveInProc(HWAVEIN  hWave,
        UINT     msg,
        DWORD_PTR dwInstance,
        DWORD_PTR dwParam1,
        DWORD_PTR dwParam2);

    /// Instance-level handler for WIM_DATA (buffer full) notifications.
    void onBufferFilled(WAVEHDR* hdr) noexcept;

    // ?? Helpers ???????????????????????????????????????????????????????????????

    /// Prepare and queue a WAVEHDR slot into the waveIn device.
    void prepareAndQueueBuffer(std::size_t index);

    /// Unprepare all headers and free raw PCM storage.
    void releaseBuffers() noexcept;

    /// Return current time as milliseconds using QueryPerformanceCounter.
    static uint64_t nowMs() noexcept;

    /// Build a human-readable MMSYSERR string.
    static std::string mmErrorString(MMRESULT result);

    // ?? WinMM state ???????????????????????????????????????????????????????????
    HWAVEIN  m_hWaveIn = nullptr;

    /// Raw PCM storage for each double-buffer slot (heap-allocated for waveIn).
    std::array<std::vector<uint8_t>, kNumBuffers> m_rawBuffers;

    /// WinMM buffer descriptors — one per slot.
    std::array<WAVEHDR, kNumBuffers> m_headers{};

    // ?? Thread-safe frame queue ???????????????????????????????????????????????
    std::queue<AudioFrame>  m_frameQueue;
    std::mutex              m_queueMutex;
    std::condition_variable m_frameReady;

    // ?? Lifecycle flag ????????????????????????????????????????????????????????
    std::atomic<bool> m_running{ false };

    // ?? QPC frequency cache ???????????????????????????????????????????????????
    LARGE_INTEGER m_qpcFrequency{};
};