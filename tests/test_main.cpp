#include "AppController.h"
#include "AudioCapture.h"
#include "AudioConverter.h"
#include "AudioRenderer.h"
#include "ComHelpers.h"
#include "ConfigStore.h"
#include "DeviceManager.h"
#include "RingBuffer.h"

#include <cmath>
#include <cstdio>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

bool Expect(bool cond, const char* expr) {
    if (!cond) {
        std::cerr << "FAILED: " << expr << "\n";
        return false;
    }
    return true;
}

bool TestRingBufferWraparound() {
    audiostream::RingBuffer rb(8192, 2);
    std::vector<float> chunk(500 * 2);
    uint64_t expectedTotal = 0;

    for (int block = 0; block < 25; ++block) {
        for (int i = 0; i < 500; ++i) {
            float v = static_cast<float>(expectedTotal + i);
            chunk[i * 2] = v;
            chunk[i * 2 + 1] = -v;
        }
        rb.write(chunk.data(), 500);
        expectedTotal += 500;
    }

    if (!Expect(rb.writeFrame() == expectedTotal, "writeFrame matches total frames")) {
        return false;
    }

    uint64_t snap = rb.writeFrame();
    float l = 0.0f;
    float r = 0.0f;
    if (!Expect(rb.tryReadStereoCubic(static_cast<double>(snap - 100) + 0.5, snap, l, r), "tryReadStereoCubic succeeds in valid window")) {
        return false;
    }
    float expectedVal = static_cast<float>(snap - 100) + 0.5f;
    if (!Expect(std::abs(l - expectedVal) < 0.01f && std::abs(r + expectedVal) < 0.01f, "interpolated stereo values accurate")) {
        return false;
    }

    if (!Expect(!rb.tryReadStereoCubic(100.0, snap, l, r), "stale frame outside ring window rejected")) {
        return false;
    }
    if (!Expect(!rb.tryReadStereoCubic(static_cast<double>(snap + 5), snap, l, r), "future frame rejected")) {
        return false;
    }

    uint64_t genBefore = rb.generation();
    rb.reset();
    if (!Expect(rb.generation() == genBefore + 1 && rb.writeFrame() == 0, "reset updates generation and clears writeFrame")) {
        return false;
    }
    return true;
}

