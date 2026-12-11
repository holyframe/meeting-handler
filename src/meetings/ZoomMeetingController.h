#pragma once

#include <QJsonObject>
#include <QString>
#include <optional>

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

struct ManagedMeeting;

// Zoom provides the meeting's microphone state. Chrome provides site sound.
class ZoomMeetingController
{
public:
    explicit ZoomMeetingController(IUIAutomation* automation);

    QJsonObject activateTab(const ManagedMeeting& meeting) const;
    QJsonObject microphone(const ManagedMeeting& meeting, std::optional<bool> muted, bool bringToFront) const;
    QJsonObject siteSound(const ManagedMeeting& meeting, std::optional<bool> turnOn, bool bringToFront = false) const;

private:
    static bool invokeElement(IUIAutomationElement* element);
    Microsoft::WRL::ComPtr<IUIAutomationElement> findMicrophoneButton(IUIAutomationElement* document) const;

    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
};
