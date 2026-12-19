#include "AudioRenderer.h"
#include "AudioConverter.h"
#include "ComHelpers.h"

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>
#include <vector>

namespace audiostream {

namespace {

HRESULT InitializeSharedRenderer(IMMDevice* device,
                                 Microsoft::WRL::ComPtr<IAudioClient>& outClient,
                                 CoTaskMemPtr<WAVEFORMATEX>& outMixFormat,
                                 WaveFormatDesc& outDesc,
                                 bool& outUseEventCallback) {
    outClient.Reset();
    outMixFormat.reset();
    outUseEventCallback = false;

    HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &outClient);
    if (FAILED(hr) || !outClient) {
        return FAILED(hr) ? hr : E_FAIL;
    }

    hr = outClient->GetMixFormat(outMixFormat.put());
    if (FAILED(hr) || !outMixFormat) {
        outClient.Reset();
        return FAILED(hr) ? hr : E_FAIL;
    }

    outDesc = DescribeWaveFormat(outMixFormat.get());
    if (outDesc.encoding == SampleEncoding::Unsupported || outDesc.sampleRate == 0 || outDesc.channels == 0) {
        outClient.Reset();
        return AUDCLNT_E_UNSUPPORTED_FORMAT;
    }

    REFERENCE_TIME defaultPeriod = 0;
    REFERENCE_TIME minPeriod = 0;
    outClient->GetDevicePeriod(&defaultPeriod, &minPeriod);

    hr = outClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        defaultPeriod,
        0,
        outMixFormat.get(),
        nullptr);

    if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
        UINT32 alignedFrames = 0;
        if (SUCCEEDED(outClient->GetBufferSize(&alignedFrames)) && alignedFrames > 0) {
            REFERENCE_TIME alignedDuration = static_cast<REFERENCE_TIME>(
                (10000000.0 * static_cast<double>(alignedFrames) / static_cast<double>(outDesc.sampleRate)) + 0.5);
            outClient.Reset();
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &outClient);
            if (SUCCEEDED(hr) && outClient) {
                hr = outClient->Initialize(
                    AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                    alignedDuration,
                    0,
                    outMixFormat.get(),
                    nullptr);
            }
        }
    }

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
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        0,
        0,
        outMixFormat.get(),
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
        0,
        400000,
        0,
        outMixFormat.get(),
        nullptr);
    if (SUCCEEDED(hr)) {
        outUseEventCallback = false;
        return S_OK;
    }

    outClient.Reset();
    return hr;
}

std::wstring FormatStreamDetail(const WaveFormatDesc& desc) {
    std::wostringstream oss;
    oss << (desc.sampleRate / 1000) << L"." << ((desc.sampleRate % 1000) / 100) << L" kHz "
        << desc.channels << L"ch";
    return oss.str();
}

}

AudioRenderer::AudioRenderer(std::wstring deviceId,
                             std::wstring deviceName,
                             RingBuffer& ringBuffer,
                             const DeviceManager& deviceManager)
    : deviceId_(std::move(deviceId))
    , deviceName_(std::move(deviceName))
    , ringBuffer_(ringBuffer)
    , deviceManager_(deviceManager) {
}

AudioRenderer::~AudioRenderer() {
    stop();
}

bool AudioRenderer::start(float initialVolume, bool initialMuted, int initialDelayMs, StatusCallback onStatus) {
    stop();

    volume_.store(std::clamp(initialVolume, 0.0f, 1.0f), std::memory_order_release);
    muted_.store(initialMuted, std::memory_order_release);
    delayMs_.store(std::clamp(initialDelayMs, kMinDelayMs, kMaxDelayMs), std::memory_order_release);

    HandleGuard stopGuard(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stopGuard) {
        return false;
    }
    stopEvent_ = std::move(stopGuard);
    running_.store(true, std::memory_order_release);

    thread_ = std::thread([this, onStatus = std::move(onStatus)]() mutable {
        renderThreadMain(std::move(onStatus));
    });
    return true;
}

