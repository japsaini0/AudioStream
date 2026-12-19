#include "UI.h"

#include <commctrl.h>
#include <shellapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <sstream>

namespace audiostream {

namespace {

constexpr wchar_t kMainWindowClass[] = L"AudioStreamMainWindowClass";
constexpr wchar_t kListPanelClass[] = L"AudioStreamDeviceListClass";

constexpr UINT WM_APP_TRAY = WM_APP + 1;
constexpr UINT WM_APP_SYNC = WM_APP + 2;
constexpr UINT_PTR kReconcileTimerId = 1;
constexpr UINT_PTR kStatusPollTimerId = 2;

constexpr WORD kIdStartBtn = 1001;
constexpr WORD kIdStopBtn = 1002;
constexpr WORD kIdRefreshBtn = 1003;
constexpr WORD kIdAutoModeCheck = 1004;
constexpr WORD kIdStartupCheck = 1005;
constexpr WORD kIdHideTrayBtn = 1006;

constexpr WORD kIdTrayOpen = 2001;
constexpr WORD kIdTrayStart = 2002;
constexpr WORD kIdTrayStop = 2003;
constexpr WORD kIdTrayAutoMode = 2004;
constexpr WORD kIdTrayRefresh = 2005;
constexpr WORD kIdTrayExit = 2006;

constexpr WORD kIdRowBase = 3000;
constexpr WORD kRowStride = 16;
constexpr WORD kOffsetEnable = 0;
constexpr WORD kOffsetExclude = 1;
constexpr WORD kOffsetMute = 2;
constexpr WORD kOffsetVolume = 3;
constexpr WORD kOffsetDelay = 4;

constexpr UINT kTrayIconId = 1;

void CopyTruncatedWide(wchar_t* dst, size_t dstCap, const std::wstring& src) {
    if (!dst || dstCap == 0) {
        return;
    }
    size_t n = std::min(dstCap - 1, src.size());
    std::copy_n(src.data(), n, dst);
    dst[n] = L'\0';
}

UINT QueryWindowDpi(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<GetDpiForWindowFn>(reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForWindow")));
        if (fn && hwnd) {
            UINT d = fn(hwnd);
            if (d > 0) {
                return d;
            }
        }
    }
    HDC hdc = GetDC(hwnd);
    UINT dpi = 96;
    if (hdc) {
        dpi = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
        ReleaseDC(hwnd, hdc);
    }
    return dpi > 0 ? dpi : 96;
}

HICON CreateAppTrayIcon() {
    const int w = 32;
    const int h = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = w;
    bi.bV5Height = -h;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(screenDc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!colorBmp || !bits) {
        if (colorBmp) {
            DeleteObject(colorBmp);
        }
        return LoadIconW(nullptr, IDI_APPLICATION);
    }

    auto* px = static_cast<uint32_t*>(bits);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float dx = (static_cast<float>(x) + 0.5f) - 16.0f;
            float dy = (static_cast<float>(y) + 0.5f) - 16.0f;
            float r = std::sqrt(dx * dx + dy * dy);
            uint32_t col = 0x00000000;
            if (r <= 14.5f) {
                col = 0xFF1967D2;
                if ((x >= 8 && x <= 12 && y >= 12 && y <= 19) ||
                    (x >= 12 && x <= 17 && std::abs(dy) <= (static_cast<float>(x) - 8.0f) * 0.9f)) {
                    col = 0xFFFFFFFF;
                } else if (x > 18 && r >= 6.5f && r <= 9.0f && std::abs(dy) <= 7.0f) {
                    col = 0xFFD2E3FC;
                } else if (x > 20 && r >= 10.5f && r <= 12.8f && std::abs(dy) <= 10.0f) {
                    col = 0xFFFFFFFF;
                }
            }
            px[y * w + x] = col;
        }
    }