bool TestRingBufferConcurrentReaders() {
    audiostream::RingBuffer rb(65536, 2);
    std::atomic<bool> writerDone{ false };
    std::atomic<bool> readerError{ false };

    std::thread writer([&]() {
        std::vector<float> buf(480 * 2);
        uint64_t idx = 0;
        for (int b = 0; b < 60; ++b) {
            for (int i = 0; i < 480; ++i) {
                float val = static_cast<float>(idx + i);
                buf[i * 2] = val;
                buf[i * 2 + 1] = val;
            }
            rb.write(buf.data(), 480);
            idx += 480;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        writerDone.store(true, std::memory_order_release);
    });

    auto readerFn = [&](double lagFrames) {
        double cursor = -lagFrames;
        double prevSample = -1.0;
        while (!writerDone.load(std::memory_order_acquire) || cursor + 4.0 < static_cast<double>(rb.writeFrame())) {
            uint64_t snap = rb.writeFrame();
            if (cursor + 2.0 < static_cast<double>(snap)) {
                float l = 0.0f;
                float r = 0.0f;
                if (rb.tryReadStereoCubic(cursor, snap, l, r)) {
                    if (cursor >= 0.0 && l + 0.5f < static_cast<float>(prevSample)) {
                        readerError.store(true, std::memory_order_release);
                    }
                    if (cursor >= 0.0) {
                        prevSample = l;
                    }
                    cursor += 1.0;
                } else if (cursor < 0.0) {
                    cursor += 1.0;
                }
            } else {
                std::this_thread::yield();
            }
        }
    };

    std::thread r1(readerFn, 240.0);
    std::thread r2(readerFn, 1200.0);
    writer.join();
    r1.join();
    r2.join();

    return Expect(!readerError.load(), "concurrent readers observed monotonic frame sequence");
}

bool TestAudioConverterAndResampler() {
    WAVEFORMATEX wf16{};
    wf16.wFormatTag = WAVE_FORMAT_PCM;
    wf16.nChannels = 2;
    wf16.nSamplesPerSec = 44100;
    wf16.wBitsPerSample = 16;
    wf16.nBlockAlign = 4;
    auto desc16 = audiostream::DescribeWaveFormat(&wf16);
    if (!Expect(desc16.encoding == audiostream::SampleEncoding::Pcm16, "DescribeWaveFormat PCM16")) {
        return false;
    }

    WAVEFORMATEXTENSIBLE wfExt = audiostream::MakeFloat32StereoFormat(48000, 2);
    auto descFloat = audiostream::DescribeWaveFormat(&wfExt.Format);
    if (!Expect(descFloat.encoding == audiostream::SampleEncoding::Float32, "DescribeWaveFormat Float32 extensible")) {
        return false;
    }

    std::vector<float> src = { 0.5f, -0.5f, 0.25f, -0.75f, 0.0f, 0.9f };
    std::vector<BYTE> encoded16(3 * desc16.blockAlign);
    audiostream::EncodeStereoFloatToFormat(src.data(), 3, desc16, encoded16.data());
    std::vector<float> decoded16;
    audiostream::ConvertToStereoFloat(encoded16.data(), 3, desc16, decoded16);
    if (!Expect(decoded16.size() == 6 && std::abs(decoded16[0] - 0.5f) < 0.001f && std::abs(decoded16[3] + 0.75f) < 0.001f,
                "PCM16 encode/decode round-trip")) {
        return false;
    }

    WAVEFORMATEX wf24{};
    wf24.wFormatTag = WAVE_FORMAT_PCM;
    wf24.nChannels = 2;
    wf24.nSamplesPerSec = 48000;
    wf24.wBitsPerSample = 24;
    wf24.nBlockAlign = 6;
    auto desc24 = audiostream::DescribeWaveFormat(&wf24);
    std::vector<BYTE> encoded24(3 * desc24.blockAlign);
    audiostream::EncodeStereoFloatToFormat(src.data(), 3, desc24, encoded24.data());
    std::vector<float> decoded24;
    audiostream::ConvertToStereoFloat(encoded24.data(), 3, desc24, decoded24);
    if (!Expect(std::abs(decoded24[0] - 0.5f) < 0.0001f && std::abs(decoded24[5] - 0.9f) < 0.0001f,
                "PCM24 packed encode/decode round-trip")) {
        return false;
    }

    audiostream::CubicStereoResampler resampler;
    constexpr uint32_t inRate = 44100;
    constexpr uint32_t outRate = 48000;
    constexpr double freq = 1000.0;
    constexpr double twoPi = 6.28318530717958647692;
    std::vector<float> sineIn(4410 * 2);
    for (uint32_t i = 0; i < 4410; ++i) {
        float s = static_cast<float>(0.8 * std::sin(twoPi * freq * static_cast<double>(i) / static_cast<double>(inRate)));
        sineIn[i * 2] = s;
        sineIn[i * 2 + 1] = -s;
    }
    std::vector<float> chunk1;
    std::vector<float> chunk2;
    resampler.process(sineIn.data(), 2000, inRate, outRate, chunk1);
    resampler.process(sineIn.data() + 2000 * 2, 2410, inRate, outRate, chunk2);
    std::vector<float> sineOut;
    sineOut.reserve(chunk1.size() + chunk2.size());
    sineOut.insert(sineOut.end(), chunk1.begin(), chunk1.end());
    sineOut.insert(sineOut.end(), chunk2.begin(), chunk2.end());
    uint32_t outFrames = static_cast<uint32_t>(sineOut.size() / 2);
    if (!Expect(outFrames > 4750 && outFrames <= 4805, "CubicStereoResampler output frame count")) {
        return false;
    }

    double maxErr = 0.0;
    for (uint32_t i = 10; i + 10 < outFrames; ++i) {
        double expected = 0.8 * std::sin(twoPi * freq * static_cast<double>(i) / static_cast<double>(outRate));
        double err = std::abs(static_cast<double>(sineOut[i * 2]) - expected);
        if (err > maxErr) {
            maxErr = err;
        }
    }
    return Expect(maxErr < 0.01, "CubicStereoResampler sine fidelity");
}

bool TestConfigStoreRoundTrip() {
    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempDir);
    std::wstring path = std::wstring(tempDir) + L"audiostream_test_config.json";
    DeleteFileW(path.c_str());

    audiostream::ConfigStore store(path);
    audiostream::AppConfig cfg;
    cfg.autoMode = false;
    cfg.launchAtStartup = true;
    cfg.minimizeToTray = false;

    audiostream::DeviceConfig d1;
    d1.id = L"{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}";
    d1.name = L"Headphones (Sony \"WH-1000XM5\" \x266A)";
    d1.enabled = true;
    d1.excluded = false;
    d1.muted = true;
    d1.volume = 1.5f;
    d1.delayMs = 999;
    cfg.devices.push_back(d1);

    if (!Expect(store.save(cfg), "ConfigStore save")) {
        return false;
    }

    audiostream::AppConfig loaded;
    if (!Expect(store.load(loaded), "ConfigStore load")) {
        DeleteFileW(path.c_str());
        return false;
    }
    DeleteFileW(path.c_str());

    return Expect(loaded.autoMode == false, "autoMode preserved") &&
           Expect(loaded.launchAtStartup == true, "launchAtStartup preserved") &&
           Expect(loaded.minimizeToTray == false, "minimizeToTray preserved") &&
           Expect(loaded.devices.size() == 1, "device count preserved") &&
           Expect(loaded.devices[0].id == d1.id, "device id preserved") &&
           Expect(loaded.devices[0].name == d1.name, "device name escaping & UTF-8 preserved") &&
           Expect(loaded.devices[0].muted == true, "muted preserved") &&
           Expect(std::abs(loaded.devices[0].volume - 1.0f) < 0.001f, "volume clamped to 1.0") &&
           Expect(loaded.devices[0].delayMs == 500, "delayMs clamped to 500");
}

