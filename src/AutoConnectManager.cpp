#include "AutoConnectManager.h"
#include "ComHelpers.h"

#include <windows.h>
#include <bluetoothapis.h>
#include <bthdef.h>
#include <iomanip>
#include <sstream>

namespace audiostream {

namespace {

std::wstring FormatBluetoothAddress(const BLUETOOTH_ADDRESS& addr) {
    std::wostringstream oss;
    oss << L"BT:" << std::hex << std::uppercase << std::setfill(L'0');
    for (int i = 5; i >= 0; --i) {
        oss << std::setw(2) << static_cast<unsigned int>(addr.rgBytes[i]);
        if (i > 0) {
            oss << L':';
        }
    }
    return oss.str();
}

bool DeviceHasAudioSinkService(HANDLE radioHandle, const BLUETOOTH_DEVICE_INFO& devInfo) {
    DWORD majorClass = (devInfo.ulClassofDevice >> 8) & 0x1FU;
    if (majorClass == 0x04U) {
        return true;
    }

    DWORD serviceCount = 0;
    BluetoothEnumerateInstalledServices(radioHandle, &devInfo, &serviceCount, nullptr);
    if (serviceCount == 0 || serviceCount > 128) {
        return false;
    }

    std::vector<GUID> guids(serviceCount);
    DWORD res = BluetoothEnumerateInstalledServices(radioHandle, &devInfo, &serviceCount, guids.data());
    if (res != ERROR_SUCCESS) {
        return false;
    }

    for (DWORD i = 0; i < serviceCount; ++i) {
        if (IsEqualGUID(guids[i], AudioSinkServiceClass_UUID) ||
            IsEqualGUID(guids[i], HeadsetServiceClass_UUID) ||
            IsEqualGUID(guids[i], HandsfreeServiceClass_UUID)) {
            return true;
        }
    }
    return false;
}

}

AutoConnectManager::~AutoConnectManager() {
    stop();
}

void AutoConnectManager::start(UpdateCallback onUpdate) {
    stop();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        onUpdate_ = std::move(onUpdate);
    }

    HandleGuard stopGuard(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    HandleGuard triggerGuard(CreateEventW(nullptr, FALSE, TRUE, nullptr));
    if (!stopGuard || !triggerGuard) {
        return;
    }

    stopEvent_ = std::move(stopGuard);
    triggerEvent_ = std::move(triggerGuard);
    running_.store(true, std::memory_order_release);

    thread_ = std::thread([this]() {
        workerThreadMain();
    });
}

void AutoConnectManager::stop() {
    if (stopEvent_) {
        SetEvent(stopEvent_.get());
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    stopEvent_.reset();
    triggerEvent_.reset();
    running_.store(false, std::memory_order_release);
}

void AutoConnectManager::setAutoConnectEnabled(bool enabled) noexcept {
    autoConnectEnabled_.store(enabled, std::memory_order_release);
}

void AutoConnectManager::setExcludedNames(std::unordered_set<std::wstring> excludedLowerNames) {
    std::lock_guard<std::mutex> lock(mutex_);
    excludedLowerNames_ = std::move(excludedLowerNames);
}

void AutoConnectManager::triggerScanNow() {
    if (triggerEvent_) {
        SetEvent(triggerEvent_.get());
    }
}

std::vector<BluetoothCandidateInfo> AutoConnectManager::getCandidates() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return candidates_;
}

void AutoConnectManager::workerThreadMain() {
    ComInitGuard com(COINIT_MULTITHREADED);
    std::unordered_map<uint64_t, RetryState> retryStates;

    while (true) {
        scanAndAttemptConnect(retryStates);

        HANDLE handles[2] = { stopEvent_.get(), triggerEvent_.get() };
        DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, kAutoConnectIntervalMs);
        if (waitRes == WAIT_OBJECT_0) {
            break;
        }
    }
}

