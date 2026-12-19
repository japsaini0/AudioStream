#include "AudioConverter.h"
#include "RingBuffer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audiostream {

namespace {

const GUID kSubformatPcm = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
const GUID kSubformatFloat = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

float DecodeSample(const BYTE* ptr, SampleEncoding enc) noexcept {
    switch (enc) {
    case SampleEncoding::Float32: {
        float val = 0.0f;
        std::memcpy(&val, ptr, sizeof(float));
        return val;
    }
    case SampleEncoding::Pcm16: {
        int16_t val = 0;
        std::memcpy(&val, ptr, sizeof(int16_t));
        return static_cast<float>(val) / 32768.0f;
    }
    case SampleEncoding::Pcm24Packed: {
        int32_t val = static_cast<int32_t>(ptr[0])
                    | (static_cast<int32_t>(ptr[1]) << 8)
                    | (static_cast<int32_t>(static_cast<int8_t>(ptr[2])) << 16);
        return static_cast<float>(val) / 8388608.0f;
    }
    case SampleEncoding::Pcm32: {
        int32_t val = 0;
        std::memcpy(&val, ptr, sizeof(int32_t));
        return static_cast<float>(static_cast<double>(val) / 2147483648.0);
    }
    default:
        return 0.0f;
    }
}

void EncodeSample(float sample, SampleEncoding enc, BYTE* ptr) noexcept {
    float clamped = std::clamp(sample, -1.0f, 1.0f);
    switch (enc) {
    case SampleEncoding::Float32: {
        std::memcpy(ptr, &clamped, sizeof(float));
        break;
    }
    case SampleEncoding::Pcm16: {
        long scaled = std::lround(clamped * 32767.0f);
        int16_t val = static_cast<int16_t>(std::clamp<long>(scaled, -32768L, 32767L));
        std::memcpy(ptr, &val, sizeof(int16_t));
        break;
    }
    case SampleEncoding::Pcm24Packed: {
        long scaled = std::lround(clamped * 8388607.0f);
        int32_t val = static_cast<int32_t>(std::clamp<long>(scaled, -8388608L, 8388607L));
        ptr[0] = static_cast<BYTE>(val & 0xFF);
        ptr[1] = static_cast<BYTE>((val >> 8) & 0xFF);
        ptr[2] = static_cast<BYTE>((val >> 16) & 0xFF);
        break;
    }
    case SampleEncoding::Pcm32: {
        long long scaled = std::llround(static_cast<double>(clamped) * 2147483647.0);
        int32_t val = static_cast<int32_t>(std::clamp<long long>(scaled, -2147483648LL, 2147483647LL));
        std::memcpy(ptr, &val, sizeof(int32_t));
        break;
    }
    default:
        break;
    }
}

}

WaveFormatDesc DescribeWaveFormat(const WAVEFORMATEX* format) noexcept {
    WaveFormatDesc desc{};
    if (!format) {
        return desc;
    }
    desc.sampleRate = format->nSamplesPerSec;
    desc.channels = format->nChannels;
    desc.bitsPerSample = format->wBitsPerSample;
    desc.validBitsPerSample = format->wBitsPerSample;
    desc.blockAlign = format->nBlockAlign;

    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && format->wBitsPerSample == 32) {
        desc.encoding = SampleEncoding::Float32;
    } else if (format->wFormatTag == WAVE_FORMAT_PCM) {
        if (format->wBitsPerSample == 16) {
            desc.encoding = SampleEncoding::Pcm16;
        } else if (format->wBitsPerSample == 24) {
            desc.encoding = SampleEncoding::Pcm24Packed;
        } else if (format->wBitsPerSample == 32) {
            desc.encoding = SampleEncoding::Pcm32;
        }
    } else if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
               format->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        desc.validBitsPerSample = ext->Samples.wValidBitsPerSample;
        desc.channelMask = ext->dwChannelMask;
        if (IsEqualGUID(ext->SubFormat, kSubformatFloat) && format->wBitsPerSample == 32) {
            desc.encoding = SampleEncoding::Float32;
        } else if (IsEqualGUID(ext->SubFormat, kSubformatPcm)) {
            if (format->wBitsPerSample == 16) {
                desc.encoding = SampleEncoding::Pcm16;
            } else if (format->wBitsPerSample == 24) {
                desc.encoding = SampleEncoding::Pcm24Packed;
            } else if (format->wBitsPerSample == 32) {
                desc.encoding = SampleEncoding::Pcm32;
            }
        }
    }
    return desc;
}

