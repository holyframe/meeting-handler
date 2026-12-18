#pragma once

#include <QJsonObject>
#include <QString>
#include <QUuid>
#include <QUrl>

struct ManagedMeeting
{
    enum class Microphone { Unknown, Muted, Unmuted, AudioNotConnected };
    enum class Sound { Unknown, On, Off };

    QString trackingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString windowHandle;
    qint64 processId = 0;
    QString tabRuntimeId;
    QString title;
    QString chromeTabName;
    QString host;
    QString meetingId;
    QString personalRoom;
    QString windowProfile;
    QString documentRuntimeId;
    QString profileName;
    Microphone microphone = Microphone::Unknown;
    Sound sound = Sound::Unknown;

    const QString& key() const { return trackingId; }
    QString displayTitle() const { return title.isEmpty() ? QStringLiteral("Zoom meeting") : title; }
    QString automationName() const { return chromeTabName.isEmpty() ? title : chromeTabName; }
    quintptr handle() const
    {
        return static_cast<quintptr>(windowHandle.toULongLong(nullptr, 16));
    }

    static ManagedMeeting fromTab(const QJsonObject& tab);
    bool isSameTab(const QJsonObject& tab) const;
    bool recognizesMeeting(const QJsonObject& tab) const;
    bool canClosePage(const QUrl& address, const QString& documentId) const;
    bool hasKnownMicrophone() const
    {
        return microphone == Microphone::Muted || microphone == Microphone::Unmuted;
    }
    QJsonObject automationTarget() const;
    void updateTabIdentity(const QJsonObject& result);
    void applyObservation(const QJsonObject& result);
    void applySiteSound(const QJsonObject& result);
};
