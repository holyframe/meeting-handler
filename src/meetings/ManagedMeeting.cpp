#include "ManagedMeeting.h"
#include "windows/ActiveTabPicker.h"

ManagedMeeting ManagedMeeting::fromTab(const QJsonObject& tab)
{
    ManagedMeeting meeting;
    if (!tab.value("requestKey").toString().isEmpty())
        meeting.trackingId = tab.value("requestKey").toString();
    meeting.windowHandle = tab.value("windowHandle").toString();
    meeting.processId = tab.value("processId").toInteger();
    meeting.tabRuntimeId = tab.value("tabRuntimeId").toString();
    meeting.chromeTabName = tab.value("tabName").toString();
    meeting.title = ActiveTabPicker::pageTitle(meeting.chromeTabName);
    meeting.host = tab.value("host").toString();
    meeting.meetingId = tab.value("meetingId").toString();
    meeting.personalRoom = tab.value("personalRoom").toString();
    meeting.windowProfile = tab.value("windowProfile").toString();
    meeting.documentRuntimeId = tab.value("documentRuntimeId").toString();
    meeting.profileName = tab.value("profileName").toString();
    return meeting;
}

bool ManagedMeeting::isSameTab(const QJsonObject& tab) const
{
    if (processId != tab.value("processId").toInteger() || windowHandle != tab.value("windowHandle").toString() ||
        tabRuntimeId.isEmpty() || tabRuntimeId != tab.value("tabRuntimeId").toString()) return false;
    // A live tab can also navigate to a different meeting between imports.
    const auto number = tab.value("meetingId").toString();
    const auto room = tab.value("personalRoom").toString();
    return (number.isEmpty() || meetingId.isEmpty() || meetingId == number) &&
           (room.isEmpty() || personalRoom.isEmpty() || personalRoom == room);
}

bool ManagedMeeting::recognizesMeeting(const QJsonObject& tab) const
{
    if (processId != tab.value("processId").toInteger() || windowProfile != tab.value("windowProfile").toString())
        return false;
    if (!meetingId.isEmpty()) return meetingId == tab.value("meetingId").toString();
    if (!personalRoom.isEmpty()) return personalRoom == tab.value("personalRoom").toString();
    return !documentRuntimeId.isEmpty() && documentRuntimeId == tab.value("documentRuntimeId").toString();
}

bool ManagedMeeting::canClosePage(const QUrl& address, const QString& documentId) const
{
    QString number, room;
    if (address.isEmpty() || !ActiveTabPicker::isZoomMeetingTab(address, {}, &number, &room)) return false;
    if (!meetingId.isEmpty() || !personalRoom.isEmpty())
        return (!meetingId.isEmpty() && meetingId == number) || (!personalRoom.isEmpty() && personalRoom == room);
    return !documentRuntimeId.isEmpty() && documentRuntimeId == documentId && (host.isEmpty() || host == address.host());
}

QJsonObject ManagedMeeting::automationTarget() const
{
    return {
        {"windowHandle", windowHandle}, {"tabRuntimeId", tabRuntimeId},
        {"tabName", automationName()}, {"requestKey", key()},
        {"processId", processId}, {"host", host}, {"meetingId", meetingId},
        {"personalRoom", personalRoom}, {"windowProfile", windowProfile}, {"documentRuntimeId", documentRuntimeId}
    };
}

void ManagedMeeting::updateTabIdentity(const QJsonObject& result)
{
    windowHandle = result.value("windowHandle").toString(windowHandle);
    processId = result.value("processId").toInteger(processId);
    host = result.value("host").toString(host);
    if (!result.value("meetingId").toString().isEmpty()) meetingId = result.value("meetingId").toString();
    if (!result.value("personalRoom").toString().isEmpty()) personalRoom = result.value("personalRoom").toString();
    windowProfile = result.value("windowProfile").toString(windowProfile);
    documentRuntimeId = result.value("documentRuntimeId").toString(documentRuntimeId);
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
    updateTabIdentity(result);
    sound = Sound::Unknown;
    if (!result.value("ok").toBool() || !result.value("verified").toBool()) return;
    const QString state = result.value("soundState").toString();
    if (state != "on" && state != "off") return;
    sound = state == "on" ? Sound::On : Sound::Off;
}
