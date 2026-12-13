#pragma once

#include <cstdint>
#include <functional>
#include <vector>

struct DecodedFrame {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint64_t timestampUs = 0;
    const uint8_t* yPlane = nullptr;
    const uint8_t* uvPlane = nullptr;
};

class H264Decoder {
public:
    using FrameCallback = std::function<void(const DecodedFrame&)>;

    H264Decoder();
    ~H264Decoder();

    bool Init();
    void Shutdown();
    bool Decode(const uint8_t* data, size_t size, uint64_t timestampUs, const FrameCallback& onFrame);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};
