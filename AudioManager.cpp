#include "AudioManager.h"
#include <algorithm> // לשימוש ב-std::clamp

AudioManager::AudioManager() = default;

AudioManager::~AudioManager() {
    stop();
}

bool AudioManager::start(bool captureMic, bool captureSystem) {
    m_micActive = false;
    m_systemActive = false;

    // 1. הפעלת המיקרופון (WinMM)
    if (captureMic) {
        try {
            if (m_micCapturer.start()) {
                m_micActive = true;
            }
        }
        catch (...) {
            
        }
    }

    // 2. הפעלת סאונד המחשב (WASAPI)
    if (captureSystem) {
        try {
            if (m_systemCapturer.start()) {
                m_systemActive = true;
            }
        }
        catch (...) {
            // לוגיקת טיפול בשגיאות
        }
    }

    return (m_micActive || m_systemActive);
}

void AudioManager::stop() {
    m_micCapturer.stop();
    m_systemCapturer.stop();
    m_micActive = false;
    m_systemActive = false;
}

bool AudioManager::getAudioFrame(std::vector<uint8_t>& outBuffer, uint64_t& outTimestamp) {
    std::vector<uint8_t> micPcm, sysPcm;
    uint64_t micTs = 0, sysTs = 0;

    // ניסיון משיכה משני המקורות
    bool hasMic = m_micActive && m_micCapturer.getAudioFrame(micPcm, micTs, 10);
    bool hasSys = m_systemActive && m_systemCapturer.getAudioFrame(sysPcm, sysTs, 10);

    if (!hasMic && !hasSys) return false;

    // קביעת ה-Timestamp (לפי הראשון שהגיע או הממוצע)
    outTimestamp = hasMic ? micTs : sysTs;

    if (hasMic && hasSys) {
        // מקרה של ערבול (Mixing)
        mixAudio(micPcm, sysPcm);
        outBuffer = std::move(micPcm);
    }
    else if (hasMic) {
        outBuffer = std::move(micPcm);
    }
    else {
        outBuffer = std::move(sysPcm);
    }

    return true;
}

void AudioManager::mixAudio(std::vector<uint8_t>& base, const std::vector<uint8_t>& added) {
    // הנחה: שניהם 16-bit PCM Mono באותו קצב דגימה (44.1kHz)
    size_t samplesCount = std::min(base.size(), added.size()) / sizeof(int16_t);

    int16_t* baseSamples = reinterpret_cast<int16_t*>(base.data());
    const int16_t* addedSamples = reinterpret_cast<const int16_t*>(added.data());

    for (size_t i = 0; i < samplesCount; ++i) {
        // שימוש ב-int32 כדי למנוע Overflow בזמן החיבור
        int32_t mixed = static_cast<int32_t>(baseSamples[i] * m_micVolume) +
            static_cast<int32_t>(addedSamples[i] * m_systemVolume);

        // Clamping: חיתוך הערכים כדי שלא יחרגו מהטווח של 16-bit
        baseSamples[i] = static_cast<int16_t>(std::clamp(mixed, -32768, 32767));
    }
}