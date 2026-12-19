#pragma once

#include "AppController.h"
#include <windows.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace audiostream {

class UI {
public:
    explicit UI(AppController& controller);
    ~UI();

    UI(const UI&) = delete;
    UI& operator=(const UI&) = delete;

    bool create(HINSTANCE instance, bool startMinimized);
    int runMessageLoop();
    void postRefresh();

private:
    struct DeviceRowControls {
        std::wstring deviceId;
        HWND enableCheck = nullptr;
        HWND nameLabel = nullptr;
        HWND statusLabel = nullptr;
        HWND excludeCheck = nullptr;
        HWND muteButton = nullptr;
        HWND volumeLabel = nullptr;
        HWND volumeSlider = nullptr;
        HWND volumeValueLabel = nullptr;
        HWND delayLabel = nullptr;
        HWND delaySlider = nullptr;
        HWND delayValueLabel = nullptr;
        DeviceStatus lastStatus = DeviceStatus::WaitingForConnection;
        bool isBluetooth = false;
    };

    static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ListPanelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT handleMainMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleListMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void createTopControls();
    void updateDpiFont();
    void layoutControls();
    void syncUiFromController();
    void rebuildDeviceRows(const std::vector<DeviceRuntimeState>& devices);
    void updateDeviceRowValues(const std::vector<DeviceRuntimeState>& devices);
    void updateScrollBar(int contentHeight);
    void scrollListTo(int newScrollY);

    void createTrayIcon();
    void removeTrayIcon();
    void showTrayContextMenu();
    void showMainWindow();
    void hideToTray();

    int dpiScale(int px) const noexcept;
    void handleCommand(WORD id, WORD code, HWND ctrl);
    void handleScrollSlider(HWND slider);

    AppController& controller_;
    HINSTANCE instance_ = nullptr;
    HWND mainHwnd_ = nullptr;
    HWND listHwnd_ = nullptr;
    HWND statusLabel_ = nullptr;
    HWND startButton_ = nullptr;
    HWND stopButton_ = nullptr;
    HWND refreshButton_ = nullptr;
    HWND autoModeCheck_ = nullptr;
    HWND startupCheck_ = nullptr;
    HWND hideTrayButton_ = nullptr;
    HWND emptyLabel_ = nullptr;

    HFONT uiFont_ = nullptr;
    HFONT boldFont_ = nullptr;
    HICON appIcon_ = nullptr;
    HBRUSH bgBrush_ = nullptr;
    HBRUSH cardBrush_ = nullptr;

    UINT dpi_ = 96;
    UINT taskbarCreatedMsg_ = 0;
    int scrollY_ = 0;
    int contentHeight_ = 0;
    bool trayAdded_ = false;
    bool exiting_ = false;
    bool ignoreControlEvents_ = false;
    std::atomic<bool> reconcileQueued_{ false };

    std::vector<DeviceRowControls> rows_;
};

}