void AudioRenderer::stop() {
    if (stopEvent_) {
        SetEvent(stopEvent_.get());
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    stopEvent_.reset();
    running_.store(false, std::memory_order_release);
}

void AudioRenderer::setVolume(float volume) noexcept {
    volume_.store(std::clamp(volume, 0.0f, 1.0f), std::memory_order_release);
}

void AudioRenderer::setMuted(bool muted) noexcept {
    muted_.store(muted, std::memory_order_release);
}

void AudioRenderer::setDelayMs(int delayMs) noexcept {
    delayMs_.store(std::clamp(delayMs, kMinDelayMs, kMaxDelayMs), std::memory_order_release);
}

bool AudioRenderer::isRunning() const noexcept {
    return running_.load(std::memory_order_acquire);
}

const std::wstring& AudioRenderer::deviceId() const noexcept {
    return deviceId_;
}

void AudioRenderer::renderThreadMain(StatusCallback onStatus) {
    ComInitGuard com(COINIT_MULTITHREADED);
    MmcssGuard mmcss(L"Pro Audio");

    Microsoft::WRL::ComPtr<IMMDevice> device;
    HRESULT hr = deviceManager_.openDevice(deviceId_, device);
    if (FAILED(hr) || !device) {
        running_.store(false, std::memory_order_release);
        if (onStatus) {
            onStatus(deviceId_, DeviceStatus::WaitingForConnection, L"Endpoint unavailable: " + FormatHResult(hr));
        }
        return;
    }

    Microsoft::WRL::ComPtr<IAudioClient> audioClient;
    CoTaskMemPtr<WAVEFORMATEX> mixFormat;
    WaveFormatDesc dstDesc{};
    bool useEventCallback = false;

    hr = InitializeSharedRenderer(device.Get(), audioClient, mixFormat, dstDesc, useEventCallback);
    if (FAILED(hr) || !audioClient) {
        running_.store(false, std::memory_order_release);
        if (onStatus) {
            bool unplugged = (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == E_NOTFOUND);
            onStatus(deviceId_,
                     unplugged ? DeviceStatus::WaitingForConnection : DeviceStatus::Error,
                     L"Render init failed: " + FormatHResult(hr));
        }
        return;
    }

    UINT32 bufferFrameCount = 0;
    hr = audioClient->GetBufferSize(&bufferFrameCount);
    if (FAILED(hr) || bufferFrameCount == 0) {
        running_.store(false, std::memory_order_release);
        if (onStatus) {
            onStatus(deviceId_, DeviceStatus::Error, L"GetBufferSize failed: " + FormatHResult(hr));
        }
        return;
    }

    Microsoft::WRL::ComPtr<IAudioRenderClient> renderClient;
    hr = audioClient->GetService(IID_PPV_ARGS(&renderClient));
    if (FAILED(hr) || !renderClient) {
        running_.store(false, std::memory_order_release);
        if (onStatus) {
            onStatus(deviceId_, DeviceStatus::Error, L"GetService(IAudioRenderClient) failed: " + FormatHResult(hr));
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

    {
        BYTE* prefillData = nullptr;
        if (SUCCEEDED(renderClient->GetBuffer(bufferFrameCount, &prefillData)) && prefillData) {
            std::memset(prefillData, 0, static_cast<size_t>(bufferFrameCount) * dstDesc.blockAlign);
            renderClient->ReleaseBuffer(bufferFrameCount, 0);
        }
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        running_.store(false, std::memory_order_release);
        if (onStatus) {
            bool unplugged = (hr == AUDCLNT_E_DEVICE_INVALIDATED);
            onStatus(deviceId_,
                     unplugged ? DeviceStatus::WaitingForConnection : DeviceStatus::Error,
                     L"Render Start() failed: " + FormatHResult(hr));
        }
        return;
    }

    if (onStatus) {
        onStatus(deviceId_, DeviceStatus::Streaming, FormatStreamDetail(dstDesc));
    }

    int appliedDelayMs = delayMs_.load(std::memory_order_acquire);
    double targetLeadFrames = (kBaseJitterBufferMs + static_cast<double>(appliedDelayMs)) *
                              (static_cast<double>(kCaptureSampleRate) / 1000.0);
    uint64_t lastGeneration = ringBuffer_.generation();
    double readPos = static_cast<double>(ringBuffer_.writeFrame()) - targetLeadFrames;

    double filteredError = 0.0;
    double integralError = 0.0;
    float currentGain = muted_.load(std::memory_order_acquire) ? 0.0f : volume_.load(std::memory_order_acquire);
    uint32_t fadeInRemaining = dstDesc.sampleRate / 100;
    uint32_t fadeInTotal = std::max<uint32_t>(1, fadeInRemaining);

    std::vector<float> stereoOutBuf;
    const double baseRatio = static_cast<double>(kCaptureSampleRate) / static_cast<double>(dstDesc.sampleRate);

    while (true) {
        if (useEventCallback && readyEvent) {
            HANDLE handles[2] = { stopEvent_.get(), readyEvent.get() };
            DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, 50);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }
        } else {
            DWORD waitRes = WaitForSingleObject(stopEvent_.get(), 10);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }
        }

        UINT32 paddingFrames = 0;
        hr = audioClient->GetCurrentPadding(&paddingFrames);
        if (FAILED(hr)) {
            if (onStatus) {
                bool invalidated = (hr == AUDCLNT_E_DEVICE_INVALIDATED);
                onStatus(deviceId_,
                         invalidated ? DeviceStatus::WaitingForConnection : DeviceStatus::Error,
                         invalidated ? L"Device disconnected" : (L"Padding error: " + FormatHResult(hr)));
            }
            break;
        }

        if (paddingFrames >= bufferFrameCount) {
            continue;
        }
        UINT32 framesToWrite = bufferFrameCount - paddingFrames;

        uint64_t gen = ringBuffer_.generation();
        uint64_t writeFrame = ringBuffer_.writeFrame();

        if (gen != lastGeneration) {
            lastGeneration = gen;
            appliedDelayMs = delayMs_.load(std::memory_order_acquire);
            targetLeadFrames = (kBaseJitterBufferMs + static_cast<double>(appliedDelayMs)) *
                               (static_cast<double>(kCaptureSampleRate) / 1000.0);
            readPos = static_cast<double>(writeFrame) - targetLeadFrames;
            filteredError = 0.0;
            integralError = 0.0;
            fadeInTotal = std::max<uint32_t>(1, dstDesc.sampleRate / 100);
            fadeInRemaining = fadeInTotal;
        } else {
            int desiredDelayMs = delayMs_.load(std::memory_order_acquire);
            if (desiredDelayMs != appliedDelayMs) {
                int deltaMs = desiredDelayMs - appliedDelayMs;
                readPos -= static_cast<double>(deltaMs) * (static_cast<double>(kCaptureSampleRate) / 1000.0);
                appliedDelayMs = desiredDelayMs;
                targetLeadFrames = (kBaseJitterBufferMs + static_cast<double>(appliedDelayMs)) *
                                   (static_cast<double>(kCaptureSampleRate) / 1000.0);
                filteredError = 0.0;
                integralError = 0.0;
                fadeInTotal = std::max<uint32_t>(1, dstDesc.sampleRate / 100);
                fadeInRemaining = fadeInTotal;
            }
        }

        double currentLead = static_cast<double>(writeFrame) - readPos;
        double maxValidLead = static_cast<double>(ringBuffer_.capacityFrames() - 8192);
        if (currentLead > maxValidLead || currentLead < -static_cast<double>(kCaptureSampleRate) * 0.25) {
            readPos = static_cast<double>(writeFrame) - targetLeadFrames;
            filteredError = 0.0;
            integralError = 0.0;
            fadeInTotal = std::max<uint32_t>(1, dstDesc.sampleRate / 100);
            fadeInRemaining = fadeInTotal;
            currentLead = targetLeadFrames;
        }

        double driftAdjust = 0.0;
        if (readPos >= 0.0 && writeFrame > static_cast<uint64_t>(targetLeadFrames) + 128) {
            double errorFrames = currentLead - targetLeadFrames;
            filteredError += 0.02 * (errorFrames - filteredError);
            if (std::abs(filteredError) > static_cast<double>(kCaptureSampleRate) * 0.15) {
                readPos = static_cast<double>(writeFrame) - targetLeadFrames;
                filteredError = 0.0;
                integralError = 0.0;
                fadeInTotal = std::max<uint32_t>(1, dstDesc.sampleRate / 100);
                fadeInRemaining = fadeInTotal;
            } else {
                double dtSec = static_cast<double>(framesToWrite) / static_cast<double>(dstDesc.sampleRate);
                integralError = std::clamp(integralError + filteredError * dtSec, -4000.0, 4000.0);
                driftAdjust = std::clamp(filteredError * 0.000008 + integralError * 0.000002, -0.002, 0.002);
            }
        }

        double step = baseRatio * (1.0 + driftAdjust);
        float targetGain = muted_.load(std::memory_order_acquire) ? 0.0f : volume_.load(std::memory_order_acquire);

        stereoOutBuf.resize(static_cast<size_t>(framesToWrite) * 2);
        for (UINT32 i = 0; i < framesToWrite; ++i) {
            float l = 0.0f;
            float r = 0.0f;
            if (ringBuffer_.tryReadStereoCubic(readPos, writeFrame, l, r)) {
                readPos += step;
            } else if (readPos >= static_cast<double>(writeFrame)) {
                readPos = static_cast<double>(writeFrame);
            } else {
                readPos += step;
            }

            currentGain += (targetGain - currentGain) * 0.01f;
            float fadeScale = 1.0f;
            if (fadeInRemaining > 0) {
                uint32_t done = fadeInTotal - fadeInRemaining;
                fadeScale = static_cast<float>(done) / static_cast<float>(fadeInTotal);
                --fadeInRemaining;
            }

            float gain = currentGain * fadeScale;
            stereoOutBuf[static_cast<size_t>(i) * 2] = l * gain;
            stereoOutBuf[static_cast<size_t>(i) * 2 + 1] = r * gain;
        }

        BYTE* renderData = nullptr;
        hr = renderClient->GetBuffer(framesToWrite, &renderData);
        if (FAILED(hr)) {
            if (onStatus) {
                bool invalidated = (hr == AUDCLNT_E_DEVICE_INVALIDATED);
                onStatus(deviceId_,
                         invalidated ? DeviceStatus::WaitingForConnection : DeviceStatus::Error,
                         invalidated ? L"Device disconnected" : (L"GetBuffer failed: " + FormatHResult(hr)));
            }
            break;
        }

        EncodeStereoFloatToFormat(stereoOutBuf.data(), framesToWrite, dstDesc, renderData);
        hr = renderClient->ReleaseBuffer(framesToWrite, 0);
        if (FAILED(hr)) {
            if (onStatus) {
                bool invalidated = (hr == AUDCLNT_E_DEVICE_INVALIDATED);
                onStatus(deviceId_,
                         invalidated ? DeviceStatus::WaitingForConnection : DeviceStatus::Error,
                         invalidated ? L"Device disconnected" : (L"ReleaseBuffer failed: " + FormatHResult(hr)));
            }
            break;
        }
    }

    audioClient->Stop();
    running_.store(false, std::memory_order_release);
}

}
