#include "AppController.h"
#include "ComHelpers.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace audiostream {

namespace {

bool CandidateMatchesEndpoint(const BluetoothCandidateInfo& candidate, const AudioEndpointInfo& ep) {
    if (!ep.isBluetooth || candidate.name.empty()) {
        return false;
    }
    std::wstring candLower = ToLower(candidate.name);
    return ToLower(ep.friendlyName).find(candLower) != std::wstring::npos ||
           ToLower(ep.deviceDesc).find(candLower) != std::wstring::npos;
}

int DeviceSortTier(const DeviceRuntimeState& d) {
    if (d.isBluetooth && !d.isHandsFree && d.isConnected) {
        return 0;
    }
    if (d.isBluetooth && !d.isHandsFree && !d.isConnected) {
        return 1;
    }
    if (!d.isBluetooth && d.isConnected) {
        return 2;
    }
    return 3;
}

}

AppController::AppController(std::wstring configPath)
    : ringBuffer_(kRingBufferCapacityFrames, kCaptureChannels)
    , configStore_(std::move(configPath)) {
}

AppController::~AppController() {
    shutdown();
}

bool AppController::initialize(UiNotifyCallback onUiUpdate) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        onUiUpdate_ = std::move(onUiUpdate);
        configStore_.load(config_);
        config_.launchAtStartup = ConfigStore::isLaunchAtStartupEnabled();
        updateAutoConnectFiltersLocked();
    }

    HRESULT hr = deviceManager_.initialize([this]() {
        notifyUi();
    });
    if (FAILED(hr)) {
        std::lock_guard<std::mutex> lock(mutex_);
        captureHeadline_ = L"MMDevice init failed: " + FormatHResult(hr);
        return false;
    }

    autoConnect_.start([this](const std::vector<BluetoothCandidateInfo>& candidates) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            btCandidates_ = candidates;
        }
        notifyUi();
    });

    initialized_.store(true, std::memory_order_release);
    refreshDevices();
    return true;
}

void AppController::shutdown() {
    initialized_.store(false, std::memory_order_release);

    autoConnect_.stop();
    deviceManager_.shutdown();

    std::vector<std::unique_ptr<AudioRenderer>> toStop;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& kv : renderers_) {
            if (kv.second) {
                toStop.push_back(std::move(kv.second));
            }
        }
        renderers_.clear();
        rendererStatuses_.clear();
        configStore_.save(config_);
    }

    for (auto& r : toStop) {
        r->stop();
    }
    capture_.stop();
}

void AppController::refreshDevices() {
    if (!initialized_.load(std::memory_order_acquire)) {
        return;
    }
    autoConnect_.triggerScanNow();
    reconcile();
}

