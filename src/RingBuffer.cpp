#include "RingBuffer.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace audiostream {

namespace {
constexpr uint32_t kSafetyMarginFrames = 4096;
}

uint32_t RingBuffer::nextPowerOfTwo(uint32_t v) noexcept {
    if (v < 8192) {
        return 8192;
    }
    --v;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1;
}

RingBuffer::RingBuffer(uint32_t capacityFrames, uint32_t channels)
    : capacityFrames_(nextPowerOfTwo(capacityFrames))
    , mask_(capacityFrames_ - 1)
    , channels_(channels > 0 ? channels : 2)
    , data_(static_cast<size_t>(capacityFrames_) * channels_, 0.0f) {
}

void RingBuffer::reset() noexcept {
    std::fill(data_.begin(), data_.end(), 0.0f);
    writeFrame_.store(0, std::memory_order_release);
    generation_.fetch_add(1, std::memory_order_acq_rel);
}

void RingBuffer::write(const float* interleavedFrames, uint32_t frameCount) noexcept {
    if (frameCount == 0) {
        return;
    }
    if (!interleavedFrames) {
        writeSilence(frameCount);
        return;
    }

    uint64_t pos = writeFrame_.load(std::memory_order_relaxed);
    if (frameCount >= capacityFrames_) {
        uint32_t skip = frameCount - capacityFrames_;
        interleavedFrames += static_cast<size_t>(skip) * channels_;
        pos += skip;
        frameCount = capacityFrames_;
    }

    uint32_t startIdx = static_cast<uint32_t>(pos & mask_);
    uint32_t firstChunk = std::min(frameCount, capacityFrames_ - startIdx);
    std::memcpy(&data_[static_cast<size_t>(startIdx) * channels_],
                interleavedFrames,
                static_cast<size_t>(firstChunk) * channels_ * sizeof(float));

    uint32_t secondChunk = frameCount - firstChunk;
    if (secondChunk > 0) {
        std::memcpy(&data_[0],
                    interleavedFrames + static_cast<size_t>(firstChunk) * channels_,
                    static_cast<size_t>(secondChunk) * channels_ * sizeof(float));
    }

    writeFrame_.store(pos + frameCount, std::memory_order_release);
}

void RingBuffer::writeSilence(uint32_t frameCount) noexcept {
    if (frameCount == 0) {
        return;
    }

    uint64_t pos = writeFrame_.load(std::memory_order_relaxed);
    if (frameCount >= capacityFrames_) {
        std::fill(data_.begin(), data_.end(), 0.0f);
        writeFrame_.store(pos + frameCount, std::memory_order_release);
        return;
    }

    uint32_t startIdx = static_cast<uint32_t>(pos & mask_);
    uint32_t firstChunk = std::min(frameCount, capacityFrames_ - startIdx);
    std::fill_n(&data_[static_cast<size_t>(startIdx) * channels_],
                static_cast<size_t>(firstChunk) * channels_,
                0.0f);

    uint32_t secondChunk = frameCount - firstChunk;
    if (secondChunk > 0) {
        std::fill_n(&data_[0], static_cast<size_t>(secondChunk) * channels_, 0.0f);
    }

    writeFrame_.store(pos + frameCount, std::memory_order_release);
}

uint64_t RingBuffer::writeFrame() const noexcept {
    return writeFrame_.load(std::memory_order_acquire);
}

uint64_t RingBuffer::generation() const noexcept {
    return generation_.load(std::memory_order_acquire);
}

uint32_t RingBuffer::capacityFrames() const noexcept {
    return capacityFrames_;
}

uint32_t RingBuffer::channels() const noexcept {
    return channels_;
}

bool RingBuffer::tryReadStereoCubic(double framePos, uint64_t snapshotWriteFrame, float& outLeft, float& outRight) const noexcept {
    if (snapshotWriteFrame == 0) {
        outLeft = 0.0f;
        outRight = 0.0f;
        return false;
    }
    if (framePos < 0.0) {
        outLeft = 0.0f;
        outRight = 0.0f;
        return true;
    }

    uint64_t usableWindow = capacityFrames_ > kSafetyMarginFrames ? (capacityFrames_ - kSafetyMarginFrames) : (capacityFrames_ / 2);
    uint64_t oldestValid = snapshotWriteFrame > usableWindow ? (snapshotWriteFrame - usableWindow) : 0;

    uint64_t i1 = static_cast<uint64_t>(framePos);
    if (i1 < oldestValid || i1 >= snapshotWriteFrame) {
        outLeft = 0.0f;
        outRight = 0.0f;
        return false;
    }

    uint64_t i0 = (i1 > oldestValid) ? (i1 - 1) : i1;
    uint64_t i2 = (i1 + 1 < snapshotWriteFrame) ? (i1 + 1) : i1;
    uint64_t i3 = (i1 + 2 < snapshotWriteFrame) ? (i1 + 2) : i2;

    float t = static_cast<float>(framePos - static_cast<double>(i1));

    size_t idx0 = static_cast<size_t>(i0 & mask_) * channels_;
    size_t idx1 = static_cast<size_t>(i1 & mask_) * channels_;
    size_t idx2 = static_cast<size_t>(i2 & mask_) * channels_;
    size_t idx3 = static_cast<size_t>(i3 & mask_) * channels_;

    outLeft = CatmullRomSample(data_[idx0], data_[idx1], data_[idx2], data_[idx3], t);
    if (channels_ > 1) {
        outRight = CatmullRomSample(data_[idx0 + 1], data_[idx1 + 1], data_[idx2 + 1], data_[idx3 + 1], t);
    } else {
        outRight = outLeft;
    }
    return true;
}

}
