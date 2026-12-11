#include "ActiveTabPicker.h"

#include "ChromeWindowEnumerator.h"
#include "UiaSupport.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QStringList>
#include <QUrl>
#include <QUrlQuery>

#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace
{
using uia::BrowserUi;
using uia::readBooleanProperty;
using uia::readRuntimeId;
using uia::readStringProperty;
using uia::scanBrowserUi;

QUrl parseBrowserUrl(QString text)
{
    static const QRegularExpression whitespace("\\s");

    text = text.trimmed();
    if (text.isEmpty() || text.contains(whitespace))
        return {};

    // Chrome's address bar hides the https:// scheme.
    const bool hasScheme = text.contains("://");
    if (text.startsWith("about:", Qt::CaseInsensitive))
        return QUrl(text, QUrl::StrictMode);
    if (!hasScheme)
        text.prepend("https://");

    const QUrl url(text, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || (!hasScheme && !url.host().contains('.') && url.host() != "localhost"))
        return {};

    return url;
}

bool isZoomHost(const QString& host)
{
    static const QStringList domains{"zoom.us", "zoom.com", "zoomgov.com"};

    for (const QString& domain : domains)
    {
        if (host.compare(domain, Qt::CaseInsensitive) == 0
            || host.endsWith("." + domain, Qt::CaseInsensitive))
            return true;
    }

    return false;
}

}

QString ActiveTabPicker::pageTitle(const QString& accessibleName)
{
    // Chrome appends media and memory status to a tab's accessible name.
    static const QRegularExpression tabStatus(QStringLiteral(
        R"((?: - (?:Audio (?:playing|muted)|(?:Camera(?: and microphone)?|Microphone) recording|(?:Tab|Desktop) content shared|(?:High )?Memory usage - [\d.,]+ [KMGT]?B))+$)"),
        QRegularExpression::CaseInsensitiveOption);
    return accessibleName.simplified().remove(tabStatus);
}

QUrl ActiveTabPicker::readWindowAddress(const BrowserUi& ui, QString* source)
{
    // Prefer the loaded page when the omnibox contains an unsubmitted address.
    if (const auto document = shownDocument(ui, {})) {
        const auto url = elementAddress(document.Get());
        if (!url.isEmpty()) {
            if (source) *source = "document";
            return url;
        }
    }

    for (const auto& edit : ui.edits)
    {
        if (readBooleanProperty(edit.Get(), UIA_HasKeyboardFocusPropertyId) ||
            readBooleanProperty(edit.Get(), UIA_IsOffscreenPropertyId)) continue;
        if (readStringProperty(edit.Get(), UIA_ClassNamePropertyId) != "OmniboxViewViews" &&
            !readStringProperty(edit.Get(), UIA_NamePropertyId).contains("address", Qt::CaseInsensitive)) continue;
        const QUrl url = parseBrowserUrl(
            readStringProperty(edit.Get(), UIA_ValueValuePropertyId));
        if (url.isValid())
        {
            if (source) *source = "addressBar";
            return url;
        }
    }

    return {};
}

QUrl ActiveTabPicker::elementAddress(IUIAutomationElement* element)
{
    QUrl address = parseBrowserUrl(readStringProperty(element, UIA_ValueValuePropertyId));
    if (address.isEmpty())
        address = parseBrowserUrl(readStringProperty(element, UIA_LegacyIAccessibleValuePropertyId));
    return address;
}

ComPtr<IUIAutomationElement> ActiveTabPicker::shownDocument(const BrowserUi& ui, const QUrl& address)
{
    ComPtr<IUIAutomationElement> match, sole;
    int visible = 0;
    for (const auto& document : ui.documents) {
        if (readBooleanProperty(document.Get(), UIA_IsOffscreenPropertyId)) continue;
        ++visible;
        const auto url = address.isEmpty() ? QUrl{} : elementAddress(document.Get());
        if (url.isEmpty()) sole = document;
        else if (url.matches(address, QUrl::RemoveFragment | QUrl::RemoveQuery | QUrl::StripTrailingSlash)) {
            if (match) return {};
            match = document;
        }
    }
    // Side panels and split tabs may expose several visible documents.
    // Only a single visible page can be identified without its own URL.
    if (match) return match;
    if (visible == 1) return sole;
    return {};
}