    HBITMAP maskBmp = CreateBitmap(w, h, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = maskBmp;
    ii.hbmColor = colorBmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(maskBmp);
    DeleteObject(colorBmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

std::wstring FormatStatusLine(const DeviceRuntimeState& d) {
    switch (d.status) {
    case DeviceStatus::Streaming:
        return d.statusDetail.empty() ? L"Streaming" : (L"Streaming (" + d.statusDetail + L")");
    case DeviceStatus::Connected:
        return d.statusDetail.empty() ? L"Connected" : (L"Connected (" + d.statusDetail + L")");
    case DeviceStatus::WaitingForConnection:
        return d.statusDetail.empty() ? L"Waiting for connection" : d.statusDetail;
    case DeviceStatus::Error:
        return d.statusDetail.empty() ? L"Error" : (L"Error: " + d.statusDetail);
    }
    return L"Unknown";
}

std::wstring FormatDeviceDisplayName(const DeviceRuntimeState& d) {
    std::wstring prefix;
    if (d.isBluetooth && d.isHandsFree) {
        prefix = L"[BT Hands-Free] ";
    } else if (d.isBluetooth) {
        prefix = L"[Bluetooth] ";
    } else {
        prefix = L"[Wired/Local] ";
    }
    return prefix + d.name;
}

COLORREF StatusTextColor(DeviceStatus status) {
    switch (status) {
    case DeviceStatus::Streaming:
        return RGB(20, 128, 60);
    case DeviceStatus::Connected:
        return RGB(24, 90, 188);
    case DeviceStatus::WaitingForConnection:
        return RGB(160, 100, 10);
    case DeviceStatus::Error:
        return RGB(190, 35, 35);
    }
    return RGB(60, 60, 60);
}

}

UI::UI(AppController& controller) : controller_(controller) {}

UI::~UI() {
    removeTrayIcon();
    if (uiFont_) {
        DeleteObject(uiFont_);
    }
    if (boldFont_) {
        DeleteObject(boldFont_);
    }
    if (appIcon_) {
        DestroyIcon(appIcon_);
    }
    if (bgBrush_) {
        DeleteObject(bgBrush_);
    }
    if (cardBrush_) {
        DeleteObject(cardBrush_);
    }
}

bool UI::create(HINSTANCE instance, bool startMinimized) {
    instance_ = instance;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_WIN95_CLASSES | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    appIcon_ = CreateAppTrayIcon();
    bgBrush_ = CreateSolidBrush(RGB(244, 246, 249));
    cardBrush_ = CreateSolidBrush(RGB(255, 255, 255));

    WNDCLASSEXW mainWc{};
    mainWc.cbSize = sizeof(mainWc);
    mainWc.style = CS_HREDRAW | CS_VREDRAW;
    mainWc.lpfnWndProc = &UI::MainWndProc;
    mainWc.hInstance = instance_;
    mainWc.hIcon = appIcon_;
    mainWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    mainWc.hbrBackground = bgBrush_;
    mainWc.lpszClassName = kMainWindowClass;
    RegisterClassExW(&mainWc);

    WNDCLASSEXW listWc{};
    listWc.cbSize = sizeof(listWc);
    listWc.style = CS_HREDRAW | CS_VREDRAW;
    listWc.lpfnWndProc = &UI::ListPanelWndProc;
    listWc.hInstance = instance_;
    listWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    listWc.hbrBackground = cardBrush_;
    listWc.lpszClassName = kListPanelClass;
    RegisterClassExW(&listWc);

    mainHwnd_ = CreateWindowExW(
        0,
        kMainWindowClass,
        L"AudioStream - Multi-Bluetooth Audio Broadcaster",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        780,
        560,
        nullptr,
        nullptr,
        instance_,
        this);
    if (!mainHwnd_) {
        return false;
    }

    dpi_ = QueryWindowDpi(mainHwnd_);
    SetWindowPos(mainHwnd_, nullptr, 0, 0, dpiScale(780), dpiScale(560), SWP_NOMOVE | SWP_NOZORDER);

    updateDpiFont();
    createTopControls();
    layoutControls();
    createTrayIcon();

    SetTimer(mainHwnd_, kStatusPollTimerId, 500, nullptr);
    syncUiFromController();

    if (!startMinimized) {
        ShowWindow(mainHwnd_, SW_SHOW);
        UpdateWindow(mainHwnd_);
    } else {
        ShowWindow(mainHwnd_, SW_HIDE);
    }
    return true;
}

int UI::runMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void UI::postRefresh() {
    if (mainHwnd_) {
        PostMessageW(mainHwnd_, WM_APP_SYNC, 0, 0);
    }
}

int UI::dpiScale(int px) const noexcept {
    return MulDiv(px, static_cast<int>(dpi_), 96);
}

void UI::updateDpiFont() {
    if (uiFont_) {
        DeleteObject(uiFont_);
        uiFont_ = nullptr;
    }
    if (boldFont_) {
        DeleteObject(boldFont_);
        boldFont_ = nullptr;
    }
    int height = -MulDiv(9, static_cast<int>(dpi_), 72);
    uiFont_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    boldFont_ = CreateFontW(height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
}

void UI::createTopControls() {
    auto applyFont = [this](HWND h, bool bold = false) {
        if (h) {
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : uiFont_), TRUE);
        }
    };

    statusLabel_ = CreateWindowExW(0, L"STATIC", L"Initializing...",
                                   WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                   0, 0, 100, 20, mainHwnd_, nullptr, instance_, nullptr);
    startButton_ = CreateWindowExW(0, L"BUTTON", L"Start",
                                   WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                   0, 0, 80, 28, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdStartBtn)), instance_, nullptr);
    stopButton_ = CreateWindowExW(0, L"BUTTON", L"Stop",
                                  WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                  0, 0, 80, 28, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdStopBtn)), instance_, nullptr);
    refreshButton_ = CreateWindowExW(0, L"BUTTON", L"Refresh",
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                     0, 0, 80, 28, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdRefreshBtn)), instance_, nullptr);
    hideTrayButton_ = CreateWindowExW(0, L"BUTTON", L"Minimize to Tray",
                                      WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                      0, 0, 120, 28, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdHideTrayBtn)), instance_, nullptr);
    autoModeCheck_ = CreateWindowExW(0, L"BUTTON", L"Auto mode (auto-select & auto-connect Bluetooth)",
                                     WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                     0, 0, 320, 24, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdAutoModeCheck)), instance_, nullptr);
    startupCheck_ = CreateWindowExW(0, L"BUTTON", L"Launch at startup (minimized)",
                                    WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                    0, 0, 220, 24, mainHwnd_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(kIdStartupCheck)), instance_, nullptr);

    listHwnd_ = CreateWindowExW(WS_EX_CLIENTEDGE, kListPanelClass, L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
                                0, 0, 100, 100, mainHwnd_, nullptr, instance_, this);

    emptyLabel_ = CreateWindowExW(0, L"STATIC",
                                  L"No audio devices found. Pair a Bluetooth speaker/headphones in Windows once, then click Refresh.",
                                  WS_CHILD | SS_CENTER,
                                  0, 0, 400, 40, listHwnd_, nullptr, instance_, nullptr);

    applyFont(statusLabel_, true);
    applyFont(startButton_);
    applyFont(stopButton_);
    applyFont(refreshButton_);
    applyFont(hideTrayButton_);
    applyFont(autoModeCheck_);
    applyFont(startupCheck_);
    applyFont(emptyLabel_);
}

