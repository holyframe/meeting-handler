#include "ChromeMeetingTab.h"

#include "windows/ActiveTabPicker.h"
#include "windows/ChromeWindowEnumerator.h"
#include "windows/WindowActivation.h"

#include <QDeadlineTimer>
#include <QThread>
#include <QUrl>

using Microsoft::WRL::ComPtr;

namespace {
using Element = ComPtr<IUIAutomationElement>;

Element selectedTab(const uia::BrowserUi& ui)
{
    Element selected;
    for (const auto& item : ui.tabItems) {
        if (!uia::readBooleanProperty(item.Get(), UIA_SelectionItemIsSelectedPropertyId)) continue;
        if (selected) return {};
        selected = item;
    }
    return selected;
}

bool selectItem(IUIAutomationElement* item)
{
    ComPtr<IUIAutomationSelectionItemPattern> selection;
    return item && SUCCEEDED(item->GetCurrentPatternAs(UIA_SelectionItemPatternId,
        IID_PPV_ARGS(selection.GetAddressOf()))) && selection && SUCCEEDED(selection->Select());
}

struct Page {
    QString host;
    QString number;
    QString room;
    QString document;
    bool zoom = false;
};

Page readPage(const uia::BrowserUi& ui, IUIAutomationElement* tab, const QString& title, Element* document)
{
    Page page;
    QUrl address = ActiveTabPicker::elementAddress(tab);
    if (address.isEmpty()) address = ActiveTabPicker::readWindowAddress(ui);
    page.host = address.host();
    page.zoom = ActiveTabPicker::isZoomMeetingTab(address, title, &page.number, &page.room);
    const auto doc = ActiveTabPicker::shownDocument(ui, address);
    page.document = uia::readRuntimeId(doc.Get());
    if (document) *document = doc;
    return page;
}

bool matchesPage(const ManagedMeeting& meeting, const Page& page, bool exactTab)
{
    // Numbered Zoom links can redirect between regional and web client hosts.
    if (!meeting.meetingId.isEmpty() && meeting.meetingId == page.number) return true;
    if (!meeting.personalRoom.isEmpty() && meeting.personalRoom == page.room) return true;
    if (!meeting.meetingId.isEmpty() || !meeting.personalRoom.isEmpty()) return false;
    if (!meeting.host.isEmpty() && meeting.host != page.host) return false;
    if (!meeting.documentRuntimeId.isEmpty() && meeting.documentRuntimeId == page.document) return true;
    return exactTab && page.zoom;
}
}

struct ChromeMeetingTab::Visit {
    HWND hwnd;
    HWND foreground = GetForegroundWindow();
    LASTINPUTINFO inputAtStart{sizeof(LASTINPUTINFO)};
    bool minimized;
    bool keep = false;
    ComPtr<IUIAutomationTreeWalker> walker;
    Element root, previous, selected;
    QString selectedId, previousDocumentId;
    uia::BrowserUi initial;

    Visit(IUIAutomation* automation, HWND window) : hwnd(window), minimized(IsIconic(window)) {
        GetLastInputInfo(&inputAtStart);
        if (!window_activation::restore(hwnd)) return;
        if (FAILED(automation->get_ControlViewWalker(walker.GetAddressOf())) || !walker ||
            FAILED(automation->ElementFromHandle(hwnd, root.GetAddressOf())) || !root) return;
        initial = scan();
        previous = selectedTab(initial);
    }

    uia::BrowserUi scan() const { return uia::scanBrowserUi(walker.Get(), root.Get()); }

