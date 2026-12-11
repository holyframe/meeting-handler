#pragma once

#include "ManagedMeeting.h"
#include "windows/UiaSupport.h"

#include <memory>

// A selection lasts for one operation. Passive reads restore Chrome's previous
// tab and window. An explicit activation leaves the verified meeting in front.
class ChromeMeetingTab
{
public:
    explicit ChromeMeetingTab(IUIAutomation* automation);
    ~ChromeMeetingTab();
    bool open(const ManagedMeeting& meeting, bool foreground, QString& error);
    bool close(const ManagedMeeting& meeting, QString& error);
    bool bringToFront() const;
    bool current(Microsoft::WRL::ComPtr<IUIAutomationElement>* document = nullptr) const;
    QJsonObject withIdentity(QJsonObject result) const;
    HWND window() const;
    IUIAutomationElement* element() const;

private:
    struct Visit;
    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
    std::unique_ptr<Visit> visit_;
    ManagedMeeting bound_;
    QJsonObject identity_;
};
