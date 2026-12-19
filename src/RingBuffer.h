#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace audiostream {

inline float CatmullRomSample(float y0, float y1, float y2, float y3, float t) noexcept {
    float a0 = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3;
    float a1 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    float a2 = -0.5f * y0 + 0.5f * y2;
    float a3 = y1;
    return ((a0 * t + a1) * t + a2) * t + a3;
}

class RingBuffer {
public:
    explicit RingBuffer(uint32_t capacityFrames = 262144, uint32_t channels = 2);

    void reset() noexcept;
    void write(const float* interleavedFrames, uint32_t frameCount) noexcept;
    void writeSilence(uint32_t frameCount) noexcept;

    uint64_t writeFrame() const noexcept;
    uint64_t generation() const noexcept;
    uint32_t capacityFrames() const noexcept;
    uint32_t channels() const noexcept;

    bool tryReadStereoCubic(double framePos, uint64_t snapshotWriteFrame, float& outLeft, float& outRight) const noexcept;

private:
    static uint32_t nextPowerOfTwo(uint32_t v) noexcept;

    uint32_t capacityFrames_ = 0;
    uint32_t mask_ = 0;
    uint32_t channels_ = 2;
    std::vector<float> data_;
    std::atomic<uint64_t> writeFrame_{ 0 };
    std::atomic<uint64_t> generation_{ 0 };
};

}