    ~Visit() {
        if (keep) return;
        if (previous && selected && previous != selected &&
            uia::readBooleanProperty(selected.Get(), UIA_SelectionItemIsSelectedPropertyId))
            selectItem(previous.Get());
        if (minimized && IsWindow(hwnd) && !IsIconic(hwnd)) ShowWindowAsync(hwnd, SW_SHOWMINNOACTIVE);
        if (foreground == hwnd || !IsWindowVisible(foreground) || IsIconic(foreground)) return;
        // Dismissing a background tab's menu can leave focus on Chrome, its
        // owned popup, or briefly nowhere. Respect an intervening user switch.
        LASTINPUTINFO now{sizeof(LASTINPUTINFO)};
        const HWND active = GetForegroundWindow();
        const bool noUserInput = GetLastInputInfo(&now) && now.dwTime == inputAtStart.dwTime;
        if (noUserInput || active == hwnd || (active && GetAncestor(active, GA_ROOTOWNER) == hwnd))
            window_activation::bringToFront(foreground);
    }

    bool choose(const Element& item) {
        selected = item;
        selectedId = uia::readRuntimeId(item.Get());
        if (selectedId.isEmpty()) return false;
        const auto before = scan();
        if (uia::readRuntimeId(selectedTab(before).Get()) == selectedId) return true;
        const auto previousAddress = ActiveTabPicker::readWindowAddress(before);
        previousDocumentId = uia::readRuntimeId(ActiveTabPicker::shownDocument(before, previousAddress).Get());
        if (!selectItem(item.Get())) return false;
        QDeadlineTimer deadline(900);
        do {
            QThread::msleep(35);
            if (uia::readRuntimeId(selectedTab(scan()).Get()) == selectedId) return true;
        } while (!deadline.hasExpired());
        return false;
    }

    bool observe(const ManagedMeeting& meeting, bool exact, QJsonObject& identity, Element* document = nullptr,
                 bool* loading = nullptr) {
        auto ui = scan();
        const auto live = selectedTab(ui);
        if (selectedId.isEmpty() || uia::readRuntimeId(live.Get()) != selectedId) return false;
        const QString name = uia::readStringProperty(live.Get(), UIA_NamePropertyId);
        const auto page = readPage(ui, live.Get(), name, document);
        // Chrome can switch the tab strip before replacing the old page.
        if ((!previousDocumentId.isEmpty() && previousDocumentId == page.document) || page.host.isEmpty()) {
            if (loading) *loading = true;
            return false;
        }
        if (!matchesPage(meeting, page, exact)) return false;
        selected = live;
        identity = {{"windowHandle", ChromeWindowEnumerator::windowHandleToString(reinterpret_cast<quintptr>(hwnd))},
                    {"processId", meeting.processId}, {"tabRuntimeId", selectedId}, {"tabName", name},
                    {"host", page.host}, {"meetingId", page.number}, {"personalRoom", page.room},
                    {"documentRuntimeId", page.document}};
        return true;
    }

    bool confirm(const ManagedMeeting& meeting, bool exact, QJsonObject& identity) {
        QDeadlineTimer deadline(700);
        do {
            bool loading = false;
            if (observe(meeting, exact, identity, nullptr, &loading)) return true;
            if (!loading) return false;
            QThread::msleep(50);
        } while (!deadline.hasExpired());
        return false;
    }
};

ChromeMeetingTab::ChromeMeetingTab(IUIAutomation* automation) : automation_(automation) {}
ChromeMeetingTab::~ChromeMeetingTab() = default;
HWND ChromeMeetingTab::window() const { return visit_->hwnd; }
IUIAutomationElement* ChromeMeetingTab::element() const { return visit_->selected.Get(); }

bool ChromeMeetingTab::bringToFront() const
{
    if (!visit_) return false;
    LASTINPUTINFO before{sizeof(LASTINPUTINFO)};
    GetLastInputInfo(&before);
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!window_activation::bringToFront(window()) || !current()) return false;
        // Chrome may still be processing activation or closing a menu. Verify
        // foreground after that transition and respect a new user interaction.
        QDeadlineTimer settle(100);
        while (window_activation::isForeground(window()) && !settle.hasExpired())
            QThread::msleep(15);
        if (window_activation::isForeground(window())) return true;
        LASTINPUTINFO now{sizeof(LASTINPUTINFO)};
        if (!GetLastInputInfo(&now) || now.dwTime != before.dwTime) return false;
    }
    return false;
}

