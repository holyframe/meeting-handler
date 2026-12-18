#include <windows.h>

// A GUI-subsystem executable keeps the shell from opening Windows Terminal
// alongside the window the launcher is supposed to discover.
namespace {
LRESULT CALLBACK fixtureProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_TIMER) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    WNDCLASSW type{};
    type.hInstance = instance;
    type.lpfnWndProc = fixtureProc;
    type.lpszClassName = L"MeetingHandlerLauncherFixture";
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    if (!RegisterClassW(&type)) return 1;
    const auto window = CreateWindowW(type.lpszClassName, L"Launcher fixture", WS_OVERLAPPEDWINDOW,
                                      20, 25, 230, 140, nullptr, nullptr, instance, nullptr);
    if (!window || !SetTimer(window, 1, 30000, nullptr)) return 1;
    ShowWindow(window, SW_SHOWNORMAL);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}