namespace
{
QJsonObject failure(const QString& error)
{
    return {{"ok", false}, {"error", error}};
}

QJsonObject makeTabRecord(
    IUIAutomationElement* element,
    const QJsonObject& window,
    bool selected,
    const QUrl& windowUrl,
    const QString& windowUrlSource,
    int index)
{
    QJsonObject tab;
    tab.insert("windowHandle", window.value("hwnd"));
    tab.insert("windowTitle", window.value("title"));
    tab.insert("processId", window.value("processId"));
    tab.insert("profileName", window.value("profileName"));
    tab.insert("profileKey", window.value("profileKey"));
    tab.insert("windowProfile", window.value("windowProfile"));

    const QString name = readStringProperty(element, UIA_NamePropertyId);
    tab.insert("tabName", name.isEmpty() ? window.value("title").toString() : name);

    QString runtimeId = readRuntimeId(element);
    if (runtimeId.isEmpty())
        runtimeId = QString("index-%1").arg(index);
    tab.insert("tabRuntimeId", runtimeId);
    tab.insert("selected", selected);
    QUrl address = ActiveTabPicker::elementAddress(element);
    QString source = "tab";
    if (address.isEmpty() && selected) {
        address = windowUrl;
        source = windowUrlSource;
    }
    tab.insert("addressKnown", !address.isEmpty());
    if (!address.isEmpty()) {
        tab.insert("host", address.host());
        tab.insert("urlSource", source);
    }
    QString meetingId, personalRoom;
    // Use the tab's own name, even when the window title is used as its display label.
    tab.insert("zoomMeeting", ActiveTabPicker::isZoomMeetingTab(address, name, &meetingId, &personalRoom));
    if (!personalRoom.isEmpty()) tab.insert("personalRoom", personalRoom);
    if (!meetingId.isEmpty())
        tab.insert("meetingId", meetingId);

    return tab;
}
}

ActiveTabPicker::ActiveTabPicker(IUIAutomation* automation)
{
    automation_ = automation;
}

bool ActiveTabPicker::isZoomMeetingTab(const QUrl& address, const QString& tabTitle, QString* meetingId,
                                      QString* personalRoom)
{
    if (meetingId)
        meetingId->clear();
    if (personalRoom) personalRoom->clear();
    if (address.isEmpty()) {
        // Background tabs often expose only their title. Match Zoom's session and launch
        // titles in full so searches, documentation and calendar entries stay out.
        static const QRegularExpression sessionTitle(
            QStringLiteral(R"(^(?:Zoom (?:Meeting|Webinar)(?: - Zoom)?|(?:Launch|Join|Start) (?:Meeting|Webinar) - Zoom)$)"),
            QRegularExpression::CaseInsensitiveOption);
        return sessionTitle.match(pageTitle(tabTitle)).hasMatch();
    }
    if ((address.scheme() != "https" && address.scheme() != "http") || !isZoomHost(address.host()))
        return false;

    static const QRegularExpression numberedPath(QStringLiteral(R"(^/(?:wc/(?:(?:join|start)/)?|[jsw]/)([0-9]{9,12})(?:/|$))"));
    static const QRegularExpression validId(QStringLiteral(R"(^[0-9]{9,12}$)"));
    static const QRegularExpression personalLink(QStringLiteral(R"(^/my/[a-zA-Z0-9][a-zA-Z0-9._-]*/?$)"));
    const QString path = address.path();
    QString id = numberedPath.match(path).captured(1);
    if (id.isEmpty() && (path == "/wc/launch" || path == "/join")) {
        const QString number = QUrlQuery(address).queryItemValue("confno");
        if (validId.match(number).hasMatch())
            id = number;
    }
    if (meetingId)
        *meetingId = id;
    const bool personal = personalLink.match(path).hasMatch();
    if (personal && personalRoom)
        *personalRoom = address.host() + address.adjusted(QUrl::StripTrailingSlash).path();
    return !id.isEmpty() || personal;
}