void AutoConnectManager::scanAndAttemptConnect(std::unordered_map<uint64_t, RetryState>& retryStates) {
    std::vector<HandleGuard> radios;
    BLUETOOTH_FIND_RADIO_PARAMS radioParams{};
    radioParams.dwSize = sizeof(radioParams);

    HANDLE radio = nullptr;
    HBLUETOOTH_RADIO_FIND radioFind = BluetoothFindFirstRadio(&radioParams, &radio);
    if (radioFind) {
        do {
            if (radio) {
                radios.emplace_back(radio);
            }
            radio = nullptr;
        } while (BluetoothFindNextRadio(radioFind, &radio));
        BluetoothFindRadioClose(radioFind);
    }

    HANDLE primaryRadio = radios.empty() ? nullptr : radios.front().get();

    BLUETOOTH_DEVICE_SEARCH_PARAMS searchParams{};
    searchParams.dwSize = sizeof(searchParams);
    searchParams.fReturnAuthenticated = TRUE;
    searchParams.fReturnRemembered = TRUE;
    searchParams.fReturnConnected = TRUE;
    searchParams.fReturnUnknown = FALSE;
    searchParams.fIssueInquiry = FALSE;
    searchParams.cTimeoutMultiplier = 1;
    searchParams.hRadio = nullptr;

    BLUETOOTH_DEVICE_INFO devInfo{};
    devInfo.dwSize = sizeof(devInfo);

    std::vector<BluetoothCandidateInfo> scanned;
    std::unordered_set<std::wstring> excluded;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        excluded = excludedLowerNames_;
    }

    bool allowAutoConnect = autoConnectEnabled_.load(std::memory_order_acquire);
    ULONGLONG nowTick = GetTickCount64();

    HBLUETOOTH_DEVICE_FIND devFind = BluetoothFindFirstDevice(&searchParams, &devInfo);
    if (devFind) {
        do {
            if (WaitForSingleObject(stopEvent_.get(), 0) == WAIT_OBJECT_0) {
                break;
            }

            bool isAudio = DeviceHasAudioSinkService(primaryRadio, devInfo);
            if (!isAudio) {
                devInfo = BLUETOOTH_DEVICE_INFO{};
                devInfo.dwSize = sizeof(devInfo);
                continue;
            }

            BluetoothCandidateInfo candidate;
            candidate.name = devInfo.szName;
            candidate.address = devInfo.Address.ullLong;
            candidate.addressString = FormatBluetoothAddress(devInfo.Address);
            candidate.connected = (devInfo.fConnected != FALSE);
            candidate.hasAudioSinkService = true;

            bool isExcluded = excluded.count(ToLower(candidate.name)) > 0 ||
                              excluded.count(ToLower(candidate.addressString)) > 0;

            if (candidate.connected) {
                retryStates[candidate.address] = RetryState{};
            } else if (allowAutoConnect && !isExcluded) {
                RetryState& state = retryStates[candidate.address];
                if (nowTick >= state.nextAttemptTick) {
                    DWORD res = ERROR_GEN_FAILURE;
                    if (!radios.empty()) {
                        for (const auto& r : radios) {
                            res = BluetoothSetServiceState(r.get(), &devInfo, &AudioSinkServiceClass_UUID, BLUETOOTH_SERVICE_ENABLE);
                            if (res == ERROR_SUCCESS) {
                                break;
                            }
                        }
                    } else {
                        res = BluetoothSetServiceState(nullptr, &devInfo, &AudioSinkServiceClass_UUID, BLUETOOTH_SERVICE_ENABLE);
                    }

                    state.lastError = res;
                    if (res == ERROR_SUCCESS) {
                        candidate.connected = true;
                        state.blockedByWindows = false;
                        state.nextAttemptTick = nowTick + kAutoConnectIntervalMs;
                    } else if (res == ERROR_ACCESS_DENIED || res == ERROR_NOT_SUPPORTED) {
                        state.blockedByWindows = true;
                        state.nextAttemptTick = nowTick + 60000ULL;
                    } else {
                        state.blockedByWindows = false;
                        state.nextAttemptTick = nowTick + kAutoConnectIntervalMs;
                    }
                }
                candidate.blockedByWindows = state.blockedByWindows;
                candidate.lastError = state.lastError;
            }

            scanned.push_back(std::move(candidate));
            devInfo = BLUETOOTH_DEVICE_INFO{};
            devInfo.dwSize = sizeof(devInfo);
        } while (BluetoothFindNextDevice(devFind, &devInfo));
        BluetoothFindDeviceClose(devFind);
    }

    UpdateCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        candidates_ = scanned;
        cb = onUpdate_;
    }
    if (cb) {
        cb(scanned);
    }
}

}
