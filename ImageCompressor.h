#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>
#include <turbojpeg.h>

class ImageCompressor
{
public:
    ImageCompressor();
    ~ImageCompressor() noexcept;

    // Non-copyable, non-movable (owns a raw tjhandle)
    ImageCompressor(const ImageCompressor&) = delete;
    ImageCompressor& operator=(const ImageCompressor&) = delete;
    ImageCompressor(ImageCompressor&&) = delete;
    ImageCompressor& operator=(ImageCompressor&&) = delete;

    void compress(const std::vector<uint8_t>& input,
        int                          width,
        int                          height,
        int                          quality,
        std::vector<uint8_t>& output);

private:
    tjhandle m_handle = nullptr;
};