QJsonObject ActiveTabPicker::listChromeTabs() const
{
    if (!automation_)
        return failure("UI Automation is not initialized.");

    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation_->get_ControlViewWalker(walker.GetAddressOf())) || !walker)
        return failure("Could not obtain the UIA Control View walker.");

    const QJsonArray windows = ChromeWindowEnumerator::enumerateVisibleChromeWindows();

    QJsonArray tabs;
    QStringList errors;
    int browserWindows = 0;

    for (const QJsonValue& value : windows)
    {
        const QJsonObject window = value.toObject();

        const QString title = window.value("title").toString();
        if (window.value("className").toString() != "Chrome_WidgetWin_1"
            || title.isEmpty()
            || title.contains("DevTools", Qt::CaseInsensitive))
            continue;

        bool ok = false;
        const qulonglong handle = window.value("hwnd").toString().toULongLong(&ok, 16);
        if (!ok)
            continue;

        ++browserWindows;
        const QJsonObject windowResult = readWindowTabs(
            reinterpret_cast<HWND>(static_cast<quintptr>(handle)),
            window,
            walker.Get());

        if (!windowResult.value("ok").toBool())
        {
            errors.append(windowResult.value("error").toString());
            continue;
        }

        const QJsonArray windowTabs = windowResult.value("tabs").toArray();
        for (const QJsonValue& tab : windowTabs)
            tabs.append(tab);
    }

    if (browserWindows == 0)
        return failure("No Google Chrome window is open.");

    if (tabs.isEmpty())
    {
        const QString detail = errors.isEmpty()
            ? QString("No Google Chrome browser tabs could be read.")
            : errors.join(" ");
        return failure(detail);
    }

    return QJsonObject{
        {"ok", true},
        {"tabs", tabs},
        {"windowCount", browserWindows}
    };
}

QJsonObject ActiveTabPicker::readWindowTabs(
    HWND hwnd,
    const QJsonObject& window,
    IUIAutomationTreeWalker* walker) const
{
    if (!IsWindow(hwnd))
        return failure("A Chrome window closed while its tabs were being read.");

    ComPtr<IUIAutomationElement> root;
    const HRESULT hr = automation_->ElementFromHandle(hwnd, root.GetAddressOf());
    if (FAILED(hr) || !root)
    {
        return failure(QString("ElementFromHandle failed: 0x%1")
            .arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0')));
    }

    const BrowserUi ui = scanBrowserUi(walker, root.Get());
    const QString windowTitle = window.value("title").toString();

    QString windowUrlSource;
    const QUrl windowUrl = readWindowAddress(ui, &windowUrlSource);

    int selectedIndex = -1;
    for (int index = 0; index < static_cast<int>(ui.tabItems.size()); ++index)
    {
        if (readBooleanProperty(
                ui.tabItems[static_cast<std::size_t>(index)].Get(),
                UIA_SelectionItemIsSelectedPropertyId))
        {
            if (selectedIndex >= 0) {
                selectedIndex = -1; // A multi-selection needs the active page title below.
                break;
            }
            selectedIndex = index;
        }
    }

    if (selectedIndex < 0 && !ui.tabItems.empty())
    {
        // Chrome titles its window "<shown tab title> - Google Chrome".
        // This only labels the shown tab so its address can be attached.
        const int suffix = windowTitle.lastIndexOf(" - ");
        const QString shownTitle = suffix > 0 ? windowTitle.left(suffix) : windowTitle;

        for (int index = 0; index < static_cast<int>(ui.tabItems.size()); ++index)
        {
            const QString name = readStringProperty(
                ui.tabItems[static_cast<std::size_t>(index)].Get(),
                UIA_NamePropertyId);
            if (!shownTitle.isEmpty() && pageTitle(name) == shownTitle)
            {
                if (selectedIndex >= 0) {
                    selectedIndex = -1; // Duplicate titles cannot identify the address bar's tab.
                    break;
                }
                selectedIndex = index;
            }
        }
    }

    QJsonArray tabs;

    // Windows without a tab strip are apps, popups or other Chromium UI, not
    // browser tabs.
    const auto documentId = readRuntimeId(shownDocument(ui, windowUrl).Get());
    for (int index = 0; index < static_cast<int>(ui.tabItems.size()); ++index)
    {
        auto tab = makeTabRecord(
            ui.tabItems[static_cast<std::size_t>(index)].Get(),
            window,
            index == selectedIndex,
            windowUrl,
            windowUrlSource,
            index);
        if (index == selectedIndex) tab.insert("documentRuntimeId", documentId);
        tabs.append(tab);
    }

    return QJsonObject{
        {"ok", true},
        {"tabs", tabs}
    };
}