void UI::layoutControls() {
    if (!mainHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(mainHwnd_, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    int pad = dpiScale(12);

    int row1Y = pad;
    int btnW = dpiScale(82);
    int hideW = dpiScale(124);
    int btnH = dpiScale(28);

    int rightX = width - pad - hideW;
    MoveWindow(hideTrayButton_, rightX, row1Y, hideW, btnH, TRUE);
    rightX -= dpiScale(8) + btnW;
    MoveWindow(refreshButton_, rightX, row1Y, btnW, btnH, TRUE);
    rightX -= dpiScale(8) + btnW;
    MoveWindow(stopButton_, rightX, row1Y, btnW, btnH, TRUE);
    rightX -= dpiScale(8) + btnW;
    MoveWindow(startButton_, rightX, row1Y, btnW, btnH, TRUE);

    MoveWindow(statusLabel_, pad, row1Y + dpiScale(4), std::max(dpiScale(100), rightX - pad * 2), dpiScale(22), TRUE);

    int row2Y = row1Y + btnH + dpiScale(8);
    int autoW = dpiScale(340);
    int startW = dpiScale(220);
    MoveWindow(autoModeCheck_, pad, row2Y, autoW, dpiScale(24), TRUE);
    MoveWindow(startupCheck_, std::max(pad + autoW + dpiScale(12), width - pad - startW), row2Y, startW, dpiScale(24), TRUE);

    int listTop = row2Y + dpiScale(30);
    int listW = std::max(dpiScale(200), width - pad * 2);
    int listH = std::max(dpiScale(100), height - listTop - pad);
    MoveWindow(listHwnd_, pad, listTop, listW, listH, TRUE);

    if (emptyLabel_) {
        MoveWindow(emptyLabel_, dpiScale(20), dpiScale(36), std::max(dpiScale(160), listW - dpiScale(40)), dpiScale(40), TRUE);
    }

    int rowH = dpiScale(84);
    int cardW = std::max(dpiScale(480), listW - GetSystemMetrics(SM_CXVSCROLL) - dpiScale(8));
    for (size_t i = 0; i < rows_.size(); ++i) {
        int y = static_cast<int>(i) * rowH - scrollY_;
        auto& r = rows_[i];
        int xLeft = dpiScale(10);
        int topRowY = y + dpiScale(8);
        int botRowY = y + dpiScale(42);

        MoveWindow(r.enableCheck, xLeft, topRowY, dpiScale(20), dpiScale(22), TRUE);
        int excW = dpiScale(78);
        int statusW = dpiScale(230);
        int nameW = std::max(dpiScale(140), cardW - xLeft - dpiScale(28) - statusW - excW - dpiScale(16));
        MoveWindow(r.nameLabel, xLeft + dpiScale(24), topRowY + dpiScale(2), nameW, dpiScale(20), TRUE);
        MoveWindow(r.statusLabel, xLeft + dpiScale(28) + nameW, topRowY + dpiScale(2), statusW, dpiScale(20), TRUE);
        MoveWindow(r.excludeCheck, cardW - excW - dpiScale(6), topRowY, excW, dpiScale(22), TRUE);

        int muteW = dpiScale(72);
        MoveWindow(r.muteButton, xLeft + dpiScale(24), botRowY, muteW, dpiScale(26), TRUE);
        int curX = xLeft + dpiScale(24) + muteW + dpiScale(12);
        int volLblW = dpiScale(28);
        int volValW = dpiScale(40);
        int delLblW = dpiScale(40);
        int delValW = dpiScale(48);
        int slidersSpace = std::max(dpiScale(160), cardW - curX - volLblW - volValW - delLblW - delValW - dpiScale(28));
        int volSliderW = slidersSpace / 2;
        int delSliderW = slidersSpace - volSliderW;

        MoveWindow(r.volumeLabel, curX, botRowY + dpiScale(4), volLblW, dpiScale(20), TRUE);
        curX += volLblW;
        MoveWindow(r.volumeSlider, curX, botRowY, volSliderW, dpiScale(26), TRUE);
        curX += volSliderW + dpiScale(4);
        MoveWindow(r.volumeValueLabel, curX, botRowY + dpiScale(4), volValW, dpiScale(20), TRUE);
        curX += volValW + dpiScale(8);

        MoveWindow(r.delayLabel, curX, botRowY + dpiScale(4), delLblW, dpiScale(20), TRUE);
        curX += delLblW;
        MoveWindow(r.delaySlider, curX, botRowY, delSliderW, dpiScale(26), TRUE);
        curX += delSliderW + dpiScale(4);
        MoveWindow(r.delayValueLabel, curX, botRowY + dpiScale(4), delValW, dpiScale(20), TRUE);
    }

    contentHeight_ = static_cast<int>(rows_.size()) * rowH;
    updateScrollBar(contentHeight_);
}

void UI::updateScrollBar(int contentHeight) {
    if (!listHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(listHwnd_, &rc);
    int page = std::max(1, static_cast<int>(rc.bottom - rc.top));
    int maxScroll = std::max(0, contentHeight - page);
    if (scrollY_ > maxScroll) {
        scrollListTo(maxScroll);
    }

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0;
    si.nMax = std::max(0, contentHeight - 1);
    si.nPage = static_cast<UINT>(page);
    si.nPos = scrollY_;
    SetScrollInfo(listHwnd_, SB_VERT, &si, TRUE);
}

void UI::scrollListTo(int newScrollY) {
    if (!listHwnd_) {
        return;
    }
    RECT rc{};
    GetClientRect(listHwnd_, &rc);
    int page = std::max(1, static_cast<int>(rc.bottom - rc.top));
    int maxScroll = std::max(0, contentHeight_ - page);
    int clamped = std::clamp(newScrollY, 0, maxScroll);
    if (clamped == scrollY_) {
        return;
    }
    scrollY_ = clamped;
    layoutControls();
    InvalidateRect(listHwnd_, nullptr, TRUE);
}

void UI::syncUiFromController() {
    if (!mainHwnd_) {
        return;
    }
    ignoreControlEvents_ = true;

    bool streaming = controller_.isStreaming();
    bool manualStopped = controller_.isManualStopped();
    bool autoMode = controller_.isAutoMode();
    bool startup = controller_.isLaunchAtStartup();
    std::wstring headline = controller_.statusHeadline();
    std::vector<DeviceRuntimeState> devices = controller_.getDevicesSnapshot();

    SetWindowTextW(statusLabel_, headline.c_str());
    EnableWindow(startButton_, (!streaming || manualStopped) ? TRUE : FALSE);
    EnableWindow(stopButton_, (!manualStopped || streaming) ? TRUE : FALSE);
    SendMessageW(autoModeCheck_, BM_SETCHECK, autoMode ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(startupCheck_, BM_SETCHECK, startup ? BST_CHECKED : BST_UNCHECKED, 0);

    bool sameStructure = (devices.size() == rows_.size());
    if (sameStructure) {
        for (size_t i = 0; i < devices.size(); ++i) {
            if (devices[i].id != rows_[i].deviceId) {
                sameStructure = false;
                break;
            }
        }
    }

    if (!sameStructure) {
        rebuildDeviceRows(devices);
    } else {
        updateDeviceRowValues(devices);
    }

    ShowWindow(emptyLabel_, devices.empty() ? SW_SHOW : SW_HIDE);

    if (trayAdded_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mainHwnd_;
        nid.uID = kTrayIconId;
        nid.uFlags = NIF_TIP;
        CopyTruncatedWide(nid.szTip, 128, L"AudioStream - " + headline);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    ignoreControlEvents_ = false;
}

void UI::rebuildDeviceRows(const std::vector<DeviceRuntimeState>& devices) {
    for (const auto& r : rows_) {
        DestroyWindow(r.enableCheck);
        DestroyWindow(r.nameLabel);
        DestroyWindow(r.statusLabel);
        DestroyWindow(r.excludeCheck);
        DestroyWindow(r.muteButton);
        DestroyWindow(r.volumeLabel);
        DestroyWindow(r.volumeSlider);
        DestroyWindow(r.volumeValueLabel);
        DestroyWindow(r.delayLabel);
        DestroyWindow(r.delaySlider);
        DestroyWindow(r.delayValueLabel);
    }
    rows_.clear();

    auto setFont = [this](HWND h, bool bold = false) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : uiFont_), TRUE);
    };

    for (size_t i = 0; i < devices.size(); ++i) {
        WORD baseId = static_cast<WORD>(kIdRowBase + i * kRowStride);
        DeviceRowControls r;
        r.deviceId = devices[i].id;
        r.isBluetooth = devices[i].isBluetooth;

        r.enableCheck = CreateWindowExW(0, L"BUTTON", L"",
                                        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                        0, 0, 20, 20, listHwnd_,
                                        reinterpret_cast<HMENU>(static_cast<UINT_PTR>(baseId + kOffsetEnable)), instance_, nullptr);
        r.nameLabel = CreateWindowExW(0, L"STATIC", L"",
                                      WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                      0, 0, 100, 20, listHwnd_, nullptr, instance_, nullptr);
        r.statusLabel = CreateWindowExW(0, L"STATIC", L"",
                                        WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                        0, 0, 100, 20, listHwnd_, nullptr, instance_, nullptr);
        r.excludeCheck = CreateWindowExW(0, L"BUTTON", L"Exclude",
                                         WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                         0, 0, 70, 20, listHwnd_,
                                         reinterpret_cast<HMENU>(static_cast<UINT_PTR>(baseId + kOffsetExclude)), instance_, nullptr);
        r.muteButton = CreateWindowExW(0, L"BUTTON", L"Mute",
                                       WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       0, 0, 64, 24, listHwnd_,
                                       reinterpret_cast<HMENU>(static_cast<UINT_PTR>(baseId + kOffsetMute)), instance_, nullptr);
        r.volumeLabel = CreateWindowExW(0, L"STATIC", L"Vol:",
                                        WS_CHILD | WS_VISIBLE | SS_LEFT,
                                        0, 0, 28, 20, listHwnd_, nullptr, instance_, nullptr);
        r.volumeSlider = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                         WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
                                         0, 0, 120, 24, listHwnd_,
                                         reinterpret_cast<HMENU>(static_cast<UINT_PTR>(baseId + kOffsetVolume)), instance_, nullptr);
        SendMessageW(r.volumeSlider, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
        r.volumeValueLabel = CreateWindowExW(0, L"STATIC", L"100%",
                                             WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                             0, 0, 40, 20, listHwnd_, nullptr, instance_, nullptr);
        r.delayLabel = CreateWindowExW(0, L"STATIC", L"Delay:",
                                       WS_CHILD | WS_VISIBLE | SS_LEFT,
                                       0, 0, 40, 20, listHwnd_, nullptr, instance_, nullptr);
        r.delaySlider = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
                                        WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
                                        0, 0, 120, 24, listHwnd_,
                                        reinterpret_cast<HMENU>(static_cast<UINT_PTR>(baseId + kOffsetDelay)), instance_, nullptr);
        SendMessageW(r.delaySlider, TBM_SETRANGE, TRUE, MAKELONG(kMinDelayMs, kMaxDelayMs));
        r.delayValueLabel = CreateWindowExW(0, L"STATIC", L"0 ms",
                                            WS_CHILD | WS_VISIBLE | SS_RIGHT,
                                            0, 0, 48, 20, listHwnd_, nullptr, instance_, nullptr);

        setFont(r.enableCheck);
        setFont(r.nameLabel, true);
        setFont(r.statusLabel);
        setFont(r.excludeCheck);
        setFont(r.muteButton);
        setFont(r.volumeLabel);
        setFont(r.volumeValueLabel);
        setFont(r.delayLabel);
        setFont(r.delayValueLabel);

        rows_.push_back(std::move(r));
    }

    updateDeviceRowValues(devices);
    layoutControls();
    InvalidateRect(listHwnd_, nullptr, TRUE);
}

void UI::updateDeviceRowValues(const std::vector<DeviceRuntimeState>& devices) {
    bool autoMode = controller_.isAutoMode();
    HWND focused = GetFocus();

    for (size_t i = 0; i < devices.size() && i < rows_.size(); ++i) {
        const auto& d = devices[i];
        auto& r = rows_[i];
        r.lastStatus = d.status;
        r.isBluetooth = d.isBluetooth;

        SendMessageW(r.enableCheck, BM_SETCHECK, d.enabled ? BST_CHECKED : BST_UNCHECKED, 0);
        EnableWindow(r.enableCheck, (!autoMode && !d.excluded) ? TRUE : FALSE);

        SetWindowTextW(r.nameLabel, FormatDeviceDisplayName(d).c_str());
        SetWindowTextW(r.statusLabel, FormatStatusLine(d).c_str());
        SendMessageW(r.excludeCheck, BM_SETCHECK, d.excluded ? BST_CHECKED : BST_UNCHECKED, 0);
        SetWindowTextW(r.muteButton, d.muted ? L"Unmute" : L"Mute");

        int volPct = std::clamp(static_cast<int>(std::lround(d.volume * 100.0f)), 0, 100);
        if (focused != r.volumeSlider) {
            SendMessageW(r.volumeSlider, TBM_SETPOS, TRUE, volPct);
        }
        SetWindowTextW(r.volumeValueLabel, (std::to_wstring(volPct) + L"%").c_str());

        if (focused != r.delaySlider) {
            SendMessageW(r.delaySlider, TBM_SETPOS, TRUE, d.delayMs);
        }
        SetWindowTextW(r.delayValueLabel, (std::to_wstring(d.delayMs) + L" ms").c_str());
        InvalidateRect(r.statusLabel, nullptr, TRUE);
    }
}

void UI::createTrayIcon() {
    if (!mainHwnd_) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = mainHwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = appIcon_;
    CopyTruncatedWide(nid.szTip, 128, L"AudioStream");
    trayAdded_ = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
}

void UI::removeTrayIcon() {
    if (trayAdded_ && mainHwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mainHwnd_;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded_ = false;
    }
}

void UI::showTrayContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }

    bool streaming = controller_.isStreaming();
    bool autoMode = controller_.isAutoMode();

    AppendMenuW(menu, MF_STRING, kIdTrayOpen, L"Open AudioStream");
    SetMenuDefaultItem(menu, kIdTrayOpen, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (streaming ? MF_GRAYED : MF_ENABLED), kIdTrayStart, L"Start Streaming");
    AppendMenuW(menu, MF_STRING | (streaming ? MF_ENABLED : MF_GRAYED), kIdTrayStop, L"Stop Streaming");
    AppendMenuW(menu, MF_STRING | (autoMode ? MF_CHECKED : MF_UNCHECKED), kIdTrayAutoMode, L"Auto Mode");
    AppendMenuW(menu, MF_STRING, kIdTrayRefresh, L"Refresh Devices");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kIdTrayExit, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(mainHwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, mainHwnd_, nullptr);
    PostMessageW(mainHwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void UI::showMainWindow() {
    ShowWindow(mainHwnd_, SW_RESTORE);
    SetForegroundWindow(mainHwnd_);
}

void UI::hideToTray() {
    ShowWindow(mainHwnd_, SW_HIDE);
}

void UI::handleCommand(WORD id, WORD code, HWND ctrl) {
    if (ignoreControlEvents_) {
        return;
    }

    switch (id) {
    case kIdStartBtn:
    case kIdTrayStart:
        controller_.startManual();
        return;
    case kIdStopBtn:
    case kIdTrayStop:
        controller_.stopManual();
        return;
    case kIdRefreshBtn:
    case kIdTrayRefresh:
        controller_.refreshDevices();
        return;
    case kIdHideTrayBtn:
        hideToTray();
        return;
    case kIdAutoModeCheck:
        if (code == BN_CLICKED) {
            bool checked = (SendMessageW(autoModeCheck_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            controller_.setAutoMode(checked);
        }
        return;
    case kIdTrayAutoMode:
        controller_.setAutoMode(!controller_.isAutoMode());
        return;
    case kIdStartupCheck:
        if (code == BN_CLICKED) {
            bool checked = (SendMessageW(startupCheck_, BM_GETCHECK, 0, 0) == BST_CHECKED);
            controller_.setLaunchAtStartup(checked);
        }
        return;
    case kIdTrayOpen:
        showMainWindow();
        return;
    case kIdTrayExit:
        exiting_ = true;
        DestroyWindow(mainHwnd_);
        return;
    default:
        break;
    }

    if (id >= kIdRowBase) {
        size_t rowIdx = static_cast<size_t>((id - kIdRowBase) / kRowStride);
        WORD offset = static_cast<WORD>((id - kIdRowBase) % kRowStride);
        if (rowIdx < rows_.size()) {
            const std::wstring& devId = rows_[rowIdx].deviceId;
            if (offset == kOffsetEnable && code == BN_CLICKED) {
                bool checked = (SendMessageW(ctrl, BM_GETCHECK, 0, 0) == BST_CHECKED);
                controller_.setDeviceEnabled(devId, checked);
            } else if (offset == kOffsetExclude && code == BN_CLICKED) {
                bool checked = (SendMessageW(ctrl, BM_GETCHECK, 0, 0) == BST_CHECKED);
                controller_.setDeviceExcluded(devId, checked);
            } else if (offset == kOffsetMute && code == BN_CLICKED) {
                auto devs = controller_.getDevicesSnapshot();
                for (const auto& d : devs) {
                    if (d.id == devId) {
                        controller_.setDeviceMuted(devId, !d.muted);
                        break;
                    }
                }
                syncUiFromController();
            }
        }
    }
}

void UI::handleScrollSlider(HWND slider) {
    if (ignoreControlEvents_ || !slider) {
        return;
    }
    for (const auto& r : rows_) {
        if (slider == r.volumeSlider) {
            int pos = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
            controller_.setDeviceVolume(r.deviceId, static_cast<float>(pos) / 100.0f);
            SetWindowTextW(r.volumeValueLabel, (std::to_wstring(pos) + L"%").c_str());
            return;
        }
        if (slider == r.delaySlider) {
            int pos = static_cast<int>(SendMessageW(slider, TBM_GETPOS, 0, 0));
            controller_.setDeviceDelayMs(r.deviceId, pos);
            SetWindowTextW(r.delayValueLabel, (std::to_wstring(pos) + L" ms").c_str());
            return;
        }
    }
}

LRESULT CALLBACK UI::MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    UI* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<UI*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->mainHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<UI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleMainMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK UI::ListPanelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    UI* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<UI*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<UI*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleListMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT UI::handleMainMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
        createTrayIcon();
        return 0;
    }

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED && controller_.isMinimizeToTray()) {
            hideToTray();
            return 0;
        }
        layoutControls();
        return 0;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = dpiScale(640);
        mmi->ptMinTrackSize.y = dpiScale(360);
        return 0;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        updateDpiFont();
        auto apply = [this](HWND h, bool bold = false) {
            if (h) {
                SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? boldFont_ : uiFont_), TRUE);
            }
        };
        apply(statusLabel_, true);
        apply(startButton_);
        apply(stopButton_);
        apply(refreshButton_);
        apply(hideTrayButton_);
        apply(autoModeCheck_);
        apply(startupCheck_);
        apply(emptyLabel_);
        for (const auto& r : rows_) {
            apply(r.enableCheck);
            apply(r.nameLabel, true);
            apply(r.statusLabel);
            apply(r.excludeCheck);
            apply(r.muteButton);
            apply(r.volumeLabel);
            apply(r.volumeValueLabel);
            apply(r.delayLabel);
            apply(r.delayValueLabel);
        }
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(mainHwnd_, nullptr,
                     suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        layoutControls();
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        HWND ctrl = reinterpret_cast<HWND>(lParam);
        if (ctrl == statusLabel_) {
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, controller_.isStreaming() ? RGB(20, 128, 60) : RGB(60, 65, 75));
            return reinterpret_cast<LRESULT>(bgBrush_);
        }
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(32, 36, 44));
        return reinterpret_cast<LRESULT>(bgBrush_);
    }

    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkMode(hdc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(bgBrush_);
    }

    case WM_COMMAND:
        handleCommand(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
        return 0;

    case WM_APP_TRAY:
        if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
            showMainWindow();
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            showTrayContextMenu();
        }
        return 0;

    case WM_APP_SYNC:
        if (!reconcileQueued_.exchange(true)) {
            SetTimer(mainHwnd_, kReconcileTimerId, 150, nullptr);
        }
        return 0;

    case WM_TIMER:
        if (wParam == kReconcileTimerId) {
            KillTimer(mainHwnd_, kReconcileTimerId);
            reconcileQueued_.store(false);
            controller_.reconcile();
            syncUiFromController();
            return 0;
        }
        if (wParam == kStatusPollTimerId) {
            syncUiFromController();
            return 0;
        }
        break;

    case WM_CLOSE:
        if (!exiting_ && controller_.isMinimizeToTray()) {
            hideToTray();
            return 0;
        }
        DestroyWindow(mainHwnd_);
        return 0;

    case WM_DESTROY:
        KillTimer(mainHwnd_, kReconcileTimerId);
        KillTimer(mainHwnd_, kStatusPollTimerId);
        removeTrayIcon();
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(mainHwnd_, msg, wParam, lParam);
}

