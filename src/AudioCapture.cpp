#include "AudioCapture.h"
#include "AudioConverter.h"
#include "ComHelpers.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace audiostream {

namespace {

class ActivationCompletionHandler final : public IActivateAudioInterfaceCompletionHandler, public IAgileObject {
public:
    explicit ActivationCompletionHandler(HANDLE doneEvent) noexcept
        : doneEvent_(doneEvent) {
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(IActivateAudioInterfaceCompletionHandler))) {
            *ppvObject = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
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

    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override {
        if (operation) {
            operation->GetActivateResult(&activateResult_, &activatedUnknown_);
        }
        if (doneEvent_) {
            SetEvent(doneEvent_);
        }
        return S_OK;
    }

    HRESULT result() const noexcept { return activateResult_; }
    Microsoft::WRL::ComPtr<IUnknown> interfaceUnknown() const noexcept { return activatedUnknown_; }

private:
    std::atomic<ULONG> refCount_{ 1 };
    HANDLE doneEvent_ = nullptr;
    HRESULT activateResult_ = E_FAIL;
    Microsoft::WRL::ComPtr<IUnknown> activatedUnknown_;
};

HRESULT TryInitializeProcessLoopback(HANDLE stopEvent,
                                     Microsoft::WRL::ComPtr<IAudioClient>& outClient,
                                     WaveFormatDesc& outDesc,
                                     bool& outUseEventCallback) {
    outClient.Reset();
    outUseEventCallback = false;

    AUDIOCLIENT_ACTIVATION_PARAMS params{};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = GetCurrentProcessId();
    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT prop{};
    prop.vt = VT_BLOB;
    prop.blob.cbSize = sizeof(params);
    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    HandleGuard activateEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!activateEvent) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    Microsoft::WRL::ComPtr<ActivationCompletionHandler> handler;
    handler.Attach(new ActivationCompletionHandler(activateEvent.get()));

    Microsoft::WRL::ComPtr<IActivateAudioInterfaceAsyncOperation> asyncOp;
    HRESULT hr = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &prop,
        handler.Get(),
        &asyncOp);
    if (FAILED(hr)) {
        return hr;
    }

    HANDLE waitHandles[2] = { stopEvent, activateEvent.get() };
    DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, 5000);
    if (waitRes == WAIT_OBJECT_0) {
        return E_ABORT;
    }
    if (waitRes != WAIT_OBJECT_0 + 1) {
        return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
    }

    hr = handler->result();
    if (FAILED(hr)) {
        return hr;
    }

    Microsoft::WRL::ComPtr<IUnknown> unknown = handler->interfaceUnknown();
    if (!unknown) {
        return E_NOINTERFACE;
    }

    hr = unknown.As(&outClient);
    if (FAILED(hr) || !outClient) {
        return FAILED(hr) ? hr : E_NOINTERFACE;
    }

    WAVEFORMATEXTENSIBLE fmt = MakeFloat32StereoFormat(kCaptureSampleRate, kCaptureChannels);
    hr = outClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        0,
        0,
        &fmt.Format,
        nullptr);
    if (SUCCEEDED(hr)) {
        outUseEventCallback = true;
        outDesc = DescribeWaveFormat(&fmt.Format);
        return S_OK;
    }

    hr = outClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        0,
        0,
        &fmt.Format,
        nullptr);
    if (SUCCEEDED(hr)) {
        outUseEventCallback = false;
        outDesc = DescribeWaveFormat(&fmt.Format);
        return S_OK;
    }

    outClient.Reset();
    return hr;
}

HRESULT TryInitializeFallbackLoopback(const DeviceManager& deviceManager,
                                      Microsoft::WRL::ComPtr<IAudioClient>& outClient,
                                      WaveFormatDesc& outDesc,
                                      bool& outUseEventCallback,
                                      std::wstring& outEndpointId) {
    outClient.Reset();
    outUseEventCallback = false;
    outEndpointId = deviceManager.getDefaultRenderEndpointId();
    if (outEndpointId.empty()) {
        return E_FAIL;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    HRESULT hr = deviceManager.openDevice(outEndpointId, device);
    if (FAILED(hr) || !device) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &outClient);
    if (FAILED(hr) || !outClient) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    CoTaskMemPtr<WAVEFORMATEX> mixFmt;
    hr = outClient->GetMixFormat(mixFmt.put());
    if (FAILED(hr) || !mixFmt) {
        outClient.Reset();
        return FAILED(hr) ? hr : E_FAIL;
    }

    outDesc = DescribeWaveFormat(mixFmt.get());
    if (outDesc.encoding == SampleEncoding::Unsupported || outDesc.sampleRate == 0 || outDesc.channels == 0) {
        outClient.Reset();
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }

    hr = outClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        0,
        0,
        mixFmt.get(),
        nullptr);
    if (SUCCEEDED(hr)) {
        outUseEventCallback = true;
        return S_OK;
    }

    outClient.Reset();
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &outClient);
    if (FAILED(hr) || !outClient) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    hr = outClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        0,
        0,
        mixFmt.get(),
        nullptr);
    if (SUCCEEDED(hr)) {
        outUseEventCallback = false;
        return S_OK;
    }

    outClient.Reset();
    return hr;
}

}

