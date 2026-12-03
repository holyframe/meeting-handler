#include "ManagedMeeting.h"
#include "windows/ActiveTabPicker.h"

ManagedMeeting ManagedMeeting::fromTab(const QJsonObject& tab)
{
    ManagedMeeting meeting;
    meeting.windowHandle = tab.value("windowHandle").toString();
    meeting.processId = tab.value("processId").toInteger();
    meeting.tabRuntimeId = tab.value("tabRuntimeId").toString();
    meeting.chromeTabName = tab.value("tabName").toString();
    meeting.title = ActiveTabPicker::pageTitle(meeting.chromeTabName);
    meeting.host = tab.value("host").toString();
    meeting.meetingId = tab.value("meetingId").toString();
    meeting.profileName = tab.value("profileName").toString();
    return meeting;
}

bool ManagedMeeting::matches(const ManagedMeeting& other) const
{
    return key() == other.key() || (!meetingId.isEmpty() && meetingId == other.meetingId);
}

QJsonObject ManagedMeeting::automationTarget() const
{
    return {
        {"windowHandle", windowHandle}, {"tabRuntimeId", tabRuntimeId},
        {"tabName", automationName()}, {"requestKey", key()},
        {"processId", processId}, {"host", host}, {"meetingId", meetingId}
    };
}

void ManagedMeeting::updateTabIdentity(const QJsonObject& result)
{
    const QString runtimeId = result.value("tabRuntimeId").toString();
    if (!runtimeId.isEmpty())
        tabRuntimeId = runtimeId;
    const QString chromeName = result.value("tabName").toString();
    if (!chromeName.isEmpty())
    {
        if (title.isEmpty() || title == ActiveTabPicker::pageTitle(chromeTabName))
            title = ActiveTabPicker::pageTitle(chromeName);
        chromeTabName = chromeName;
    }
}

void ManagedMeeting::applyObservation(const QJsonObject& result)
{
    updateTabIdentity(result);
    if (!result.value("ok").toBool()
        || (result.contains("verified") && !result.value("verified").toBool()))
    {
        microphone = Microphone::Unknown;
        return;
    }

    const QString state = result.value("state").toString();
    microphone = state == "muted" ? Microphone::Muted
        : state == "unmuted" ? Microphone::Unmuted
        : state == "audioNotConnected" ? Microphone::AudioNotConnected : Microphone::Unknown;
}

void ManagedMeeting::applySiteSound(const QJsonObject& result)
{
    sound = Sound::Unknown;
    if (!result.value("ok").toBool() || !result.value("verified").toBool()) return;
    const QString state = result.value("soundState").toString();
    if (state != "on" && state != "off") return;
    sound = state == "on" ? Sound::On : Sound::Off;
    updateTabIdentity(result);
    host = result.value("host").toString(host);
    if (meetingId.isEmpty()) meetingId = result.value("meetingId").toString();
}