void AppController::reconcile() {
    if (!initialized_.load(std::memory_order_acquire)) {
        return;
    }

    std::vector<AudioEndpointInfo> latestEndpoints = deviceManager_.enumerateRenderEndpoints();
    std::vector<BluetoothCandidateInfo> latestCandidates = autoConnect_.getCandidates();

    struct DesiredStream {
        std::wstring id;
        std::wstring name;
        float volume = 1.0f;
        bool muted = false;
        int delayMs = 0;
    };

    std::vector<DesiredStream> desiredStreams;
    std::vector<std::unique_ptr<AudioRenderer>> renderersToStop;
    bool needStartCapture = false;
    bool needStopCapture = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        endpoints_ = std::move(latestEndpoints);
        btCandidates_ = std::move(latestCandidates);

        for (auto it = renderers_.begin(); it != renderers_.end();) {
            if (!it->second || !it->second->isRunning()) {
                renderersToStop.push_back(std::move(it->second));
                it = renderers_.erase(it);
            } else {
                ++it;
            }
        }

        for (const auto& ep : endpoints_) {
            bool defaultEnabled = (ep.isBluetooth && !ep.isHandsFree);
            DeviceConfig& cfg = getOrCreateDeviceConfigLocked(ep.id, ep.friendlyName, defaultEnabled);
            cfg.name = ep.friendlyName;

            bool effectiveEnabled = false;
            if (!cfg.excluded) {
                if (config_.autoMode) {
                    effectiveEnabled = (ep.isBluetooth && !ep.isHandsFree);
                    cfg.enabled = effectiveEnabled;
                } else {
                    effectiveEnabled = cfg.enabled;
                }
            } else {
                cfg.enabled = false;
            }

            if (ep.isActive && effectiveEnabled && !manualStop_) {
                desiredStreams.push_back(DesiredStream{
                    ep.id,
                    ep.friendlyName,
                    cfg.volume,
                    cfg.muted,
                    cfg.delayMs
                });
            }
        }

        updateAutoConnectFiltersLocked();
        configStore_.save(config_);

        if (desiredStreams.empty() || manualStop_) {
            for (auto& kv : renderers_) {
                if (kv.second) {
                    renderersToStop.push_back(std::move(kv.second));
                }
            }
            renderers_.clear();
            needStopCapture = capture_.isRunning();
            if (manualStop_) {
                captureHeadline_ = L"Stopped by user";
            } else {
                captureHeadline_ = L"Idle - Waiting for connected Bluetooth audio devices";
            }
        } else {
            needStartCapture = !capture_.isRunning();
        }
    }

    for (auto& r : renderersToStop) {
        if (r) {
            r->stop();
        }
    }

    if (needStopCapture) {
        capture_.stop();
    }

    if (needStartCapture) {
        ringBuffer_.reset();
        bool started = capture_.start(ringBuffer_, deviceManager_, [this](CaptureMode, bool, const std::wstring& msg) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                captureHeadline_ = msg;
            }
            notifyUi();
        });
        if (!started) {
            notifyUi();
            return;
        }
    }

    if (!desiredStreams.empty()) {
        std::wstring fallbackId;
        if (capture_.mode() == CaptureMode::EndpointLoopbackFallback) {
            fallbackId = capture_.fallbackEndpointId();
        }

        std::unordered_set<std::wstring> desiredIds;
        for (const auto& d : desiredStreams) {
            if (!fallbackId.empty() && d.id == fallbackId) {
                std::lock_guard<std::mutex> lock(mutex_);
                rendererStatuses_[d.id] = RendererStatusEntry{
                    DeviceStatus::Error,
                    L"Blocked: feedback risk (Windows default output)"
                };
                continue;
            }
            desiredIds.insert(d.id);
        }

        std::vector<std::unique_ptr<AudioRenderer>> removedRenderers;
        std::vector<DesiredStream> toStart;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = renderers_.begin(); it != renderers_.end();) {
                if (desiredIds.count(it->first) == 0) {
                    removedRenderers.push_back(std::move(it->second));
                    rendererStatuses_.erase(it->first);
                    it = renderers_.erase(it);
                } else {
                    ++it;
                }
            }

            for (const auto& d : desiredStreams) {
                if (desiredIds.count(d.id) == 0) {
                    continue;
                }
                auto existing = renderers_.find(d.id);
                if (existing != renderers_.end() && existing->second && existing->second->isRunning()) {
                    existing->second->setVolume(d.volume);
                    existing->second->setMuted(d.muted);
                    existing->second->setDelayMs(d.delayMs);
                } else {
                    toStart.push_back(d);
                }
            }
        }

        for (auto& r : removedRenderers) {
            if (r) {
                r->stop();
            }
        }

        if (desiredIds.empty()) {
            capture_.stop();
        }

        for (const auto& d : toStart) {
            auto renderer = std::make_unique<AudioRenderer>(d.id, d.name, ringBuffer_, deviceManager_);
            bool ok = renderer->start(d.volume, d.muted, d.delayMs,
                [this](const std::wstring& devId, DeviceStatus status, const std::wstring& detail) {
                    bool shouldReconcile = false;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        rendererStatuses_[devId] = RendererStatusEntry{ status, detail };
                        if (status == DeviceStatus::WaitingForConnection || status == DeviceStatus::Error) {
                            shouldReconcile = true;
                        }
                    }
                    if (shouldReconcile) {
                        autoConnect_.triggerScanNow();
                    }
                    notifyUi();
                });

            std::lock_guard<std::mutex> lock(mutex_);
            if (ok) {
                renderers_[d.id] = std::move(renderer);
            } else {
                rendererStatuses_[d.id] = RendererStatusEntry{ DeviceStatus::Error, L"Failed to launch stream thread" };
            }
        }
    }

    notifyUi();
}

void AppController::startManual() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        manualStop_ = false;
    }
    reconcile();
}

void AppController::stopManual() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        manualStop_ = true;
    }
    reconcile();
}

void AppController::setAutoMode(bool autoMode) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_.autoMode = autoMode;
        autoConnect_.setAutoConnectEnabled(autoMode);
        configStore_.save(config_);
    }
    reconcile();
}