AudioCapture::~AudioCapture() {
    stop();
}

bool AudioCapture::start(RingBuffer& ringBuffer, const DeviceManager& deviceManager, StatusCallback onStatus) {
    stop();

    HandleGuard stopGuard(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    HandleGuard initDoneGuard(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopGuard || !initDoneGuard) {
        return false;
    }

    stopEvent_ = std::move(stopGuard);
    initSucceeded_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);

    thread_ = std::thread([this, &ringBuffer, &deviceManager, onStatus = std::move(onStatus), initEv = initDoneGuard.get()]() mutable {
        captureThreadMain(&ringBuffer, &deviceManager, std::move(onStatus), initEv);
    });

    WaitForSingleObject(initDoneGuard.get(), 6000);
    return initSucceeded_.load(std::memory_order_acquire);
}

void AudioCapture::stop() {
    if (stopEvent_) {
        SetEvent(stopEvent_.get());
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    stopEvent_.reset();
    running_.store(false, std::memory_order_release);
    mode_.store(CaptureMode::None, std::memory_order_release);
}

bool AudioCapture::isRunning() const noexcept {
    return running_.load(std::memory_order_acquire);
}

CaptureMode AudioCapture::mode() const noexcept {
    return mode_.load(std::memory_order_acquire);
}

std::wstring AudioCapture::fallbackEndpointId() const {
    std::lock_guard<std::mutex> lock(infoMutex_);
    return fallbackEndpointId_;
}

void AudioCapture::captureThreadMain(RingBuffer* ringBuffer,
                                     const DeviceManager* deviceManager,
                                     StatusCallback onStatus,
                                     HANDLE initDoneEvent) {
    ComInitGuard com(COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");

    Microsoft::WRL::ComPtr<IAudioClient> audioClient;
    WaveFormatDesc srcDesc{};
    bool useEventCallback = false;
    CaptureMode activeMode = CaptureMode::None;
    std::wstring fallbackId;

    HRESULT processHr = TryInitializeProcessLoopback(stopEvent_.get(), audioClient, srcDesc, useEventCallback);
    if (SUCCEEDED(processHr)) {
        activeMode = CaptureMode::ProcessLoopback;
    } else {
        HRESULT fallbackHr = TryInitializeFallbackLoopback(*deviceManager, audioClient, srcDesc, useEventCallback, fallbackId);
        if (SUCCEEDED(fallbackHr)) {
            activeMode = CaptureMode::EndpointLoopbackFallback;
        } else {
            {
                std::lock_guard<std::mutex> lock(infoMutex_);
                fallbackEndpointId_.clear();
            }
            mode_.store(CaptureMode::None, std::memory_order_release);
            initSucceeded_.store(false, std::memory_order_release);
            running_.store(false, std::memory_order_release);
            SetEvent(initDoneEvent);
            if (onStatus) {
                onStatus(CaptureMode::None, false,
                         L"Capture failed (process loopback " + FormatHResult(processHr) +
                         L", fallback " + FormatHResult(fallbackHr) + L")");
            }
            return;
        }
    }

    Microsoft::WRL::ComPtr<IAudioCaptureClient> captureClient;
    HRESULT hr = audioClient->GetService(IID_PPV_ARGS(&captureClient));
    if (FAILED(hr) || !captureClient) {
        mode_.store(CaptureMode::None, std::memory_order_release);
        initSucceeded_.store(false, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        SetEvent(initDoneEvent);
        if (onStatus) {
            onStatus(CaptureMode::None, false, L"GetService(IAudioCaptureClient) failed: " + FormatHResult(hr));
        }
        return;
    }

    HandleGuard readyEvent;
    if (useEventCallback) {
        readyEvent.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!readyEvent || FAILED(audioClient->SetEventHandle(readyEvent.get()))) {
            useEventCallback = false;
        }
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        mode_.store(CaptureMode::None, std::memory_order_release);
        initSucceeded_.store(false, std::memory_order_release);
        running_.store(false, std::memory_order_release);
        SetEvent(initDoneEvent);
        if (onStatus) {
            onStatus(CaptureMode::None, false, L"Capture Start() failed: " + FormatHResult(hr));
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(infoMutex_);
        fallbackEndpointId_ = fallbackId;
    }
    mode_.store(activeMode, std::memory_order_release);
    initSucceeded_.store(true, std::memory_order_release);
    SetEvent(initDoneEvent);

    if (onStatus) {
        if (activeMode == CaptureMode::ProcessLoopback) {
            onStatus(activeMode, true, L"Streaming (WASAPI Process Loopback)");
        } else {
            onStatus(activeMode, true, L"Streaming (Endpoint Loopback Fallback - Feedback Risk)");
        }
    }

    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    LARGE_INTEGER lastPacketQpc{};
    QueryPerformanceCounter(&lastPacketQpc);
    LARGE_INTEGER lastIdleQpc = lastPacketQpc;
    bool idleSilenceActive = false;

    CubicStereoResampler resampler;
    std::vector<float> stereoBuf;
    std::vector<float> resampledBuf;

    while (true) {
        DWORD waitResult = WAIT_TIMEOUT;
        if (useEventCallback && readyEvent) {
            HANDLE handles[2] = { stopEvent_.get(), readyEvent.get() };
            waitResult = WaitForMultipleObjects(2, handles, FALSE, 10);
            if (waitResult == WAIT_OBJECT_0) {
                break;
            }
        } else {
            waitResult = WaitForSingleObject(stopEvent_.get(), 10);
            if (waitResult == WAIT_OBJECT_0) {
                break;
            }
        }

        bool receivedPacket = false;
        UINT32 packetLength = 0;
        HRESULT packetHr = captureClient->GetNextPacketSize(&packetLength);

        while (SUCCEEDED(packetHr) && packetLength > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;

            packetHr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
            if (FAILED(packetHr)) {
                break;
            }

            if (numFrames > 0) {
                receivedPacket = true;
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    if (srcDesc.sampleRate == kCaptureSampleRate) {
                        ringBuffer->writeSilence(numFrames);
                    } else {
                        stereoBuf.assign(static_cast<size_t>(numFrames) * 2, 0.0f);
                        resampler.process(stereoBuf.data(), numFrames, srcDesc.sampleRate, kCaptureSampleRate, resampledBuf);
                        if (!resampledBuf.empty()) {
                            ringBuffer->write(resampledBuf.data(), static_cast<uint32_t>(resampledBuf.size() / 2));
                        }
                    }
                } else {
                    ConvertToStereoFloat(data, numFrames, srcDesc, stereoBuf);
                    if (srcDesc.sampleRate == kCaptureSampleRate) {
                        ringBuffer->write(stereoBuf.data(), numFrames);
                    } else {
                        resampler.process(stereoBuf.data(), numFrames, srcDesc.sampleRate, kCaptureSampleRate, resampledBuf);
                        if (!resampledBuf.empty()) {
                            ringBuffer->write(resampledBuf.data(), static_cast<uint32_t>(resampledBuf.size() / 2));
                        }
                    }
                }
            }

            captureClient->ReleaseBuffer(numFrames);
            packetHr = captureClient->GetNextPacketSize(&packetLength);
        }

        if (packetHr == AUDCLNT_E_DEVICE_INVALIDATED) {
            if (onStatus) {
                onStatus(CaptureMode::None, false, L"Capture endpoint invalidated");
            }
            break;
        }

        LARGE_INTEGER nowQpc{};
        QueryPerformanceCounter(&nowQpc);
        if (receivedPacket) {
            lastPacketQpc = nowQpc;
            lastIdleQpc = nowQpc;
            idleSilenceActive = false;
        } else {
            double msSincePacket = static_cast<double>(nowQpc.QuadPart - lastPacketQpc.QuadPart) * 1000.0 /
                                   static_cast<double>(qpcFreq.QuadPart);
            if (msSincePacket >= 20.0) {
                if (!idleSilenceActive) {
                    idleSilenceActive = true;
                    lastIdleQpc = nowQpc;
                    resampler.reset();
                } else {
                    double elapsedSec = static_cast<double>(nowQpc.QuadPart - lastIdleQpc.QuadPart) /
                                        static_cast<double>(qpcFreq.QuadPart);
                    uint32_t silentFrames = static_cast<uint32_t>(std::llround(elapsedSec * kCaptureSampleRate));
                    silentFrames = std::min<uint32_t>(silentFrames, kCaptureSampleRate / 10);
                    if (silentFrames > 0) {
                        ringBuffer->writeSilence(silentFrames);
                        lastIdleQpc.QuadPart += static_cast<LONGLONG>(
                            (static_cast<double>(silentFrames) / static_cast<double>(kCaptureSampleRate)) *
                            static_cast<double>(qpcFreq.QuadPart));
                    }
                }
            }
        }
    }

    audioClient->Stop();
    running_.store(false, std::memory_order_release);
    mode_.store(CaptureMode::None, std::memory_order_release);
}

}
