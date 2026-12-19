#pragma once

#include "AudioTypes.h"
#include "ComHelpers.h"
#include "DeviceManager.h"
#include "RingBuffer.h"
#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace audiostream {

class AudioRenderer {
public:
    using StatusCallback = std::function<void(const std::wstring& deviceId, DeviceStatus status, const std::wstring& detail)>;

    AudioRenderer(std::wstring deviceId,
                  std::wstring deviceName,
                  RingBuffer& ringBuffer,
                  const DeviceManager& deviceManager);
    ~AudioRenderer();

    AudioRenderer(const AudioRenderer&) = delete;
    AudioRenderer& operator=(const AudioRenderer&) = delete;

    bool start(float initialVolume, bool initialMuted, int initialDelayMs, StatusCallback onStatus);
    void stop();

    void setVolume(float volume) noexcept;
    void setMuted(bool muted) noexcept;
    void setDelayMs(int delayMs) noexcept;

    bool isRunning() const noexcept;
    const std::wstring& deviceId() const noexcept;

private:
    void renderThreadMain(StatusCallback onStatus);

    std::wstring deviceId_;
    std::wstring deviceName_;
    RingBuffer& ringBuffer_;
    const DeviceManager& deviceManager_;

    std::atomic<bool> running_{ false };
    std::atomic<float> volume_{ 1.0f };
    std::atomic<bool> muted_{ false };
    std::atomic<int> delayMs_{ 0 };

    HandleGuard stopEvent_;
    std::thread thread_;
};

}
