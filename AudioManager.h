#pragma once

#include <vector>
#include <memory>
#include <cstdint>
#include "AudioCapturer.h"
#include "LoopbackCapturer.h"

class AudioManager {
public:
    AudioManager();
    ~AudioManager();

    // שליטה במקורות הסאונד
    bool start(bool captureMic, bool captureSystem);
    void stop();

    /**
     * פונקציה מאוחדת למשיכת פריים סאונד.
     * אם שני המקורות פעילים, היא תבצע Mixing ל-PCM.
     */
    bool getAudioFrame(std::vector<uint8_t>& outBuffer, uint64_t& outTimestamp);

    // שליטה בווליום של כל מקור (0.0 עד 1.0)
    void setMicVolume(float volume) { m_micVolume = volume; }
    void setSystemVolume(float volume) { m_systemVolume = volume; }

private:
    /**
     * פונקציית עזר לערבול שני באפרים של 16-bit PCM.
     */
    void mixAudio(std::vector<uint8_t>& base, const std::vector<uint8_t>& added);

    AudioCapturer m_micCapturer;
    LoopbackCapturer m_systemCapturer;

    bool m_micActive = false;
    bool m_systemActive = false;

    float m_micVolume = 1.0f;
    float m_systemVolume = 1.0f;
};