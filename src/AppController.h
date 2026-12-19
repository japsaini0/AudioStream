#pragma once

#include "AudioCapture.h"
#include "AudioRenderer.h"
#include "AudioTypes.h"
#include "AutoConnectManager.h"
#include "ConfigStore.h"
#include "DeviceManager.h"
#include "RingBuffer.h"
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace audiostream {

class AppController {
public:
    using UiNotifyCallback = std::function<void()>;

    explicit AppController(std::wstring configPath = ConfigStore::defaultConfigFilePath());
    ~AppController();

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    bool initialize(UiNotifyCallback onUiUpdate);
    void shutdown();

    void refreshDevices();
    void reconcile();

    void startManual();
    void stopManual();

    void setAutoMode(bool autoMode);
    bool isAutoMode() const;

    void setLaunchAtStartup(bool enable);
    bool isLaunchAtStartup() const;

    void setMinimizeToTray(bool minimize);
    bool isMinimizeToTray() const;

    void setDeviceEnabled(const std::wstring& id, bool enabled);
    void setDeviceExcluded(const std::wstring& id, bool excluded);
    void setDeviceMuted(const std::wstring& id, bool muted);
    void setDeviceVolume(const std::wstring& id, float volume);
    void setDeviceDelayMs(const std::wstring& id, int delayMs);

    std::vector<DeviceRuntimeState> getDevicesSnapshot() const;
    bool isStreaming() const;
    bool isManualStopped() const;
    CaptureMode captureMode() const;
    std::wstring statusHeadline() const;

private:
    struct RendererStatusEntry {
        DeviceStatus status = DeviceStatus::Connected;
        std::wstring detail;
    };

    DeviceConfig& getOrCreateDeviceConfigLocked(const std::wstring& id,
                                                const std::wstring& name,
                                                bool defaultEnabled);
    void updateAutoConnectFiltersLocked();
    void notifyUi();

    RingBuffer ringBuffer_;
    ConfigStore configStore_;
    DeviceManager deviceManager_;
    AutoConnectManager autoConnect_;
    AudioCapture capture_;

    mutable std::mutex mutex_;
    AppConfig config_;
    std::vector<AudioEndpointInfo> endpoints_;
    std::vector<BluetoothCandidateInfo> btCandidates_;
    std::unordered_map<std::wstring, std::unique_ptr<AudioRenderer>> renderers_;
    std::unordered_map<std::wstring, RendererStatusEntry> rendererStatuses_;
    bool manualStop_ = false;
    std::wstring captureHeadline_ = L"Idle - Waiting for connected Bluetooth audio devices";
    UiNotifyCallback onUiUpdate_;
    std::atomic<bool> initialized_{ false };
};

}
