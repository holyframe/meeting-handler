#include "ZoomMeetingController.h"
#include "ManagedMeeting.h"
#include "windows/ActiveTabPicker.h"
#include "windows/UiaSupport.h"

#include <QDeadlineTimer>
#include <QScopeGuard>
#include <QSet>
#include <QThread>
#include <QUrl>

using Microsoft::WRL::ComPtr;

namespace
{
using Element = ComPtr<IUIAutomationElement>;

QJsonObject unread(const QString& error)
{
    return {{"ok", false}, {"verified", false}, {"error", error}};
}

Element selectedTab(const uia::BrowserUi& ui)
{
    Element selected;
    for (const auto& tab : ui.tabItems) {
        if (!uia::readBooleanProperty(tab.Get(), UIA_SelectionItemIsSelectedPropertyId)) continue;
        if (selected) return {};
        selected = tab;
    }
    return selected;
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
        if (candidates.size() == 1) {
            const HWND handle = *candidates.begin();
            Element root, menu;
            if (SUCCEEDED(automation->ElementFromHandle(handle, root.GetAddressOf())) && root &&
                SUCCEEDED(root->FindFirst(TreeScope_Subtree, menuType.Get(), menu.GetAddressOf())) && menu) {
                popup = handle;
                return menu;
            }
        }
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

QJsonObject ZoomMeetingController::siteSound(const ManagedMeeting& meeting, std::optional<bool> turnOn) const
{
    const HWND browser = reinterpret_cast<HWND>(meeting.handle());
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(browser, &pid) || pid != meeting.processId)
        return unread("The imported Chrome window is no longer available.");
    const HWND foreground = GetForegroundWindow();
    const bool minimized = IsIconic(browser);
    if (minimized) ShowWindow(browser, SW_RESTORE);
    const auto restoreWindow = qScopeGuard([&] {
        // ShowContextMenu can activate Chrome. Respect any subsequent window switch.
        if (GetForegroundWindow() != browser || foreground == browser) return;
        if (minimized) ShowWindow(browser, SW_MINIMIZE);
        if (IsWindowVisible(foreground) && !IsIconic(foreground)) SetForegroundWindow(foreground);
    });
    const auto root = rootOf(browser);
    ComPtr<IUIAutomationTreeWalker> walker;
    if (!root || FAILED(automation_->get_ControlViewWalker(walker.GetAddressOf())) || !walker)
        return unread("UI Automation could not read the Chrome tab strip.");

    auto ui = uia::scanBrowserUi(walker.Get(), root.Get());
    const auto tab = findTab(ui, meeting.tabRuntimeId, meeting.automationName());
    if (!tab) return unread("Chrome could not identify that meeting tab. Pick it up again.");
    const QString runtimeId = uia::readRuntimeId(tab.Get());
    if (runtimeId.isEmpty() || (runtimeId != meeting.tabRuntimeId && meeting.meetingId.isEmpty()))
        return unread("Chrome rebuilt the tab strip. Pick up the meeting again to confirm its identity.");
    const auto previous = selectedTab(ui);
    if (!previous) return unread("Select a single tab in this Chrome window and try again.");
    if (!selectTab(tab.Get())) return unread("Chrome could not select the meeting tab.");
    const auto restoreTab = qScopeGuard([&] {
        if (previous != tab && uia::readBooleanProperty(tab.Get(), UIA_SelectionItemIsSelectedPropertyId))
            selectTab(previous.Get());
    });
    if (previous != tab) ui = uia::scanBrowserUi(walker.Get(), root.Get());

    const QString tabName = uia::readStringProperty(tab.Get(), UIA_NamePropertyId);
    const QUrl address = ActiveTabPicker::readWindowAddress(ui);
    QString meetingId;
    const bool zoom = ActiveTabPicker::isZoomMeetingTab(address, tabName, &meetingId);
    const bool sameTitle = ActiveTabPicker::pageTitle(tabName) == ActiveTabPicker::pageTitle(meeting.automationName());
    if (address.host().isEmpty() ||
        (!meeting.host.isEmpty() && address.host() != meeting.host) ||
        (!meeting.meetingId.isEmpty() && meetingId != meeting.meetingId) ||
        (!zoom && (meeting.host.isEmpty() || !sameTitle)))
        return unread("Chrome could not confirm the meeting's site. Check the tab and pick it up again.");

    ComPtr<IUIAutomationElement3> context;
    if (FAILED(tab.As(&context))) return unread("Chrome does not expose the tab menu to UI Automation.");
    const auto stillSelected = [&] {
        return uia::readRuntimeId(selectedTab(ui).Get()) == runtimeId &&
               ActiveTabPicker::readWindowAddress(ui) == address;
    };

    // Only the first pass may invoke a command. Later passes verify the
    // inverse menu item, even if Chrome takes a moment to update it.
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) QThread::msleep(150);
        if (!stillSelected()) return unread("The selected Chrome tab or page changed.");
        HWND popup = nullptr;
        const auto menu = openTabMenu(automation_.Get(), browser, context.Get(), popup);
        if (!menu) return unread("Chrome's tab menu could not be opened. Show the tab strip and try again.");
        const auto close = qScopeGuard([&] { dismissMenu(popup, browser); });
        const auto command = soundCommand(automation_.Get(), menu.Get());
        if (!command)
            return unread("Chrome did not offer a single enabled Mute site or Unmute site command.");
        if (!stillSelected() || !IsWindowVisible(popup) || GetWindow(popup, GW_OWNER) != browser)
            return unread("Chrome's meeting tab or menu changed during the sound check.");
        if (!turnOn || *turnOn == command->soundOn) {
            return {{"ok", true}, {"verified", true}, {"changed", attempt > 0},
                    {"soundState", command->soundOn ? "on" : "off"},
                    {"host", address.host()}, {"meetingId", meetingId},
                    {"tabRuntimeId", runtimeId}, {"tabName", uia::readStringProperty(tab.Get(), UIA_NamePropertyId)}};
        }
        if (attempt == 0) {
            if (!invokeElement(command->item.Get()))
                return unread("Chrome refused the site sound command.");
            // Invoke can return before Chrome processes it and closes the menu.
            QDeadlineTimer deadline(600);
            while (IsWindowVisible(popup) && !deadline.hasExpired())
                QThread::msleep(20);
        }
    }
    return unread("Chrome did not confirm the requested site sound setting.");
}
