#pragma once
#include <vector>
#include <cstdint>

struct AudioFrame {
    std::vector<uint8_t> pcm;
    uint64_t timestamp;
};



struct StreamStats
{
    uint64_t framesSent = 0;
    uint64_t bytesSent = 0;
    uint64_t slowSendEvents = 0;
    int      currentQuality = 0;
    int      currentFps = 0;
    double   avgFrameMs = 0.0;
};


struct VideoFrame
{
    std::vector<uint8_t> data;       ///< Compressed (JPEG) or raw pixel bytes
    uint64_t             timestamp;  ///< QPC-derived milliseconds at capture time
    int                  width = 0;
    int                  height = 0;
};
