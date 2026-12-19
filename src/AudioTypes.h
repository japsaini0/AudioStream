#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <windows.h>

namespace audiostream {

constexpr uint32_t kCaptureSampleRate = 48000;
constexpr uint32_t kCaptureChannels = 2;
constexpr uint32_t kRingBufferCapacityFrames = 262144;
constexpr double kBaseJitterBufferMs = 45.0;
constexpr int kMinDelayMs = 0;
constexpr int kMaxDelayMs = 500;
constexpr uint32_t kAutoConnectIntervalMs = 12000;

enum class DeviceStatus {
    Connected,
    WaitingForConnection,
    Streaming,
    Error
};

enum class CaptureMode {
    None,
    ProcessLoopback,
    EndpointLoopbackFallback
};

struct AudioEndpointInfo {
    std::wstring id;
    std::wstring friendlyName;
    std::wstring deviceDesc;
    std::wstring enumeratorName;
    std::wstring instanceId;
    GUID containerId{};
    bool isBluetooth = false;
    bool isHandsFree = false;
    bool isActive = false;
    bool isDefaultRender = false;
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
};

struct DeviceConfig {
    std::wstring id;
    std::wstring name;
    bool enabled = true;
    bool excluded = false;
    bool muted = false;
    float volume = 1.0f;
    int delayMs = 0;
};

struct AppConfig {
    bool autoMode = true;
    bool launchAtStartup = false;
    bool minimizeToTray = true;
    std::vector<DeviceConfig> devices;
};

struct BluetoothCandidateInfo {
    std::wstring name;
    std::wstring addressString;
    uint64_t address = 0;
    bool connected = false;
    bool hasAudioSinkService = false;
    bool blockedByWindows = false;
    DWORD lastError = 0;
};

struct DeviceRuntimeState {
    std::wstring id;
    std::wstring name;
    std::wstring bluetoothAddress;
    bool isBluetooth = false;
    bool isHandsFree = false;
    bool isConnected = false;
    bool isPairedOnly = false;
    bool enabled = false;
    bool excluded = false;
    bool muted = false;
    float volume = 1.0f;
    int delayMs = 0;
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    DeviceStatus status = DeviceStatus::WaitingForConnection;
    std::wstring statusDetail;
};

}