void ConvertToStereoFloat(const BYTE* srcData,
                          uint32_t frameCount,
                          const WaveFormatDesc& srcDesc,
                          std::vector<float>& outStereo) {
    outStereo.resize(static_cast<size_t>(frameCount) * 2);
    if (!srcData || frameCount == 0 || srcDesc.channels == 0 || srcDesc.encoding == SampleEncoding::Unsupported) {
        std::fill(outStereo.begin(), outStereo.end(), 0.0f);
        return;
    }

    const uint32_t bytesPerSample = srcDesc.bitsPerSample / 8;
    const uint32_t frameBytes = srcDesc.blockAlign > 0 ? srcDesc.blockAlign : (srcDesc.channels * bytesPerSample);
    constexpr float kInvSqrt2 = 0.70710678f;

    for (uint32_t i = 0; i < frameCount; ++i) {
        const BYTE* framePtr = srcData + static_cast<size_t>(i) * frameBytes;
        float left = 0.0f;
        float right = 0.0f;

        if (srcDesc.channels == 1) {
            left = DecodeSample(framePtr, srcDesc.encoding);
            right = left;
        } else if (srcDesc.channels == 2) {
            left = DecodeSample(framePtr, srcDesc.encoding);
            right = DecodeSample(framePtr + bytesPerSample, srcDesc.encoding);
        } else {
            left = DecodeSample(framePtr, srcDesc.encoding);
            right = DecodeSample(framePtr + bytesPerSample, srcDesc.encoding);
            if (srcDesc.channels >= 3) {
                float center = DecodeSample(framePtr + static_cast<size_t>(2) * bytesPerSample, srcDesc.encoding);
                left += center * kInvSqrt2;
                right += center * kInvSqrt2;
            }
            for (uint32_t ch = 4; ch < srcDesc.channels; ++ch) {
                float s = DecodeSample(framePtr + static_cast<size_t>(ch) * bytesPerSample, srcDesc.encoding);
                if ((ch & 1U) == 0) {
                    left += s * kInvSqrt2;
                } else {
                    right += s * kInvSqrt2;
                }
            }
            left = std::clamp(left, -1.0f, 1.0f);
            right = std::clamp(right, -1.0f, 1.0f);
        }

        outStereo[static_cast<size_t>(i) * 2] = left;
        outStereo[static_cast<size_t>(i) * 2 + 1] = right;
    }
}

void EncodeStereoFloatToFormat(const float* srcStereo,
                               uint32_t frameCount,
                               const WaveFormatDesc& dstDesc,
                               BYTE* dstData) noexcept {
    if (!srcStereo || !dstData || frameCount == 0 || dstDesc.channels == 0 || dstDesc.encoding == SampleEncoding::Unsupported) {
        return;
    }

    const uint32_t bytesPerSample = dstDesc.bitsPerSample / 8;
    const uint32_t frameBytes = dstDesc.blockAlign > 0 ? dstDesc.blockAlign : (dstDesc.channels * bytesPerSample);

    for (uint32_t i = 0; i < frameCount; ++i) {
        float l = srcStereo[static_cast<size_t>(i) * 2];
        float r = srcStereo[static_cast<size_t>(i) * 2 + 1];
        BYTE* framePtr = dstData + static_cast<size_t>(i) * frameBytes;

        if (dstDesc.channels == 1) {
            EncodeSample(0.5f * (l + r), dstDesc.encoding, framePtr);
        } else {
            EncodeSample(l, dstDesc.encoding, framePtr);
            EncodeSample(r, dstDesc.encoding, framePtr + bytesPerSample);
            for (uint32_t ch = 2; ch < dstDesc.channels; ++ch) {
                EncodeSample(0.0f, dstDesc.encoding, framePtr + static_cast<size_t>(ch) * bytesPerSample);
            }
        }
    }
}

void CubicStereoResampler::reset() noexcept {
    history_.clear();
    nextSamplePos_ = 0.0;
    initialized_ = false;
}

void CubicStereoResampler::process(const float* inputStereo,
                                   uint32_t inputFrames,
                                   uint32_t srcRate,
                                   uint32_t dstRate,
                                   std::vector<float>& outStereo) {
    outStereo.clear();
    if (!inputStereo || inputFrames == 0 || srcRate == 0 || dstRate == 0) {
        return;
    }

    if (srcRate == dstRate && history_.empty() && nextSamplePos_ == 0.0) {
        outStereo.assign(inputStereo, inputStereo + static_cast<size_t>(inputFrames) * 2);
        return;
    }

    if (!initialized_) {
        history_.resize(2);
        history_[0] = inputStereo[0];
        history_[1] = inputStereo[1];
        nextSamplePos_ = 1.0;
        initialized_ = true;
    }

    size_t prevFrames = history_.size() / 2;
    std::vector<float> work;
    work.reserve((prevFrames + inputFrames) * 2);
    work.insert(work.end(), history_.begin(), history_.end());
    work.insert(work.end(), inputStereo, inputStereo + static_cast<size_t>(inputFrames) * 2);

    size_t totalFrames = work.size() / 2;
    double step = static_cast<double>(srcRate) / static_cast<double>(dstRate);

    while (nextSamplePos_ + 2.0 < static_cast<double>(totalFrames)) {
        size_t i1 = static_cast<size_t>(nextSamplePos_);
        size_t i0 = (i1 > 0) ? (i1 - 1) : 0;
        size_t i2 = i1 + 1;
        size_t i3 = i1 + 2;
        float t = static_cast<float>(nextSamplePos_ - static_cast<double>(i1));

        float outL = CatmullRomSample(work[i0 * 2], work[i1 * 2], work[i2 * 2], work[i3 * 2], t);
        float outR = CatmullRomSample(work[i0 * 2 + 1], work[i1 * 2 + 1], work[i2 * 2 + 1], work[i3 * 2 + 1], t);
        outStereo.push_back(outL);
        outStereo.push_back(outR);
        nextSamplePos_ += step;
    }

    size_t consumed = totalFrames > 3 ? (totalFrames - 3) : 0;
    size_t keepStart = consumed;
    history_.assign(work.begin() + static_cast<ptrdiff_t>(keepStart * 2), work.end());
    nextSamplePos_ -= static_cast<double>(keepStart);
}

}
