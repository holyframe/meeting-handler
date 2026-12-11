#include "ZoomMeetingController.h"

#include "ChromeMeetingTab.h"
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

// What the microphone control says about the meeting, named for the state Zoom
// is in rather than for the action the button offers.
enum class Microphone
{
    Unknown,
    Muted,
    Unmuted,
    AudioNotConnected
};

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

// Zoom labels the button with the action it performs, so "Unmute" means the
// microphone is currently muted.
Microphone classifyButton(const QString& name)
{
    const QString text = name.trimmed().toLower();

    if (text.isEmpty())
        return Microphone::Unknown;

    if (text.startsWith("unmute") && !text.startsWith("unmute all"))
        return Microphone::Muted;

    // "Mute All" in the participants panel acts on everyone else.
    if (text.startsWith("mute") && !text.startsWith("mute all"))
        return Microphone::Unmuted;

    if (text.contains("join audio") || text.contains("connect audio"))
        return Microphone::AudioNotConnected;

    return Microphone::Unknown;
}

// A button named exactly "Mute" or "Unmute", or one that names the microphone,
// is the meeting control. Anything else that merely mentions muting is a weaker
// match and is only used when nothing better is found.
int matchStrength(const QString& name)
{
    const QString text = name.trimmed().toLower();

    if (text == "mute" || text == "unmute")
        return 3;

    if (text.contains("microphone") || text.contains("my audio"))
        return 2;

    return 1;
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

    ComPtr<IUIAutomationElement> best;
    int bestStrength = 0;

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

        const int strength = matchStrength(name);
        if (strength > bestStrength)
        {
            best = button;
            bestStrength = strength;
        }
    }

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
    if (!tab.current()) return result(failure("The selected Chrome meeting changed before the microphone action."));
    // Zoom can rerender its toolbar or change mute state while Chrome is being raised.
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
