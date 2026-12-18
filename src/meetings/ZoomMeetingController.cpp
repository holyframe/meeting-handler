#include "ZoomMeetingController.h"

#include "ChromeMeetingTab.h"
#include "ZoomAudioControl.h"
#include "windows/UiaSupport.h"

#include <QDeadlineTimer>
#include <QThread>

#include <OleAuto.h>

using Microsoft::WRL::ComPtr;

namespace
{
// Zoom re-renders the control after a click, so the new state is polled rather
// than read once.
constexpr int kVerifyAttempts = 15;
constexpr int kVerifyIntervalMs = 200;

QJsonObject failure(const QString& error)
{
    return QJsonObject{
        {"ok", false},
        {"error", error}
    };
}

using zoom_audio::Microphone;
using zoom_audio::classifyButton;

QString microphoneName(Microphone state)
{
    switch (state)
    {
    case Microphone::Muted: return "muted";
    case Microphone::Unmuted: return "unmuted";
    case Microphone::AudioNotConnected: return "audioNotConnected";
    default: return "unknown";
    }
}

int microphoneScore(IUIAutomation* automation, IUIAutomationTreeWalker* walker,
                    IUIAutomationElement* document, IUIAutomationElement* button, const QString& name)
{
    bool toolbar = false;
    ComPtr<IUIAutomationElement> current = button;
    for (int level = 0; level < 32 && current; ++level) {
        BOOL atDocument = FALSE;
        if (FAILED(automation->CompareElements(current.Get(), document, &atDocument))) return 0;
        if (atDocument) return zoom_audio::score(name, toolbar, false);
        CONTROLTYPEID type = 0;
        if (FAILED(current->get_CurrentControlType(&type))) return 0;
        QString context = uia::readStringProperty(current.Get(), UIA_ClassNamePropertyId) + " " +
                          uia::readStringProperty(current.Get(), UIA_AutomationIdPropertyId);
        if (level) context += " " + uia::readStringProperty(current.Get(), UIA_NamePropertyId);
        context = context.toLower();
        if (type == UIA_ListItemControlTypeId || type == UIA_MenuItemControlTypeId ||
            type == UIA_MenuControlTypeId || type == UIA_DocumentControlTypeId ||
            context.contains("participant") || context.contains("roster") ||
            context.contains("attendee") || context.contains("sidebar")) return 0;
        toolbar |= type == UIA_ToolBarControlTypeId || context.contains("footer-button") ||
                   context.contains("meeting-toolbar") || context.contains("meeting controls") ||
                   context.contains("audio-button");
        ComPtr<IUIAutomationElement> parent;
        if (FAILED(walker->GetParentElement(current.Get(), parent.GetAddressOf()))) return 0;
        current = std::move(parent);
    }
    return 0;
}
}

bool ZoomMeetingController::invokeElement(IUIAutomationElement* element)
{
    ComPtr<IUIAutomationInvokePattern> invoke;
    if (SUCCEEDED(element->GetCurrentPatternAs(
            UIA_InvokePatternId, IID_PPV_ARGS(invoke.GetAddressOf())))
        && invoke)
    {
        return SUCCEEDED(invoke->Invoke());
    }

    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    if (SUCCEEDED(element->GetCurrentPatternAs(
            UIA_LegacyIAccessiblePatternId, IID_PPV_ARGS(legacy.GetAddressOf())))
        && legacy)
    {
        return SUCCEEDED(legacy->DoDefaultAction());
    }

    return false;
}

ZoomMeetingController::ZoomMeetingController(IUIAutomation* automation)
{
    automation_ = automation;
}