LRESULT UI::handleListMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_COMMAND:
        handleCommand(LOWORD(wParam), HIWORD(wParam), reinterpret_cast<HWND>(lParam));
        return 0;

    case WM_HSCROLL:
        handleScrollSlider(reinterpret_cast<HWND>(lParam));
        return 0;

    case WM_VSCROLL: {
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_ALL;
        GetScrollInfo(listHwnd_, SB_VERT, &si);
        int y = si.nPos;
        switch (LOWORD(wParam)) {
        case SB_LINEUP: y -= dpiScale(24); break;
        case SB_LINEDOWN: y += dpiScale(24); break;
        case SB_PAGEUP: y -= static_cast<int>(si.nPage); break;
        case SB_PAGEDOWN: y += static_cast<int>(si.nPage); break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: y = si.nTrackPos; break;
        default: break;
        }
        scrollListTo(y);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        scrollListTo(scrollY_ - (delta / WHEEL_DELTA) * dpiScale(42));
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        HWND ctrl = reinterpret_cast<HWND>(lParam);
        SetBkMode(hdc, TRANSPARENT);
        COLORREF textCol = RGB(32, 36, 44);
        for (const auto& r : rows_) {
            if (ctrl == r.statusLabel) {
                textCol = StatusTextColor(r.lastStatus);
                break;
            }
            if (ctrl == r.nameLabel && r.isBluetooth) {
                textCol = RGB(18, 64, 140);
                break;
            }
        }
        SetTextColor(hdc, textCol);
        return reinterpret_cast<LRESULT>(cardBrush_);
    }

    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetBkMode(hdc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(cardBrush_);
    }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(listHwnd_, &ps);
        RECT rc{};
        GetClientRect(listHwnd_, &rc);
        FillRect(hdc, &rc, cardBrush_);

        HPEN pen = CreatePen(PS_SOLID, 1, RGB(224, 228, 235));
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        int rowH = dpiScale(84);
        for (size_t i = 0; i < rows_.size(); ++i) {
            int lineY = static_cast<int>(i + 1) * rowH - scrollY_ - 1;
            MoveToEx(hdc, dpiScale(8), lineY, nullptr);
            LineTo(hdc, rc.right - dpiScale(8), lineY);
        }
        SelectObject(hdc, oldPen);
        DeleteObject(pen);
        EndPaint(listHwnd_, &ps);
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(listHwnd_, msg, wParam, lParam);
}

}
