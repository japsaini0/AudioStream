#include "AppController.h"
#include "ComHelpers.h"
#include "UI.h"

#include <windows.h>
#include <cstring>

namespace {

void EnablePerMonitorDpiAwareness() {
    using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        auto fn = reinterpret_cast<SetDpiCtxFn>(reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (fn && fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
            return;
        }
    }
    SetProcessDPIAware();
}

bool HasCommandLineFlag(const wchar_t* cmdLine, const wchar_t* flag) {
    return cmdLine && flag && wcsstr(cmdLine, flag) != nullptr;
}

}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR cmdLine, int) {
    EnablePerMonitorDpiAwareness();

    audiostream::HandleGuard singleInstanceMutex(CreateMutexW(nullptr, TRUE, L"Local\\AudioStream_SingleInstance_Mutex"));
    if (singleInstanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(L"AudioStreamMainWindowClass", nullptr);
        if (existing) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        return 0;
    }

    audiostream::ComInitGuard comInit(COINIT_APARTMENTTHREADED);
    if (!comInit.ok()) {
        return 1;
    }

    audiostream::AppController controller;
    audiostream::UI ui(controller);

    bool startMinimized = HasCommandLineFlag(cmdLine, L"--minimized");
    if (!ui.create(instance, startMinimized)) {
        return 1;
    }

    controller.initialize([&ui]() {
        ui.postRefresh();
    });

    int exitCode = ui.runMessageLoop();
    controller.shutdown();
    return exitCode;
}