bool AppController::isAutoMode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.autoMode;
}

void AppController::setLaunchAtStartup(bool enable) {
    ConfigStore::setLaunchAtStartup(enable);
    bool actual = ConfigStore::isLaunchAtStartupEnabled();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        config_.launchAtStartup = actual;
        configStore_.save(config_);
    }
    notifyUi();
}

bool AppController::isLaunchAtStartup() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.launchAtStartup;
}

void AppController::setMinimizeToTray(bool minimize) {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.minimizeToTray = minimize;
    configStore_.save(config_);
}

bool AppController::isMinimizeToTray() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return config_.minimizeToTray;
}

void AppController::setDeviceEnabled(const std::wstring& id, bool enabled) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (config_.autoMode) {
            return;
        }
        DeviceConfig& cfg = getOrCreateDeviceConfigLocked(id, id, enabled);
        if (!cfg.excluded) {
            cfg.enabled = enabled;
        }
        configStore_.save(config_);
    }
    reconcile();
}

void AppController::setDeviceExcluded(const std::wstring& id, bool excluded) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        DeviceConfig& cfg = getOrCreateDeviceConfigLocked(id, id, false);
        cfg.excluded = excluded;
        if (excluded) {
            cfg.enabled = false;
        }
        updateAutoConnectFiltersLocked();
        configStore_.save(config_);
    }
    reconcile();
}

void AppController::setDeviceMuted(const std::wstring& id, bool muted) {
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceConfig& cfg = getOrCreateDeviceConfigLocked(id, id, false);
    cfg.muted = muted;
    auto it = renderers_.find(id);
    if (it != renderers_.end() && it->second) {
        it->second->setMuted(muted);
    }
    configStore_.save(config_);
}

void AppController::setDeviceVolume(const std::wstring& id, float volume) {
    float clamped = std::clamp(volume, 0.0f, 1.0f);
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceConfig& cfg = getOrCreateDeviceConfigLocked(id, id, false);
    cfg.volume = clamped;
    auto it = renderers_.find(id);
    if (it != renderers_.end() && it->second) {
        it->second->setVolume(clamped);
    }
    configStore_.save(config_);
}

void AppController::setDeviceDelayMs(const std::wstring& id, int delayMs) {
    int clamped = std::clamp(delayMs, kMinDelayMs, kMaxDelayMs);
    std::lock_guard<std::mutex> lock(mutex_);
    DeviceConfig& cfg = getOrCreateDeviceConfigLocked(id, id, false);
    cfg.delayMs = clamped;
    auto it = renderers_.find(id);
    if (it != renderers_.end() && it->second) {
        it->second->setDelayMs(clamped);
    }
    configStore_.save(config_);
}

