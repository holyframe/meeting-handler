#include "ZoomMeetingController.h"
#include "ChromeMeetingTab.h"
#include "windows/UiaSupport.h"

#include <QDeadlineTimer>
#include <QScopeGuard>
#include <QSet>
#include <QThread>

using Microsoft::WRL::ComPtr;

namespace
{
using Element = ComPtr<IUIAutomationElement>;

QJsonObject unread(const QString& error)
{
    return {{"ok", false}, {"verified", false}, {"error", error}};
}


QSet<HWND> ownedWindows(HWND browser)
{
    struct Windows {
        HWND owner;
        QSet<HWND> handles;
    } windows{browser, {}};
    EnumThreadWindows(GetWindowThreadProcessId(browser, nullptr), [](HWND window, LPARAM param) -> BOOL {
        auto& found = *reinterpret_cast<Windows*>(param);
        if (IsWindowVisible(window) && GetWindow(window, GW_OWNER) == found.owner)
            found.handles.insert(window);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&windows));
    return windows.handles;
}

ComPtr<IUIAutomationCondition> typeCondition(IUIAutomation* automation, CONTROLTYPEID type)
{
    VARIANT value{};
    value.vt = VT_I4;
    value.lVal = type;
    ComPtr<IUIAutomationCondition> condition;
    automation->CreatePropertyCondition(UIA_ControlTypePropertyId, value, condition.GetAddressOf());
    return condition;
}

// Chrome hosts its tab menu in a separate window owned by the browser.
// Never look through page controls or popups that predate ShowContextMenu.
Element openTabMenu(IUIAutomation* automation, HWND browser, IUIAutomationElement3* tab, HWND& popup)
{
    const auto menuType = typeCondition(automation, UIA_MenuControlTypeId);
    const auto existing = ownedWindows(browser);
    if (!menuType || FAILED(tab->ShowContextMenu())) return {};

    QDeadlineTimer deadline(1200);
    do {
        const auto candidates = ownedWindows(browser) - existing;
        Element found;
        for (const HWND handle : candidates) {
            Element root, menu;
            if (SUCCEEDED(automation->ElementFromHandle(handle, root.GetAddressOf())) && root &&
                SUCCEEDED(root->FindFirst(TreeScope_Subtree, menuType.Get(), menu.GetAddressOf())) && menu) {
                if (found) return {};
                popup = handle;
                found = menu;
            }
        }
        if (found) return found;
        QThread::msleep(40);
    } while (!deadline.hasExpired());
    return {};
}

void dismissMenu(HWND popup, HWND browser)
{
    if (!IsWindowVisible(popup) || GetWindow(popup, GW_OWNER) != browser) return;
    PostMessageW(popup, WM_CANCELMODE, 0, 0);
    QDeadlineTimer deadline(400);
    while (IsWindowVisible(popup) && !deadline.hasExpired())
        QThread::msleep(20);
}

struct SiteCommand {
    Element item;
    bool soundOn;
};

std::optional<SiteCommand> soundCommand(IUIAutomation* automation, IUIAutomationElement* menu)
{
    const auto itemType = typeCondition(automation, UIA_MenuItemControlTypeId);
    ComPtr<IUIAutomationElementArray> items;
    if (!itemType || FAILED(menu->FindAll(TreeScope_Descendants, itemType.Get(), items.GetAddressOf())) || !items)
        return {};

    std::optional<SiteCommand> command;
    int count = 0;
    items->get_Length(&count);
    for (int i = 0; i < count; ++i) {
        Element item;
        if (FAILED(items->GetElement(i, item.GetAddressOf())) || !item) continue;
        const QString name = uia::readStringProperty(item.Get(), UIA_NamePropertyId)
                                 .remove('&').simplified().toLower();
        if (name != "mute site" && name != "unmute site") continue;
        if (command || !uia::readBooleanProperty(item.Get(), UIA_IsEnabledPropertyId)) return {};
        // The menu names the action Chrome offers. "Mute site" means sound is on.
        command = SiteCommand{item, name == "mute site"};
    }
    return command;
}
}

QJsonObject ZoomMeetingController::siteSound(const ManagedMeeting& meeting, std::optional<bool> turnOn,
                                             bool bringToFront) const
{
    ChromeMeetingTab tab(automation_.Get());
    const auto fail = [&](const QString& message) { return tab.withIdentity(unread(message)); };
    QString error;
    if (!tab.open(meeting, bringToFront, error)) return fail(error);
    const HWND browser = tab.window();
    const auto menuForMeeting = [&](HWND& popup) -> Element {
        if (!tab.current()) return {};
        ComPtr<IUIAutomationElement3> context;
        if (FAILED(tab.element()->QueryInterface(IID_PPV_ARGS(context.GetAddressOf())))) return {};
        return openTabMenu(automation_.Get(), browser, context.Get(), popup);
    };

    // Only the first pass may invoke a command. Later passes verify the
    // inverse menu item, even if Chrome takes a moment to update it.
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) QThread::msleep(150);
        HWND popup = nullptr;
        auto menu = menuForMeeting(popup);
        if (!menu && tab.bringToFront()) menu = menuForMeeting(popup);
        if (!menu) return fail("Chrome's tab menu could not be opened. Show the tab strip and try again.");
        auto close = qScopeGuard([&] { dismissMenu(popup, browser); });
        const auto command = soundCommand(automation_.Get(), menu.Get());
        if (!command)
            return fail("Chrome did not offer a single enabled Mute site or Unmute site command.");
        if (!tab.current() || !IsWindowVisible(popup) || GetWindow(popup, GW_OWNER) != browser)
            return fail("Chrome's meeting tab or menu changed during the sound check.");
        if (!turnOn || *turnOn == command->soundOn) {
            dismissMenu(popup, browser);
            close.dismiss();
            if (bringToFront && !tab.bringToFront())
                return fail("Chrome did not keep the selected meeting in front after closing its tab menu.");
            return tab.withIdentity({{"ok", true}, {"verified", true}, {"changed", attempt > 0},
                                     {"soundState", command->soundOn ? "on" : "off"}});
        }
        if (attempt == 0) {
            if (!invokeElement(command->item.Get()))
                return fail("Chrome refused the site sound command.");
            // Invoke can return before Chrome processes it and closes the menu.
            QDeadlineTimer deadline(600);
            while (IsWindowVisible(popup) && !deadline.hasExpired())
                QThread::msleep(20);
        }
    }
    return fail("Chrome did not confirm the requested site sound setting.");
}