bool ChromeMeetingTab::current(Element* document) const
{
    QJsonObject identity;
    return visit_ && visit_->observe(bound_, true, identity, document);
}

QJsonObject ChromeMeetingTab::withIdentity(QJsonObject result) const
{
    for (auto it = identity_.begin(); it != identity_.end(); ++it) result.insert(it.key(), it.value());
    return result;
}

bool ChromeMeetingTab::close(const ManagedMeeting& meeting, QString& error)
{
    const HWND hwnd = reinterpret_cast<HWND>(meeting.handle());
    DWORD pid = 0;
    if (!automation_ || !GetWindowThreadProcessId(hwnd, &pid) || pid != meeting.processId ||
        meeting.tabRuntimeId.isEmpty() || (!meeting.windowProfile.isEmpty() &&
        ChromeWindowEnumerator::windowProfile(hwnd) != meeting.windowProfile)) {
        error = "The original Chrome window is unavailable.";
        return false;
    }
    Visit visit(automation_.Get(), hwnd);
    for (const auto& tab : visit.initial.tabItems) {
        if (uia::readRuntimeId(tab.Get()) == meeting.tabRuntimeId) {
            if (visit.choose(tab)) break;
            visit.selected.Reset();
            break;
        }
    }
    if (!visit.selected) {
        error = "The original Chrome tab could not be verified. It may have moved or closed.";
        return false;
    }

    // Invoke the tab's own X. A global Close Tab shortcut could hit a different tab.
    Element child;
    ComPtr<IUIAutomationInvokePattern> closeButton;
    visit.walker->GetFirstChildElement(visit.selected.Get(), child.GetAddressOf());
    while (child) {
        CONTROLTYPEID type = 0;
        child->get_CurrentControlType(&type);
        if (type == UIA_ButtonControlTypeId &&
            (uia::readStringProperty(child.Get(), UIA_ClassNamePropertyId) == "TabCloseButton" ||
             uia::readStringProperty(child.Get(), UIA_NamePropertyId) == "Close")) {
            child->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(closeButton.GetAddressOf()));
            break;
        }
        Element next;
        visit.walker->GetNextSiblingElement(child.Get(), next.GetAddressOf());
        child = std::move(next);
    }
    // The same tab can navigate elsewhere without changing its runtime ID.
    // Verify the loaded page, independently of Chrome's cached tab metadata.
    const auto closeUi = visit.scan();
    const auto address = ActiveTabPicker::readWindowAddress(closeUi);
    const auto documentId = uia::readRuntimeId(ActiveTabPicker::shownDocument(closeUi, address).Get());
    if ((!visit.previousDocumentId.isEmpty() && visit.previousDocumentId == documentId) ||
        !meeting.canClosePage(address, documentId) ||
        uia::readRuntimeId(selectedTab(closeUi).Get()) != meeting.tabRuntimeId ||
        !GetWindowThreadProcessId(hwnd, &pid) || pid != meeting.processId) {
        error = "The page could not be verified as the original Zoom meeting. The tab was left open.";
        return false;
    }
    if (!closeButton || FAILED(closeButton->Invoke())) {
        error = "Chrome could not close the selected meeting tab.";
        return false;
    }

    QDeadlineTimer deadline(3000);
    do {
        if (!GetWindowThreadProcessId(hwnd, &pid) || pid != meeting.processId) return true;
        const auto ui = visit.scan();
        bool gone = !ui.tabItems.empty();
        for (const auto& tab : ui.tabItems) {
            const auto id = uia::readRuntimeId(tab.Get());
            if (id.isEmpty() || id == meeting.tabRuntimeId) { gone = false; break; }
        }
        if (gone) return true;
        QThread::msleep(75);
    } while (!deadline.hasExpired());
    error = "Chrome has not confirmed that the tab closed. Check Chrome for a leave-page prompt.";
    return false;
}