ComPtr<IUIAutomationElement> ZoomMeetingController::findMicrophoneButton(
    IUIAutomationElement* document) const
{
    VARIANT buttonType;
    VariantInit(&buttonType);
    buttonType.vt = VT_I4;
    buttonType.lVal = UIA_ButtonControlTypeId;

    ComPtr<IUIAutomationCondition> condition;
    const HRESULT conditionHr = automation_->CreatePropertyCondition(
        UIA_ControlTypePropertyId, buttonType, condition.GetAddressOf());
    VariantClear(&buttonType);

    if (FAILED(conditionHr) || !condition)
        return {};

    ComPtr<IUIAutomationElementArray> buttons;
    if (FAILED(document->FindAll(
            TreeScope_Descendants, condition.Get(), buttons.GetAddressOf()))
        || !buttons)
        return {};

    int count = 0;
    buttons->get_Length(&count);

    ComPtr<IUIAutomationTreeWalker> walker;
    if (FAILED(automation_->get_ControlViewWalker(walker.GetAddressOf())) || !walker) return {};
    zoom_audio::Choice choice;

    for (int index = 0; index < count; ++index)
    {
        ComPtr<IUIAutomationElement> button;
        if (FAILED(buttons->GetElement(index, button.GetAddressOf())) || !button)
            continue;

        if (uia::readBooleanProperty(button.Get(), UIA_IsOffscreenPropertyId) ||
            !uia::readBooleanProperty(button.Get(), UIA_IsEnabledPropertyId)) continue;
        const QString name = uia::readStringProperty(button.Get(), UIA_NamePropertyId);
        if (classifyButton(name) == Microphone::Unknown)
            continue;

        choice.consider(index, microphoneScore(automation_.Get(), walker.Get(), document, button.Get(), name));
    }

    ComPtr<IUIAutomationElement> best;
    if (choice.index >= 0) buttons->GetElement(choice.index, best.GetAddressOf());
    return best;
}

QJsonObject ZoomMeetingController::activateTab(const ManagedMeeting& meeting) const
{
    ChromeMeetingTab tab(automation_.Get());
    QString error;
    const bool active = tab.open(meeting, true, error);
    return tab.withIdentity(active ? QJsonObject{{"ok", true}} : failure(error));
}

QJsonObject ZoomMeetingController::microphone(const ManagedMeeting& meeting, std::optional<bool> muted,
                                              bool bringToFront) const
{
    ChromeMeetingTab tab(automation_.Get());
    QString error;
    if (!tab.open(meeting, bringToFront, error)) return tab.withIdentity(failure(error));
    const auto result = [&](QJsonObject observation) {
        observation.insert("activated", true);
        return tab.withIdentity(observation);
    };
    const auto buttonInMeeting = [&]() -> ComPtr<IUIAutomationElement> {
        ComPtr<IUIAutomationElement> document;
        if (!tab.current(&document) || !document) return {};
        return findMicrophoneButton(document.Get());
    };
    // Chrome can confirm the selected URL before it exposes the page toolbar.
    QDeadlineTimer toolbarDeadline(1800);
    auto button = buttonInMeeting();
    // An occluded Chrome window may expose only its tab strip. A passive
    // operation restores the original foreground window when its visit ends.
    if (!button && !bringToFront) tab.bringToFront();
    while (!button && !toolbarDeadline.hasExpired()) {
        QThread::msleep(100);
        button = buttonInMeeting();
    }
    if (!button) return result(failure("The meeting's microphone control could not be read. Check the Zoom toolbar."));
    auto name = uia::readStringProperty(button.Get(), UIA_NamePropertyId);
    auto state = classifyButton(name);
    if (!muted) return result({{"ok", state != Microphone::Unknown}, {"state", microphoneName(state)}, {"controlName", name}});
    const auto wanted = *muted ? Microphone::Muted : Microphone::Unmuted;
    const auto currentButton = buttonInMeeting();
    BOOL same = FALSE;
    if (!currentButton || FAILED(automation_->CompareElements(button.Get(), currentButton.Get(), &same)) || !same)
        return result(failure("The meeting or its microphone control changed. Check the Zoom toolbar and try again."));
    name = uia::readStringProperty(button.Get(), UIA_NamePropertyId);
    state = classifyButton(name);
    if (state == wanted) return result({{"ok", true}, {"verified", true}, {"changed", false},
                                        {"state", microphoneName(state)}, {"controlName", name}});
    if (state == Microphone::AudioNotConnected) return result(failure("Join audio in Zoom before changing its microphone."));
    if (state == Microphone::Unknown || !invokeElement(button.Get()))
        return result(failure("Chrome could not activate the meeting's microphone control."));
    for (int attempt = 0; attempt < kVerifyAttempts; ++attempt) {
        QThread::msleep(kVerifyIntervalMs);
        button = buttonInMeeting();
        if (!button) continue;
        name = uia::readStringProperty(button.Get(), UIA_NamePropertyId);
        if (classifyButton(name) == wanted)
            return result({{"ok", true}, {"changed", true}, {"verified", true},
                           {"state", microphoneName(wanted)}, {"controlName", name}});
    }
    return result(failure("The microphone action was sent, but the target meeting did not confirm its new state."));
}
