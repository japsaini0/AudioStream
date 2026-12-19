#pragma once

#include "AudioTypes.h"
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace audiostream {

class DeviceManager {
public:
    using ChangeCallback = std::function<void()>;

    DeviceManager() = default;
    ~DeviceManager();

    DeviceManager(const DeviceManager&) = delete;
    DeviceManager& operator=(const DeviceManager&) = delete;

    HRESULT initialize(ChangeCallback onChange);
    void shutdown();

    std::vector<AudioEndpointInfo> enumerateRenderEndpoints() const;
    HRESULT openDevice(const std::wstring& deviceId, Microsoft::WRL::ComPtr<IMMDevice>& outDevice) const;
    std::wstring getDefaultRenderEndpointId() const;

    static void classifyEndpointProperties(const std::wstring& enumeratorName,
                                           const std::wstring& instanceId,
                                           const std::wstring& deviceDesc,
                                           const std::wstring& friendlyName,
                                           bool& outIsBluetooth,
                                           bool& outIsHandsFree);

private:
    class NotificationClient;

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<IMMNotificationClient> notificationClient_;
    mutable std::mutex callbackMutex_;
    ChangeCallback onChange_;
};

}
