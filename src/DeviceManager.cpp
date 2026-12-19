#include "DeviceManager.h"
#include "ComHelpers.h"

#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <vector>

namespace audiostream {

namespace {

std::wstring ReadPropertyString(IPropertyStore* store, const PROPERTYKEY& key) {
    if (!store) {
        return {};
    }
    PropVariantGuard prop;
    if (FAILED(store->GetValue(key, prop.put()))) {
        return {};
    }
    if (prop.get().vt == VT_LPWSTR && prop.get().pwszVal) {
        return prop.get().pwszVal;
    }
    return {};
}

GUID ReadPropertyGuid(IPropertyStore* store, const PROPERTYKEY& key) {
    GUID guid{};
    if (!store) {
        return guid;
    }
    PropVariantGuard prop;
    if (FAILED(store->GetValue(key, prop.put()))) {
        return guid;
    }
    if (prop.get().vt == VT_CLSID && prop.get().puuid) {
        return *prop.get().puuid;
    }
    return guid;
}

bool ContainsInsensitive(const std::wstring& haystack, const std::wstring& needle) {
    return ToLower(haystack).find(ToLower(needle)) != std::wstring::npos;
}

}

class DeviceManager::NotificationClient final : public IMMNotificationClient, public IAgileObject {
public:
    explicit NotificationClient(std::function<void()> onNotify)
        : onNotify_(std::move(onNotify)) {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IMMNotificationClient)) {
            *ppvObject = static_cast<IMMNotificationClient*>(this);
        } else if (IsEqualIID(riid, IID_IAgileObject)) {
            *ppvObject = static_cast<IAgileObject*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG remaining = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override {
        trigger();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        trigger();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override {
        trigger();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole, LPCWSTR) override {
        if (flow == eRender) {
            trigger();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override {
        trigger();
        return S_OK;
    }

    void detach() {
        std::lock_guard<std::mutex> lock(mutex_);
        onNotify_ = nullptr;
    }

private:
    void trigger() {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cb = onNotify_;
        }
        if (cb) {
            cb();
        }
    }

    std::atomic<ULONG> refCount_{ 1 };
    std::mutex mutex_;
    std::function<void()> onNotify_;
};

DeviceManager::~DeviceManager() {
    shutdown();
}

HRESULT DeviceManager::initialize(ChangeCallback onChange) {
    shutdown();

    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        onChange_ = std::move(onChange);
    }

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(&enumerator_));
    if (FAILED(hr)) {
        return hr;
    }

    auto* client = new NotificationClient([this]() {
        ChangeCallback cb;
        {
            std::lock_guard<std::mutex> lock(callbackMutex_);
            cb = onChange_;
        }
        if (cb) {
            cb();
        }
    });
    notificationClient_.Attach(client);

    hr = enumerator_->RegisterEndpointNotificationCallback(notificationClient_.Get());
    if (FAILED(hr)) {
        client->detach();
        notificationClient_.Reset();
        enumerator_.Reset();
        return hr;
    }

    return S_OK;
}

void DeviceManager::shutdown() {
    if (enumerator_ && notificationClient_) {
        enumerator_->UnregisterEndpointNotificationCallback(notificationClient_.Get());
    }
    if (notificationClient_) {
        static_cast<NotificationClient*>(notificationClient_.Get())->detach();
        notificationClient_.Reset();
    }
    enumerator_.Reset();
    std::lock_guard<std::mutex> lock(callbackMutex_);
    onChange_ = nullptr;
}

void DeviceManager::classifyEndpointProperties(const std::wstring& enumeratorName,
                                               const std::wstring& instanceId,
                                               const std::wstring& deviceDesc,
                                               const std::wstring& friendlyName,
                                               bool& outIsBluetooth,
                                               bool& outIsHandsFree) {
    std::wstring enumLower = ToLower(enumeratorName);
    std::wstring instLower = ToLower(instanceId);

    outIsBluetooth =
        enumLower == L"bthenum" ||
        enumLower == L"bthhfenum" ||
        enumLower == L"bthle" ||
        enumLower == L"bthledevice" ||
        enumLower.rfind(L"bth", 0) == 0 ||
        instLower.find(L"bthenum\\") != std::wstring::npos ||
        instLower.find(L"bthhfenum\\") != std::wstring::npos ||
        instLower.find(L"bthle\\") != std::wstring::npos;

    outIsHandsFree =
        enumLower == L"bthhfenum" ||
        instLower.find(L"bthhfenum\\") != std::wstring::npos ||
        (outIsBluetooth && (ContainsInsensitive(deviceDesc, L"hands-free") ||
                            ContainsInsensitive(friendlyName, L"hands-free") ||
                            ContainsInsensitive(friendlyName, L"ag audio")));
}

std::wstring DeviceManager::getDefaultRenderEndpointId() const {
    if (!enumerator_) {
        return {};
    }
    Microsoft::WRL::ComPtr<IMMDevice> defaultDev;
    if (FAILED(enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &defaultDev)) || !defaultDev) {
        return {};
    }
    CoTaskMemPtr<wchar_t> id;
    if (FAILED(defaultDev->GetId(id.put())) || !id) {
        return {};
    }
    return id.get();
}