std::vector<DeviceRuntimeState> AppController::getDevicesSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DeviceRuntimeState> result;

    auto findConfig = [&](const std::wstring& id, const std::wstring& name) -> const DeviceConfig* {
        for (const auto& c : config_.devices) {
            if (!id.empty() && c.id == id) {
                return &c;
            }
        }
        for (const auto& c : config_.devices) {
            if (!name.empty() && ToLower(c.name) == ToLower(name)) {
                return &c;
            }
        }
        return nullptr;
    };

    for (const auto& ep : endpoints_) {
        DeviceRuntimeState state;
        state.id = ep.id;
        state.name = ep.friendlyName;
        state.isBluetooth = ep.isBluetooth;
        state.isHandsFree = ep.isHandsFree;
        state.isConnected = ep.isActive;
        state.isPairedOnly = false;
        state.sampleRate = ep.sampleRate;
        state.channels = ep.channels;

        if (const DeviceConfig* cfg = findConfig(ep.id, ep.friendlyName)) {
            state.enabled = cfg->enabled;
            state.excluded = cfg->excluded;
            state.muted = cfg->muted;
            state.volume = cfg->volume;
            state.delayMs = cfg->delayMs;
        } else {
            state.enabled = (ep.isBluetooth && !ep.isHandsFree);
        }

        bool blockedByWin = false;
        for (const auto& cand : btCandidates_) {
            if (CandidateMatchesEndpoint(cand, ep)) {
                state.bluetoothAddress = cand.addressString;
                blockedByWin = cand.blockedByWindows;
                break;
            }
        }

        auto stIt = rendererStatuses_.find(ep.id);
        auto renIt = renderers_.find(ep.id);
        if (renIt != renderers_.end() && renIt->second && renIt->second->isRunning()) {
            if (stIt != rendererStatuses_.end()) {
                state.status = stIt->second.status;
                state.statusDetail = stIt->second.detail;
            } else {
                state.status = DeviceStatus::Streaming;
            }
        } else if (stIt != rendererStatuses_.end() && stIt->second.status == DeviceStatus::Error) {
            state.status = DeviceStatus::Error;
            state.statusDetail = stIt->second.detail;
        } else if (ep.isActive) {
            state.status = DeviceStatus::Connected;
            if (ep.sampleRate > 0) {
                state.statusDetail = std::to_wstring(ep.sampleRate / 1000) + L"." +
                                     std::to_wstring((ep.sampleRate % 1000) / 100) + L" kHz " +
                                     std::to_wstring(ep.channels) + L"ch";
            }
        } else {
            state.status = DeviceStatus::WaitingForConnection;
            state.statusDetail = blockedByWin
                ? L"Waiting for connection (Windows blocked auto-connect)"
                : L"Waiting for connection";
        }

        result.push_back(std::move(state));
    }

    for (const auto& cand : btCandidates_) {
        bool matched = false;
        for (const auto& ep : endpoints_) {
            if (CandidateMatchesEndpoint(cand, ep)) {
                matched = true;
                break;
            }
        }
        if (matched) {
            continue;
        }

        DeviceRuntimeState state;
        state.id = cand.addressString;
        state.name = cand.name.empty() ? cand.addressString : cand.name;
        state.bluetoothAddress = cand.addressString;
        state.isBluetooth = true;
        state.isHandsFree = false;
        state.isConnected = false;
        state.isPairedOnly = true;
        state.status = DeviceStatus::WaitingForConnection;
        state.statusDetail = cand.blockedByWindows
            ? L"Waiting for connection (Windows blocked auto-connect)"
            : L"Waiting for connection";

        if (const DeviceConfig* cfg = findConfig(state.id, state.name)) {
            state.enabled = cfg->enabled;
            state.excluded = cfg->excluded;
            state.muted = cfg->muted;
            state.volume = cfg->volume;
            state.delayMs = cfg->delayMs;
        } else {
            state.enabled = config_.autoMode;
        }

        result.push_back(std::move(state));
    }

    std::sort(result.begin(), result.end(), [](const DeviceRuntimeState& a, const DeviceRuntimeState& b) {
        int tierA = DeviceSortTier(a);
        int tierB = DeviceSortTier(b);
        if (tierA != tierB) {
            return tierA < tierB;
        }
        return ToLower(a.name) < ToLower(b.name);
    });

    return result;
}

bool AppController::isStreaming() const {
    return capture_.isRunning();
}

bool AppController::isManualStopped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return manualStop_;
}

CaptureMode AppController::captureMode() const {
    return capture_.mode();
}

std::wstring AppController::statusHeadline() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return captureHeadline_;
}

DeviceConfig& AppController::getOrCreateDeviceConfigLocked(const std::wstring& id,
                                                           const std::wstring& name,
                                                           bool defaultEnabled) {
    for (auto& c : config_.devices) {
        if (c.id == id) {
            return c;
        }
    }
    for (auto& c : config_.devices) {
        if (!name.empty() && c.id.rfind(L"BT:", 0) == 0 && ToLower(c.name) == ToLower(name)) {
            c.id = id;
            return c;
        }
    }
    DeviceConfig dc;
    dc.id = id;
    dc.name = name;
    dc.enabled = defaultEnabled;
    config_.devices.push_back(std::move(dc));
    return config_.devices.back();
}

void AppController::updateAutoConnectFiltersLocked() {
    std::unordered_set<std::wstring> excludedNames;
    for (const auto& c : config_.devices) {
        if (c.excluded) {
            if (!c.name.empty()) {
                excludedNames.insert(ToLower(c.name));
            }
            if (!c.id.empty()) {
                excludedNames.insert(ToLower(c.id));
            }
        }
    }
    autoConnect_.setExcludedNames(std::move(excludedNames));
    autoConnect_.setAutoConnectEnabled(config_.autoMode);
}

void AppController::notifyUi() {
    UiNotifyCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = onUiUpdate_;
    }
    if (cb) {
        cb();
    }
}

}
