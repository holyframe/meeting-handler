#pragma once

#include <QJsonObject>

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

class QUrl;
namespace uia { struct BrowserUi; }

class ActiveTabPicker
{
public:
    explicit ActiveTabPicker(IUIAutomation* automation);

    QJsonObject listChromeTabs() const;
    static bool isZoomMeetingTab(const QUrl& address, const QString& tabTitle, QString* meetingId = nullptr,
                                 QString* personalRoom = nullptr);
    static QString pageTitle(const QString& accessibleName);
    static QUrl elementAddress(IUIAutomationElement* element);
    static QUrl readWindowAddress(const uia::BrowserUi& ui, QString* source = nullptr);
    static Microsoft::WRL::ComPtr<IUIAutomationElement> shownDocument(const uia::BrowserUi& ui, const QUrl& address);

private:
    QJsonObject readWindowTabs(HWND hwnd,
                               const QJsonObject& window,
                               IUIAutomationTreeWalker* walker) const;

    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
};
