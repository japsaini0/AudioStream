#pragma once

#include <windows.h>
#include <mmreg.h>
#include <cstdint>
#include <vector>

namespace audiostream {

enum class SampleEncoding {
    Unsupported,
    Float32,
    Pcm16,
    Pcm24Packed,
    Pcm32
};

struct WaveFormatDesc {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint32_t bitsPerSample = 0;
    uint32_t validBitsPerSample = 0;
    uint32_t blockAlign = 0;
    uint32_t channelMask = 0;
    SampleEncoding encoding = SampleEncoding::Unsupported;
};

WaveFormatDesc DescribeWaveFormat(const WAVEFORMATEX* format) noexcept;

void ConvertToStereoFloat(const BYTE* srcData,
                          uint32_t frameCount,
                          const WaveFormatDesc& srcDesc,
                          std::vector<float>& outStereo);

void EncodeStereoFloatToFormat(const float* srcStereo,
                               uint32_t frameCount,
                               const WaveFormatDesc& dstDesc,
                               BYTE* dstData) noexcept;

class CubicStereoResampler {
public:
    void reset() noexcept;
    void process(const float* inputStereo,
                 uint32_t inputFrames,
                 uint32_t srcRate,
                 uint32_t dstRate,
                 std::vector<float>& outStereo);

private:
    std::vector<float> history_;
    double nextSamplePos_ = 0.0;
    bool initialized_ = false;
};

}