bool TestDeviceManagerClassificationAndEnumeration() {
    bool isBt = false;
    bool isHf = false;
    audiostream::DeviceManager::classifyEndpointProperties(L"BTHENUM", L"BTHENUM\\Dev_1", L"Headphones", L"JBL Flip 6 Stereo", isBt, isHf);
    if (!Expect(isBt && !isHf, "BTHENUM classified as Bluetooth A2DP")) {
        return false;
    }

    audiostream::DeviceManager::classifyEndpointProperties(L"BTHHFENUM", L"BTHHFENUM\\Dev_1", L"Headset", L"Sony Hands-Free AG Audio", isBt, isHf);
    if (!Expect(isBt && isHf, "BTHHFENUM classified as Bluetooth Hands-Free")) {
        return false;
    }

    audiostream::DeviceManager::classifyEndpointProperties(L"HDAUDIO", L"HDAUDIO\\FUNC_01", L"Speakers", L"Realtek(R) Audio", isBt, isHf);
    if (!Expect(!isBt && !isHf, "HDAUDIO classified as wired/local")) {
        return false;
    }

    audiostream::ComInitGuard com(COINIT_MULTITHREADED);
    audiostream::DeviceManager dm;
    HRESULT hr = dm.initialize([]() {});
    if (!Expect(SUCCEEDED(hr), "DeviceManager initialize succeeds on Windows")) {
        return false;
    }
    auto endpoints = dm.enumerateRenderEndpoints();
    std::cout << "  Enumerated render endpoints on host: " << endpoints.size() << "\n";
    dm.shutdown();
    return true;
}

bool TestAudioCaptureSmoke() {
    audiostream::ComInitGuard com(COINIT_MULTITHREADED);
    audiostream::DeviceManager dm;
    if (!Expect(SUCCEEDED(dm.initialize([]() {})), "DeviceManager init for capture smoke")) {
        return false;
    }

    audiostream::RingBuffer rb(audiostream::kRingBufferCapacityFrames, audiostream::kCaptureChannels);
    audiostream::AudioCapture capture;

    std::wstring statusMsg;
    bool started = capture.start(rb, dm, [&](audiostream::CaptureMode, bool, const std::wstring& msg) {
        statusMsg = msg;
    });

    if (!Expect(started, "AudioCapture start succeeds")) {
        dm.shutdown();
        return false;
    }

    std::cout << "  Capture mode active: "
              << (capture.mode() == audiostream::CaptureMode::ProcessLoopback ? "ProcessLoopback" : "EndpointLoopbackFallback")
              << "\n";

    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    uint64_t written = rb.writeFrame();
    std::cout << "  Frames written in 150ms: " << written << "\n";

    capture.stop();
    dm.shutdown();
    return Expect(written > 0, "AudioCapture advances ring buffer frames");
}

bool TestAppControllerLifecycle() {
    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempDir);
    std::wstring path = std::wstring(tempDir) + L"audiostream_ctrl_test.json";
    DeleteFileW(path.c_str());

    audiostream::ComInitGuard com(COINIT_APARTMENTTHREADED);
    audiostream::AppController controller(path);
    if (!Expect(controller.initialize([]() {}), "AppController initialize")) {
        DeleteFileW(path.c_str());
        return false;
    }

    controller.setAutoMode(false);
    if (!Expect(!controller.isAutoMode(), "AppController setAutoMode(false)")) {
        controller.shutdown();
        DeleteFileW(path.c_str());
        return false;
    }

    controller.setAutoMode(true);
    controller.stopManual();
    if (!Expect(controller.isManualStopped(), "AppController stopManual")) {
        controller.shutdown();
        DeleteFileW(path.c_str());
        return false;
    }

    controller.startManual();
    auto devs = controller.getDevicesSnapshot();
    std::cout << "  AppController device snapshot count: " << devs.size() << "\n";
    controller.shutdown();
    DeleteFileW(path.c_str());
    return Expect(!controller.isStreaming(), "AppController stops cleanly on shutdown");
}

}

int wmain() {
    int failures = 0;
    auto run = [&](const char* name, bool (*fn)()) {
        std::cout << "[RUN] " << name << "\n";
        if (fn()) {
            std::cout << "[OK]  " << name << "\n";
        } else {
            std::cout << "[ERR] " << name << "\n";
            ++failures;
        }
    };

    run("RingBufferWraparound", TestRingBufferWraparound);
    run("RingBufferConcurrentReaders", TestRingBufferConcurrentReaders);
    run("AudioConverterAndResampler", TestAudioConverterAndResampler);
    run("ConfigStoreRoundTrip", TestConfigStoreRoundTrip);
    run("DeviceManagerClassificationAndEnumeration", TestDeviceManagerClassificationAndEnumeration);
    run("AudioCaptureSmoke", TestAudioCaptureSmoke);
    run("AppControllerLifecycle", TestAppControllerLifecycle);

    std::cout << (failures == 0 ? "ALL TESTS PASSED\n" : "TESTS FAILED\n");
    return failures == 0 ? 0 : 1;
}
