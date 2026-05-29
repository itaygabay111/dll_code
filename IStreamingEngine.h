#pragma once

// הגדרת המקרו לייצוא/ייבוא
#ifdef STREAMING_DLL_EXPORTS
#define STREAMING_API __declspec(dllexport)
#else
#define STREAMING_API __declspec(dllimport)
#endif

#include <cstdint>
#include <vector>

// מבנה נתונים לפריים (וידאו או אודיו)
struct FrameData {
    uint8_t* buffer;
    size_t size;
    uint32_t timestamp;
    int width;  // רלוונטי לוידאו
    int height; // רלוונטי לוידאו
};

// הגדרת סוגי ה-Callbacks שה-Main יצטרך לממש
typedef void (*OnVideoFrameCallback)(FrameData frame);
typedef void (*OnAudioFrameCallback)(FrameData frame);

// הממשק האבסטרקטי
class IStreamingEngine {
public:
    // ניהול חיי המנוע
    virtual bool Start(int port) = 0;
    virtual void Stop() = 0;

    // הגדרת ה-Callbacks - הדרך של ה-DLL להוציא דאטה החוצה
    virtual void SetVideoCallback(OnVideoFrameCallback callback) = 0;
    virtual void SetAudioCallback(OnAudioFrameCallback callback) = 0;

    // שליחת פקודות (למשל מה-Main ל-Host דרך ה-DLL)
    virtual void SendInput(const std::vector<uint8_t>& inputPacket) = 0;

    // חוק הזהב: שחרור זיכרון שהוקצה בתוך ה-DLL
    virtual void ReleaseFrame(uint8_t* buffer) = 0;

    virtual ~IStreamingEngine() {}
};

// פונקציות ה-Factory ליצירת המנוע (בסגנון C כדי למנוע בעיות קישור)
extern "C" {
    STREAMING_API IStreamingEngine* CreateStreamingEngine();
    STREAMING_API void DestroyStreamingEngine(IStreamingEngine* engine);
}