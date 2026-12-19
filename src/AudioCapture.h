#pragma once

#include "AudioTypes.h"
#include "ComHelpers.h"
#include "DeviceManager.h"
#include "RingBuffer.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace audiostream {

class AudioCapture {
public:
    using StatusCallback = std::function<void(CaptureMode mode, bool running, const std::wstring& message)>;

    AudioCapture() = default;
    ~AudioCapture();

    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    bool start(RingBuffer& ringBuffer, const DeviceManager& deviceManager, StatusCallback onStatus);
    void stop();

    bool isRunning() const noexcept;
    CaptureMode mode() const noexcept;
    std::wstring fallbackEndpointId() const;

private:
    void captureThreadMain(RingBuffer* ringBuffer, const DeviceManager* deviceManager, StatusCallback onStatus, HANDLE initDoneEvent);

    std::atomic<bool> running_{ false };
    std::atomic<bool> initSucceeded_{ false };
    std::atomic<CaptureMode> mode_{ CaptureMode::None };
    mutable std::mutex infoMutex_;
    std::wstring fallbackEndpointId_;
    HandleGuard stopEvent_;
    std::thread thread_;
};

}
