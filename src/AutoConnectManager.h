#pragma once

#include "AudioTypes.h"
#include "ComHelpers.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace audiostream {

class AutoConnectManager {
public:
    using UpdateCallback = std::function<void(const std::vector<BluetoothCandidateInfo>& candidates)>;

    AutoConnectManager() = default;
    ~AutoConnectManager();

    AutoConnectManager(const AutoConnectManager&) = delete;
    AutoConnectManager& operator=(const AutoConnectManager&) = delete;

    void start(UpdateCallback onUpdate);
    void stop();

    void setAutoConnectEnabled(bool enabled) noexcept;
    void setExcludedNames(std::unordered_set<std::wstring> excludedLowerNames);
    void triggerScanNow();

    std::vector<BluetoothCandidateInfo> getCandidates() const;

private:
    struct RetryState {
        ULONGLONG nextAttemptTick = 0;
        bool blockedByWindows = false;
        DWORD lastError = 0;
    };

    void workerThreadMain();
    void scanAndAttemptConnect(std::unordered_map<uint64_t, RetryState>& retryStates);

    std::atomic<bool> running_{ false };
    std::atomic<bool> autoConnectEnabled_{ true };
    mutable std::mutex mutex_;
    std::unordered_set<std::wstring> excludedLowerNames_;
    std::vector<BluetoothCandidateInfo> candidates_;
    UpdateCallback onUpdate_;

    HandleGuard stopEvent_;
    HandleGuard triggerEvent_;
    std::thread thread_;
};

}