bool ChromeMeetingTab::open(const ManagedMeeting& meeting, bool foreground, QString& error)
{
    if (!automation_ || meeting.processId <= 0) {
        error = "The Chrome meeting target is unavailable.";
        return false;
    }
    const auto original = reinterpret_cast<HWND>(meeting.handle());
    const auto owned = [&](HWND hwnd) {
        DWORD pid = 0;
        return GetWindowThreadProcessId(hwnd, &pid) && pid == meeting.processId;
    };
    const auto bind = [&](HWND hwnd, const QString& runtimeId, bool exact) {
        if (!owned(hwnd)) return false;
        const auto profile = ChromeWindowEnumerator::windowProfile(hwnd);
        if (!meeting.windowProfile.isEmpty() && profile != meeting.windowProfile) return false;
        auto visit = std::make_unique<Visit>(automation_.Get(), hwnd);
        for (const auto& tab : visit->initial.tabItems) {
            if (uia::readRuntimeId(tab.Get()) != runtimeId || !visit->choose(tab)) continue;
            QJsonObject identity;
            if (!visit->confirm(meeting, exact, identity)) return false;
            identity.insert("windowProfile", profile);
            identity_ = identity;
            bound_ = meeting;
            bound_.updateTabIdentity(identity_);
            visit_ = std::move(visit);
            return true;
        }
        return false;
    };

    if (!bind(original, meeting.tabRuntimeId, true)) {
        if (meeting.meetingId.isEmpty() && meeting.personalRoom.isEmpty() && meeting.documentRuntimeId.isEmpty()) {
            error = "Chrome rebuilt the tab before its meeting address could be confirmed. Pick up that tab again.";
            return false;
        }
        // Chrome can recreate or move a tab and change its title. An inactive
        // tab may expose no URL until selected. Check those too before deciding
        // whether a replacement is unique.
        HWND matchWindow = nullptr;
        QString matchId;
        const auto windows = ChromeWindowEnumerator::enumerateVisibleChromeWindows(static_cast<DWORD>(meeting.processId));
        QDeadlineTimer searchDeadline(7000);
        for (const auto& entry : windows) {
            const auto window = entry.toObject();
            const auto windowTitle = window.value("title").toString();
            if (window.value("className") != "Chrome_WidgetWin_1" || windowTitle.isEmpty() ||
                windowTitle.contains("DevTools", Qt::CaseInsensitive)) continue;
            const auto hwnd = reinterpret_cast<HWND>(window.value("hwnd").toString().toULongLong(nullptr, 16));
            if ((hwnd != original || !meeting.windowProfile.isEmpty()) &&
                window.value("windowProfile").toString() != meeting.windowProfile) continue;
            if (!owned(hwnd)) continue;
            Visit visit(automation_.Get(), hwnd);
            for (const auto& tab : visit.initial.tabItems) {
                if (searchDeadline.hasExpired()) {
                    error = "Chrome could not check all possible tabs in time. Show the intended meeting and pick it again.";
                    return false;
                }
                const auto address = ActiveTabPicker::elementAddress(tab.Get());
                if (!address.isEmpty() && !ActiveTabPicker::isZoomMeetingTab(address, {})) continue;
                if (!visit.choose(tab)) continue;
                QJsonObject observation;
                if (!visit.confirm(meeting, false, observation)) continue;
                // Recheck once the selected page has settled before counting it.
                QThread::msleep(70);
                if (!visit.observe(meeting, false, observation)) continue;
                if (matchWindow) {
                    error = "More than one Chrome tab matches this meeting. Pick the intended tab in the import list.";
                    return false;
                }
                matchWindow = hwnd;
                matchId = visit.selectedId;
            }
        }
        if (!matchWindow || !bind(matchWindow, matchId, false)) {
            error = "The meeting could not be found in its Chrome windows. Check that the tab is still open.";
            return false;
        }
    }
    if (foreground) {
        if (!bringToFront()) {
            error = "Windows could not bring the confirmed Chrome meeting tab to the front.";
            return false;
        }
        visit_->keep = true;
    }
    return true;
}
