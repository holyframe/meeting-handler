#pragma once

#include <QJsonObject>
#include <QString>
#include <optional>

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

struct ManagedMeeting;
namespace uia { struct BrowserUi; }

// Zoom provides the meeting's microphone state. Chrome provides site sound.
class ZoomMeetingController
{
public:
    explicit ZoomMeetingController(IUIAutomation* automation);

    QJsonObject activateTab(quintptr hwndValue,
                            const QString& tabRuntimeId,
                            const QString& tabName,
                            bool bringToFront) const;

    QJsonObject readMicrophone(quintptr hwndValue,
                               const QString& tabRuntimeId,
                               const QString& tabName) const;

    // Selects the tab, brings its window forward, then reads the microphone.
    QJsonObject activateAndReadMicrophone(quintptr hwndValue,
                                          const QString& tabRuntimeId,
                                          const QString& tabName) const;

    QJsonObject setMicrophoneMuted(quintptr hwndValue,
                                   const QString& tabRuntimeId,
                                   const QString& tabName,
                                   bool muted) const;

    // No requested state means read the Chrome menu without invoking a command.
    QJsonObject siteSound(const ManagedMeeting& meeting, std::optional<bool> turnOn) const;

private:
    Microsoft::WRL::ComPtr<IUIAutomationElement> rootOf(HWND hwnd) const;

    static Microsoft::WRL::ComPtr<IUIAutomationElement> findTab(
        const uia::BrowserUi& ui, const QString& tabRuntimeId, const QString& tabName);
    static bool selectTab(IUIAutomationElement* tab);
    static bool invokeElement(IUIAutomationElement* element);

    Microsoft::WRL::ComPtr<IUIAutomationElement> findLiveDocument(HWND hwnd) const;

    Microsoft::WRL::ComPtr<IUIAutomationElement> findMicrophoneButton(
        IUIAutomationElement* document) const;

    QJsonObject readMicrophoneInWindow(HWND hwnd) const;

    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
};
