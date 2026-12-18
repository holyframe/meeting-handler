#include "WindowActivation.h"
#include <shobjidl.h>
#include <shellapi.h>
#include <propkey.h>
#include <wrl/client.h>

namespace window_activation {
QString applicationId(HWND window)
{
    Microsoft::WRL::ComPtr<IPropertyStore> properties;
    if (FAILED(SHGetPropertyStoreForWindow(window, IID_PPV_ARGS(properties.GetAddressOf())))) return {};
    PROPVARIANT value{};
    QString id;
    if (SUCCEEDED(properties->GetValue(PKEY_AppUserModel_ID, &value)) && value.vt == VT_LPWSTR)
        id = QString::fromWCharArray(value.pwszVal);
    PropVariantClear(&value);
    return id;
}

bool isForeground(HWND window)
{
    const HWND foreground = GetForegroundWindow();
    return window && foreground && GetAncestor(foreground, GA_ROOT) == window;
}

bool restore(HWND window)
{
    if (!IsWindow(window) || IsHungAppWindow(window)) return false;
    if (!IsIconic(window)) return true;
    ShowWindowAsync(window, SW_RESTORE);
    const auto deadline = GetTickCount64() + 800;
    while (IsIconic(window) && GetTickCount64() < deadline) Sleep(20);
    return IsWindow(window) && !IsIconic(window);
}

bool bringToFront(HWND window)
{
    if (!restore(window)) return false;
    if (isForeground(window)) return true;
    const auto waitForWindow = [window](DWORD milliseconds) {
        const auto deadline = GetTickCount64() + milliseconds;
        while (!isForeground(window) && GetTickCount64() < deadline) Sleep(20);
        return isForeground(window);
    };
    if (SetForegroundWindow(window) && waitForWindow(200)) return true;

    // The user's click may have been received on a different input queue
    // before the UI Automation worker finished selecting the tab.
    const HWND foreground = GetForegroundWindow();
    if (foreground && IsHungAppWindow(foreground)) return false;
    const DWORD current = GetCurrentThreadId();
    const DWORD active = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD target = GetWindowThreadProcessId(window, nullptr);
    MSG message;
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
    const bool attachedActive = active && active != current && AttachThreadInput(current, active, TRUE);
    const bool attachedTarget = target && target != active && target != current && AttachThreadInput(current, target, TRUE);
    BringWindowToTop(window);
    SetForegroundWindow(window);
    if (attachedTarget) AttachThreadInput(current, target, FALSE);
    if (attachedActive) AttachThreadInput(current, active, FALSE);
    return waitForWindow(700);
}
}