std::vector<AudioEndpointInfo> DeviceManager::enumerateRenderEndpoints() const {
    std::vector<AudioEndpointInfo> result;
    if (!enumerator_) {
        return result;
    }

    std::wstring defaultId = getDefaultRenderEndpointId();

    Microsoft::WRL::ComPtr<IMMDeviceCollection> collection;
    HRESULT hr = enumerator_->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, &collection);
    if (FAILED(hr) || !collection) {
        return result;
    }

    UINT count = 0;
    if (FAILED(collection->GetCount(&count))) {
        return result;
    }

    for (UINT i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<IMMDevice> device;
        if (FAILED(collection->Item(i, &device)) || !device) {
            continue;
        }

        DWORD state = 0;
        if (FAILED(device->GetState(&state))) {
            continue;
        }

        CoTaskMemPtr<wchar_t> rawId;
        if (FAILED(device->GetId(rawId.put())) || !rawId) {
            continue;
        }

        AudioEndpointInfo info;
        info.id = rawId.get();
        info.isActive = (state == DEVICE_STATE_ACTIVE);
        info.isDefaultRender = (!defaultId.empty() && info.id == defaultId);

        Microsoft::WRL::ComPtr<IPropertyStore> store;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store) {
            info.friendlyName = ReadPropertyString(store.Get(), PKEY_Device_FriendlyName);
            info.deviceDesc = ReadPropertyString(store.Get(), PKEY_Device_DeviceDesc);
            info.enumeratorName = ReadPropertyString(store.Get(), PKEY_Device_EnumeratorName);
            info.instanceId = ReadPropertyString(store.Get(), PKEY_Device_InstanceId);
            info.containerId = ReadPropertyGuid(store.Get(), PKEY_Device_ContainerId);
        }

        if (info.friendlyName.empty()) {
            info.friendlyName = info.deviceDesc.empty() ? info.id : info.deviceDesc;
        }

        classifyEndpointProperties(info.enumeratorName,
                                   info.instanceId,
                                   info.deviceDesc,
                                   info.friendlyName,
                                   info.isBluetooth,
                                   info.isHandsFree);

        if (!info.isActive && (!info.isBluetooth || info.isHandsFree)) {
            continue;
        }

        if (info.isActive) {
            Microsoft::WRL::ComPtr<IAudioClient> client;
            if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) && client) {
                CoTaskMemPtr<WAVEFORMATEX> mixFmt;
                if (SUCCEEDED(client->GetMixFormat(mixFmt.put())) && mixFmt) {
                    info.sampleRate = mixFmt->nSamplesPerSec;
                    info.channels = mixFmt->nChannels;
                }
            }
        }

        result.push_back(std::move(info));
    }

    return result;
}

HRESULT DeviceManager::openDevice(const std::wstring& deviceId, Microsoft::WRL::ComPtr<IMMDevice>& outDevice) const {
    outDevice.Reset();
    if (!enumerator_) {
        return E_NOT_VALID_STATE;
    }
    return enumerator_->GetDevice(deviceId.c_str(), &outDevice);
}

}
