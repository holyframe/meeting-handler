#pragma once

#include <QObject>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <optional>

#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

class UiaWorker final : public QObject
{
    Q_OBJECT

public:
    explicit UiaWorker(QObject* parent = nullptr);
    ~UiaWorker() override;
    QJsonObject siteSound(const QJsonObject& target, std::optional<bool> turnOn);

public slots:
    void initialize();
    void scanChromeWindows();
    void inspectWindow(quintptr hwndValue);
    void listChromeTabs();
    void activateMeeting(const QJsonObject& target);
    void closeMeetingTab(const QJsonObject& target);
    void readMicrophone(const QJsonObject& target);
    void setMicrophoneMuted(const QJsonObject& target, bool muted);
    void prepareImportedMeetings(const QJsonArray& targets);
    void shutdown();

signals:
    void initialized(bool success, const QString& message);
    void chromeWindowsFound(const QJsonArray& windows);
    void inspectionFinished(const QJsonObject& result);
    void chromeTabsListed(const QJsonObject& result);
    void meetingActivated(const QJsonObject& result);
    void meetingTabClosed(const QJsonObject& result);
    void microphoneRead(const QJsonObject& result);
    void microphoneSet(const QJsonObject& result);
    void importedMeetingsPrepared(const QJsonArray& results);
    void diagnostic(const QString& message);

private:
    bool comInitialized_ = false;
    Microsoft::WRL::ComPtr<IUIAutomation> automation_;
    Microsoft::WRL::ComPtr<IUIAutomation2> automation2_;
};
