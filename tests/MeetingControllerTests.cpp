#include "ui/MeetingControllerPane.h"
#include "ui/MeetingHandlerWindow.h"
#include "meetings/ZoomAudioControl.h"
#include "ui/PingStatusPanel.h"
#include "ui/WindowsTop.h"
#include "ui/AppTheme.h"
#include "captions/Settings.h"
#include "ui/MeetingAudioSummary.h"
#include "windows/ActiveTabPicker.h"
#include "windows/UiaWorker.h"

#include <QApplication>
#include <QCheckBox>
#include <QFrame>
#include <QFontDatabase>
#include <QGridLayout>
#include <QIcon>
#include <QImage>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>

#include <cstring>
#include <iostream>
#include <string>

namespace
{
// The test executable acts as its own worker so the real scheduler, pipes,
// and process deadlines can be exercised without opening a Chrome tab.
int runTestBatchWorker()
{
    using Operation = MeetingBatch::Operation;
    QString siteSound = "on";
    std::string line;
    while (std::getline(std::cin, line))
    {
        const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const QString id = request.value("tabRuntimeId").toString();
        if (id == "exit")
            return 7;
        if (id == "stall")
        {
            std::getline(std::cin, line);
            return 0;
        }
        QJsonObject result{
            {"requestKey", id == "wrong-key" ? QJsonValue("different-meeting") : request.value("requestKey")},
            {"ok", true}, {"verified", true}, {"changed", !id.startsWith("already")},
            {"bringToFront", request.value("bringToFront").toBool()},
            {"state", "muted"}, {"fixturePid", QCoreApplication::applicationPid()}
        };
        const auto action = static_cast<Operation>(request.value("operation").toInt());
        if (action != Operation::Mute) {
            result.remove("state");
            if (action == Operation::ReadSound) result.insert("changed", false);
            else siteSound = action == Operation::SoundOn ? "on" : "off";
            result.insert("soundState", siteSound);
            result.insert("operation", static_cast<int>(action));
        }
        if (id == "new-id")
            result.insert("tabRuntimeId", "resolved-tab");
        const QJsonObject message{{"type", "result"}, {"result", result}};
        std::cout << QJsonDocument(message).toJson(QJsonDocument::Compact).constData() << '\n' << std::flush;
    }
    return 0;
}
}

class MeetingControllerTests : public QObject
{
    Q_OBJECT

    static void setTestTab(ManagedMeeting& meeting, const QString& runtimeId)
    {
        meeting.tabRuntimeId = runtimeId;
        meeting.trackingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }

    static void populate(MeetingControllerPane& window, ManagedMeeting::Microphone microphone)
    {
        window.resize(1120, 720);
        // UI tests exercise card signals without calling UIA or touching Chrome.
        QObject::disconnect(&window, nullptr, window.worker_, nullptr);
        ManagedMeeting meeting;
        meeting.windowHandle = "1234";
        meeting.tabRuntimeId = "test-tab";
        meeting.title = "Audio test meeting";
        meeting.profileName = "Test profile";
        meeting.meetingId = "123456789";
        meeting.microphone = microphone;
        window.meetings_.append(meeting);
        window.refreshMeetingCards();
    }

private slots:
    void initTestCase()
    {
        // The offscreen plugin has no Windows font discovery.
        const QString fonts = qEnvironmentVariable("WINDIR") + "/Fonts/";
        QVERIFY(QFontDatabase::addApplicationFont(fonts + "segoeui.ttf") >= 0);
        QVERIFY(QFontDatabase::addApplicationFont(fonts + "segoeuib.ttf") >= 0);
        QVERIFY(QFontDatabase::addApplicationFont(fonts + "seguisb.ttf") >= 0);
        QFontDatabase::addApplicationFont(fonts + "seguisym.ttf");
        app_theme::apply(UiTheme::Dark);
    }

    void siteSoundChecksOnlyTheClickedCardUnlessSoundOffAllIsUsed()
    {
        using Operation = MeetingBatch::Operation;
        MeetingControllerPane window;
        QVERIFY(!window.dashboardSoundOffButton_->isEnabled());
        populate(window, ManagedMeeting::Microphone::Unmuted);
        window.meetings_.first().host = "app.zoom.us";
        window.meetings_.first().processId = 123;
        window.meetings_.first().windowProfile = "Work";
        auto second = window.meetings_.first();
        setTestTab(second, "second-tab");
        second.microphone = ManagedMeeting::Microphone::AudioNotConnected;
        second.sound = ManagedMeeting::Sound::On;
        window.meetings_.append(second);
        second.windowHandle = "ABCD";
        setTestTab(second, "other-profile");
        second.windowProfile = "Personal";
        second.sound = ManagedMeeting::Sound::Off;
        window.meetings_.append(second);
        setTestTab(second, "other-site");
        second.host = "us02web.zoom.us";
        second.sound = ManagedMeeting::Sound::Unknown;
        window.meetings_.append(second);
        window.refreshMeetingCards();
        window.show();
        QSignalSpy results(window.batch_, &MeetingBatch::meetingFinished);
        QSignalSpy done(window.batch_, &MeetingBatch::finished);
        const auto button = [&] { return window.meetingCards_.first()->findChild<QPushButton*>("soundButton"); };
        const auto key = window.meetings_.first().key();
        const auto otherCards = window.meetingCards_.mid(1);
        const auto checkOtherCards = [&] {
            QCOMPARE(window.meetingCards_.mid(1), otherCards);
            QCOMPARE(window.audioSummary_->item(1, 2)->text(), "On");
            QCOMPARE(window.audioSummary_->item(2, 2)->text(), "Off");
            QCOMPARE(window.audioSummary_->item(3, 2)->text(), "Unknown");
        };
        const auto checkSingleResult = [&](Operation operation) {
            QCOMPARE(results.size(), 1);
            const auto result = results.takeFirst().first().toJsonObject();
            QCOMPARE(result.value("requestKey").toString(), key);
            QCOMPARE(result.value("operation").toInt(), int(operation));
            QVERIFY(result.value("bringToFront").toBool());
            checkOtherCards();
        };
        window.audioSummary_->siteSoundCheckRequested(QString());
        QVERIFY(!window.meetingBusy_);
        QVERIFY(button() && button()->isEnabled());
        QCOMPARE(button()->text(), "Read Sound");
        button()->click();
        QVERIFY(window.batchRow_->isHidden());
        QCOMPARE(window.statusMessage(), "Checking site sound · Audio test meeting");
        QTRY_COMPARE(done.size(), 1);
        checkSingleResult(Operation::ReadSound);
        QCOMPARE(button()->text(), "Sound Off");
        QVERIFY(button()->toolTip().contains("Mute site"));
        QVERIFY(button()->toolTip().contains("app.zoom.us"));
        button()->click();
        QVERIFY(window.batchRow_->isHidden());
        QCOMPARE(window.statusMessage(), "Mute site · Audio test meeting");
        QVERIFY(!button()->isEnabled());
        QVERIFY(window.meetingCards_.at(1)->isEnabled());
        window.meetingCards_.at(1)->findChild<QPushButton*>("soundButton")->click();
        QVERIFY(!window.dashboardSoundOffButton_->isEnabled());
        QTRY_COMPARE(done.size(), 2);
        checkSingleResult(Operation::SoundOff);
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "Off");
        QCOMPARE(button()->text(), "Sound On");
        QVERIFY(button()->toolTip().contains("Unmute site"));
        button()->click();
        QTRY_COMPARE(done.size(), 3);
        checkSingleResult(Operation::SoundOn);
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "On");
        QCOMPARE(button()->text(), "Sound Off");

        window.onBatchMeetingFinished({{"ok", true}, {"verified", false}, {"soundState", "on"}, {"requestKey", key}});
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "Unknown");
        QCOMPARE(button()->text(), "Read Sound");
        QCOMPARE(window.audioSummary_->item(0, 1)->text(), "Unmuted");
        checkOtherCards();

        window.moveMeeting(window.meetings_.last().key(), key);
        QVERIFY(window.dashboardSoundOffButton_->isEnabled());
        window.dashboardSoundOffButton_->click();
        QVERIFY(!window.batchRow_->isHidden());
        for (auto* card : window.meetingCards_) QVERIFY(!card->isEnabled());
        QCOMPARE(window.batchProgress_->text(), "Checking meeting 1 of 4");
        QTRY_COMPARE(done.size(), 4);
        QCOMPARE(results.size(), window.meetings_.size());
        for (int index = 0; index < results.size(); ++index) {
            const auto& meeting = window.meetings_.at(window.cardOrder_.at(index));
            const auto result = results.at(index).first().toJsonObject();
            QCOMPARE(result.value("requestKey").toString(), meeting.key());
            QCOMPARE(result.value("operation").toInt(), int(Operation::SoundOff));
            QVERIFY(!result.value("bringToFront").toBool());
            QCOMPARE(meeting.sound, ManagedMeeting::Sound::Off);
        }
        QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Unmuted);
        QCOMPARE(window.meetings_.last().microphone, ManagedMeeting::Microphone::AudioNotConnected);
        QVERIFY(window.statusMessage().startsWith("Sound Off All"));
    }

    void importReadsMicrophoneAndSiteSoundSeparately()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Unknown);
        const QString key = window.meetings_.first().key();
        window.onImportedMeetingsPrepared({QJsonObject{
            {"ok", true}, {"requestKey", key}, {"state", "unmuted"}, {"controlName", "Mute"},
            {"activated", true}, {"tabRuntimeId", "test-tab"},
            {"siteSound", QJsonObject{{"ok", true}, {"verified", true}, {"soundState", "off"}, {"host", "app.zoom.us"}}}
        }});
        QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Unmuted);
        QCOMPARE(window.meetingCards_.first()->objectName(), QString("meetingCardActive"));
        QCOMPARE(window.meetingCountValue_->text(), QString("1/1"));
        QCOMPARE(window.meetings_.first().host, "app.zoom.us");
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "Off");
        window.onMicrophoneRead({{"ok", true}, {"requestKey", key}, {"state", "muted"}});
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "Off");
    }

    void reimportReconnectsOneStaleCardAndKeepsLiveCopiesSeparate()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        auto& original = window.meetings_.first();
        original.processId = 77;
        original.windowProfile = "Work";
        const auto key = original.key();
        auto selected = original.automationTarget();
        selected.remove("requestKey");
        selected.insert("zoomMeeting", true);
        selected.insert("windowHandle", "ABCD");
        selected.insert("tabRuntimeId", "recreated");

        const auto pick = [&](const QJsonArray& tabs) {
            QTimer::singleShot(0, &window, [] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                for (auto* box : dialog->findChildren<QCheckBox*>("tabImportCheck")) box->setChecked(true);
                dialog->accept();
            });
            window.onChromeTabsListed({{"ok", true}, {"tabs", tabs}});
        };
        QSignalSpy prepare(&window, &MeetingControllerPane::prepareImportedMeetingsRequested);
        pick({selected});
        QCOMPARE(prepare.size(), 1);
        QVERIFY(prepare.first().first().toJsonArray().first().toObject().value("bringToFront").toBool());
        QCOMPARE(window.meetings_.size(), 1);
        QCOMPARE(window.meetings_.first().key(), key);
        QCOMPARE(window.meetings_.first().windowHandle, "ABCD");
        QCOMPARE(window.meetings_.first().tabRuntimeId, "recreated");
        auto second = selected;
        second.insert("tabRuntimeId", "another-live-tab");
        auto anotherProfile = selected;
        anotherProfile.insert("windowHandle", "CCCC");
        anotherProfile.insert("windowProfile", "Personal");
        pick({selected, second, anotherProfile});
        QCOMPARE(window.meetings_.size(), 3);
        QVERIFY(window.meetings_.at(1).key() != key);
        QVERIFY(window.meetings_.at(2).key() != key);
        QCOMPARE(window.meetings_.at(2).windowProfile, "Personal");
        const auto prepared = prepare.last().first().toJsonArray();
        QCOMPARE(prepared.size(), 2);
        QVERIFY(!prepared.first().toObject().value("bringToFront").toBool());
        QVERIFY(prepared.last().toObject().value("bringToFront").toBool());
        window.setMeetingBusy(false, {});
        QSignalSpy activate(&window, &MeetingControllerPane::activationRequested);
        pick({selected});
        QCOMPARE(activate.size(), 1);
        QCOMPARE(activate.first().first().toJsonObject().value("requestKey").toString(), key);
        QCOMPARE(window.meetings_.size(), 3);
    }

    void microphoneButtonsRequestAndUpdateOnlyTheClickedMeeting()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        auto selected = window.meetings_.first();
        setTestTab(selected, "selected-tab");
        selected.title = "Selected meeting";
        window.meetings_.append(selected);
        window.refreshMeetingCards();
        const auto* otherCard = window.meetingCards_.first();
        QSignalSpy changes(&window, &MeetingControllerPane::microphoneSetRequested);
        QSignalSpy reads(&window, &MeetingControllerPane::microphoneReadRequested);
        QSignalSpy batches(window.batch_, &MeetingBatch::meetingStarted);
        for (bool mute : {false, true}) {
            auto* button = window.meetingCards_.last()->findChild<QPushButton*>(mute ? "dangerButton" : "secondaryButton");
            QVERIFY(button);
            button->click();
            QCOMPARE(changes.size(), 1);
            const auto args = changes.takeFirst();
            QCOMPARE(args.first().toJsonObject().value("requestKey").toString(), selected.key());
            QCOMPARE(args.at(1).toBool(), mute);
            QVERIFY(window.statusMessage().contains(selected.title));
            QVERIFY(!window.meetingCards_.last()->isEnabled());
            QVERIFY(otherCard->isEnabled());
            QVERIFY(window.batchRow_->isHidden());
            window.onMicrophoneSet({
                {"ok", true}, {"verified", true}, {"changed", true}, {"requestKey", selected.key()},
                {"requestedMuted", mute}, {"state", mute ? "muted" : "unmuted"}, {"controlName", mute ? "Unmute" : "Mute"},
                {"tabRuntimeId", "replacement-tab"}, {"windowHandle", "ABCD"}
            });
            QCOMPARE(window.meetings_.last().microphone, mute ? ManagedMeeting::Microphone::Muted : ManagedMeeting::Microphone::Unmuted);
            QCOMPARE(window.audioSummary_->item(1, 1)->text(), mute ? "Muted" : "Unmuted");
            QCOMPARE(window.meetingCards_.first(), otherCard);
            QCOMPARE(window.audioSummary_->item(0, 1)->text(), "Muted");
        }
        QCOMPARE(reads.size(), 0);
        QCOMPARE(batches.size(), 0);
        QCOMPARE(window.meetings_.last().key(), selected.key());
        QCOMPARE(window.meetings_.last().tabRuntimeId, "replacement-tab");
        QCOMPARE(window.meetings_.last().windowHandle, "ABCD");
        QCOMPARE(window.audioSummary_->item(1, 0)->data(Qt::UserRole).toString(), selected.key());
        QCOMPARE(window.meetingCards_.last()->objectName(), QString("meetingCardActive"));
        QCOMPARE(window.meetingCountValue_->text(), QString("2/2"));
    }

    void failedMicrophoneResultClearsCachedState()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        QTimer::singleShot(0, []
        {
            if (auto* message = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                message->accept();
        });
        window.onMicrophoneSet({
            {"ok", false}, {"verified", false}, {"requestedMuted", false},
            {"requestKey", window.meetings_.first().key()}, {"state", "unknown"},
            {"windowHandle", "ABCD"}, {"tabRuntimeId", "confirmed-tab"},
            {"error", "Zoom did not report the new state."}
        });
        QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Unknown);
        QCOMPARE(window.meetings_.first().tabRuntimeId, "confirmed-tab");
        QCOMPARE(window.meetings_.first().windowHandle, "ABCD");
        QCOMPARE(window.meetingCards_.first()->objectName(), QString("meetingCard"));
        QCOMPARE(window.meetingCountValue_->text(), QString("0/1"));
        QVERIFY(!window.meetingBusy_);
    }

    void meetingTitleIsReadOnly()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        auto* card = window.meetingCards_.first();
        QVERIFY(!card->findChild<QLineEdit*>("meetingTitle"));
        auto* title = card->findChild<QLabel*>("meetingTitle");
        QVERIFY(title);
        QCOMPARE(title->text(), window.meetings_.first().displayTitle());
    }

    void pinSelectsTheMeetingAndTracksItsWindow()
    {
        HWND hwnd = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Meeting test",
            WS_POPUP | WS_VISIBLE, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
        QVERIFY(hwnd);
        const auto cleanup = qScopeGuard([hwnd] { ::DestroyWindow(hwnd); });
        WindowsTop manager;
        WindowsTopSettings options;
        options.highlight = false;
        manager.configure(options);
        MeetingControllerPane window(nullptr, &manager);
        populate(window, ManagedMeeting::Microphone::Muted);
        auto& first = window.meetings_.first();
        first.windowHandle = QString::number(reinterpret_cast<quintptr>(hwnd), 16);
        first.processId = ::GetCurrentProcessId();
        const auto key = first.key();
        auto other = first;
        setTestTab(other, "second-tab");
        window.meetings_.append(other);
        window.refreshMeetingCards();
        const auto pin = [&](int index) {
            return window.meetingCards_.at(index)->findChild<QCheckBox*>("pinMeetingWindow");
        };
        QSignalSpy selecting(&window, &MeetingControllerPane::activationRequested);
        pin(0)->click();
        QCOMPARE(selecting.size(), 1);
        QCOMPARE(selecting.first().first().toJsonObject().value("requestKey").toString(), key);
        QVERIFY(!manager.isPinned(hwnd));
        window.onMeetingActivated({{"requestKey", key}, {"tabRuntimeId", "new-tab-id"}, {"ok", true}});
        QVERIFY(manager.isPinned(hwnd) && pin(0)->isChecked() && pin(1)->isChecked());
        QVERIFY(::GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
        pin(1)->click();
        QVERIFY(!manager.isPinned(hwnd) && !pin(0)->isChecked() && !pin(1)->isChecked());
        QCOMPARE(selecting.size(), 1);
        QVERIFY(manager.toggle(WindowAction::Pin, hwnd).isEmpty());
        QVERIFY(pin(0)->isChecked() && pin(1)->isChecked());
    }

    void taskbarAlertForPingWarningOrUnmutedMeetingInBackground()
    {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        MeetingHandlerWindow window(settings, layout);
        auto* ping = window.findChild<PingStatusPanel*>();
        QVERIFY(ping && window.captionsReady());
        auto& pane = *window.controller_;
        populate(pane, ManagedMeeting::Microphone::Muted);
        const auto checkAlert = [&](bool expectedInBackground) {
            window.updateTaskbarAlert(Qt::ApplicationActive);
            QVERIFY(!window.taskbarAlertActive_);
            window.updateTaskbarAlert(Qt::ApplicationInactive);
            QCOMPARE(window.taskbarAlertActive_, expectedInBackground);
        };
        checkAlert(false);
        emit ping->warningChanged(true);
        checkAlert(true);
        window.setWindowState(Qt::WindowMinimized);
        window.updateTaskbarAlert(Qt::ApplicationActive);
        QVERIFY(window.taskbarAlertActive_);
        window.setWindowState(Qt::WindowNoState);

        auto& first = pane.meetings_.first();
        first.microphone = ManagedMeeting::Microphone::Unmuted;
        pane.updateMeetingCard(first);
        checkAlert(true);
        emit ping->warningChanged(false);
        checkAlert(true);

        auto second = first;
        setTestTab(second, "second-tab");
        pane.meetings_.append(second);
        pane.refreshMeetingCards();
        pane.setMeetingsCollapsed(true);
        pane.meetings_.first().microphone = ManagedMeeting::Microphone::Muted;
        pane.updateMeetingCard(pane.meetings_.first());
        checkAlert(true);
        emit ping->warningChanged(true);
        pane.removeMeeting(second.key());
        checkAlert(true);
        emit ping->warningChanged(false);
        checkAlert(false);
    }

    void cardCloseWaitsForItsChromeTab()
    {
        MeetingControllerPane pane;
        populate(pane, ManagedMeeting::Microphone::Muted);
        auto second = pane.meetings_.first();
        setTestTab(second, "second-tab");
        pane.meetings_.append(second);
        pane.refreshMeetingCards();
        QSignalSpy requests(&pane, &MeetingControllerPane::closeTabRequested);
        auto* close = pane.meetingCards_.last()->findChild<QPushButton*>("cardCloseButton");
        QVERIFY(close);
        close->click();
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.first().first().toJsonObject(), second.automationTarget());
        QCOMPARE(pane.meetings_.size(), 2);
        QTimer::singleShot(0, [] {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) dialog->reject();
        });
        pane.onMeetingTabClosed({{"requestKey", second.key()}, {"ok", false}, {"error", "Tab unavailable"}});
        QCOMPARE(pane.meetings_.size(), 2);
        close->click();
        pane.onMeetingTabClosed({{"requestKey", second.key()}, {"ok", true}});
        QCOMPARE(pane.meetings_.size(), 1);
        QCOMPARE(pane.audioSummary_->rowCount(), 1);
        QCOMPARE(pane.meetings_.first().tabRuntimeId, "test-tab");
    }

    void closeRequiresOriginalZoomPage()
    {
        ManagedMeeting meeting;
        const QUrl zoom("https://us02web.zoom.us/wc/123456789/join");
        QVERIFY(!meeting.canClosePage(zoom, "doc"));
        meeting.documentRuntimeId = "doc";
        QVERIFY(meeting.canClosePage(zoom, "doc"));
        QVERIFY(!meeting.canClosePage(zoom, "other"));
        QVERIFY(!meeting.canClosePage(QUrl("https://example.org"), "doc"));
        meeting.meetingId = "123456789";
        QVERIFY(meeting.canClosePage(zoom, "reload"));
        QVERIFY(!meeting.canClosePage(QUrl("https://zoom.us/j/123456780"), "doc"));
        QVERIFY(!meeting.canClosePage(QUrl("https://example.org/j/123456789"), "doc"));
        meeting.meetingId.clear();
        meeting.personalRoom = "zoom.us/my/room";
        QVERIFY(meeting.canClosePage(QUrl("https://zoom.us/my/room/"), "reload"));
        QVERIFY(!meeting.canClosePage(QUrl("https://zoom.us/my/other"), "doc"));
    }

    void microphoneIgnoresParticipantsAndAmbiguity()
    {
        using namespace zoom_audio;
        QCOMPARE(classifyButton("Unmute my audio (Alt+A)"), Microphone::Muted);
        QCOMPARE(classifyButton("Mute (Alt + A)"), Microphone::Unmuted);
        QCOMPARE(classifyButton("Join Audio"), Microphone::AudioNotConnected);
        for (const auto* name : {"Mute All", "Unmute all", "Mute Alex", "Mute Alex's microphone", "Unmute John"})
            QCOMPARE(classifyButton(name), Microphone::Unknown);
        Choice choice;
        choice.consider(0, score("Mute", false, true));
        QCOMPARE(choice.index, -1);
        choice.consider(1, score("Unmute", false, false));
        choice.consider(2, score("Mute", false, false));
        QCOMPARE(choice.index, -1);
        choice.consider(3, score("Mute", true, false));
        QCOMPARE(choice.index, 3);
        choice.consider(4, score("Unmute", true, false));
        QCOMPARE(choice.index, -1);
    }

    void refusesUnrelatedPageInIsolatedChromeWindow()
    {
        const QString executable = qEnvironmentVariable("MEETING_HANDLER_TEST_CHROME");
        if (executable.isEmpty()) QSKIP("Set MEETING_HANDLER_TEST_CHROME to run the desktop Chrome integration test.");
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QFile page(profile.filePath("meeting.html"));
        QVERIFY(page.open(QIODevice::WriteOnly));
        page.write("<title>Fixture meeting</title>");
        page.close();
        const QString url = QUrl::fromLocalFile(page.fileName()).toString();
        QProcess chrome;
        chrome.start(executable, {"--user-data-dir=" + profile.path(), "--no-first-run",
            "--no-default-browser-check", "--disable-background-mode", "--force-renderer-accessibility",
            "--new-window", url + "#meeting", url + "#sibling"});
        QVERIFY(chrome.waitForStarted());
        const qint64 pid = chrome.processId();
        auto cleanup = qScopeGuard([&] { chrome.terminate(); chrome.waitForFinished(5000); });
        MeetingControllerPane pane;
        disconnect(pane.worker_, &UiaWorker::chromeTabsListed, &pane, &MeetingControllerPane::onChromeTabsListed);
        disconnect(pane.worker_, &UiaWorker::meetingTabClosed, &pane, &MeetingControllerPane::onMeetingTabClosed);
        QSignalSpy listed(pane.worker_, &UiaWorker::chromeTabsListed);
        const auto fixtureTabs = [&] {
            QJsonArray tabs;
            listed.clear();
            emit pane.pickupRequested();
            if (listed.isEmpty() && !listed.wait(10000)) return tabs;
            for (const auto& value : listed.last().first().toJsonObject().value("tabs").toArray()) {
                if (value.toObject().value("processId").toInteger() == pid) tabs.append(value);
            }
            return tabs;
        };
        QJsonArray tabs;
        QJsonObject target, sibling;
        QDeadlineTimer startup(15000);
        do {
            QTest::qWait(200);
            tabs = fixtureTabs();
            if (tabs.size() != 2) continue;
            target = tabs.at(0).toObject();
            sibling = tabs.at(1).toObject();
            if (target.value("selected").toBool()) std::swap(target, sibling);
            if (sibling.value("selected").toBool()) break;
        } while (!startup.hasExpired());
        QVERIFY2(sibling.value("selected").toBool(), QJsonDocument(tabs).toJson().constData());
        target.insert("meetingId", "123456789");
        pane.meetings_.append(ManagedMeeting::fromTab(target));
        pane.refreshMeetingCards();
        auto* close = pane.meetingCards_.first()->findChild<QPushButton*>("cardCloseButton");
        QVERIFY(close);
        QSignalSpy closed(pane.worker_, &UiaWorker::meetingTabClosed);
        close->click();
        QTRY_COMPARE_WITH_TIMEOUT(closed.size(), 1, 15000);
        const auto result = closed.first().first().toJsonObject();
        QVERIFY(!result.value("ok").toBool());
        QVERIFY2(result.value("error").toString().contains("original Zoom meeting"),
                 qPrintable(result.value("error").toString()));
        tabs = fixtureTabs();
        QCOMPARE(tabs.size(), 2);
        for (const auto& tab : tabs)
            if (tab.toObject().value("selected").toBool())
                QCOMPARE(tab.toObject().value("tabRuntimeId"), sibling.value("tabRuntimeId"));
    }

    void reordersMeetingsByDragTarget()
    {
        MeetingControllerPane window;
        QVERIFY(window.audioSummary_->isHidden());
        populate(window, ManagedMeeting::Microphone::Muted);
        auto second = window.meetings_.first();
        setTestTab(second, "second-tab");
        second.title = "Second meeting";
        second.chromeTabName = "Second meeting";
        second.microphone = ManagedMeeting::Microphone::AudioNotConnected;
        window.meetings_.append(second);
        window.refreshMeetingCards();
        const QString firstKey = window.meetings_.first().key();
        window.moveMeeting(second.key(), firstKey);
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), second.key());
        QCOMPARE(window.meetingCards_.last()->property("meetingKey").toString(), firstKey);
        QCOMPARE(window.audioSummary_->item(0, 0)->text(), "Audio test meeting");
        QCOMPARE(window.audioSummary_->item(0, 1)->text(), "Muted");
        QCOMPARE(window.audioSummary_->item(1, 0)->text(), second.title);
        QCOMPARE(window.audioSummary_->item(1, 1)->text(), "Disconnected");
        window.removeMeeting(firstKey);
        QCOMPARE(window.audioSummary_->rowCount(), 1);
        QCOMPARE(window.audioSummary_->item(0, 0)->text(), second.title);
        QCOMPARE(window.audioSummary_->item(0, 2)->text(), "Unknown");
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), second.key());
        window.removeMeeting(second.key());
        QCOMPARE(window.audioSummary_->rowCount(), 0);
        QVERIFY(window.audioSummary_->isHidden());
    }

    void doubleClickingMeetingNameRaisesItsTabAndMovesItsCardToTop()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        const auto first = window.meetings_.first();
        QStringList tableOrder{first.key()};
        for (int row = 1; row <= 5; ++row) {
            auto meeting = first;
            setTestTab(meeting, QString::number(row));
            if (row < 5)
                meeting.title = QString("Meeting %1").arg(row);
            tableOrder.append(meeting.key());
            window.meetings_.append(meeting);
        }
        window.meetings_.last().microphone = ManagedMeeting::Microphone::AudioNotConnected;
        window.refreshMeetingCards();
        window.resize(window.minimumWidth(), 360);
        window.show();

        auto* summary = window.audioSummary_;
        auto* cardScroll = window.meetingsArea_->verticalScrollBar();
        QSignalSpy tabActivation(&window, &MeetingControllerPane::activationRequested);
        connect(&window, &MeetingControllerPane::activationRequested, &window, [&](QJsonObject target) {
            target.insert("ok", true);
            window.onMeetingActivated(target);
        });
        QTRY_VERIFY(cardScroll->maximum() > 0);
        QTRY_VERIFY(summary->verticalScrollBar()->maximum() > 0);
        cardScroll->setValue(cardScroll->maximum());
        summary->scrollToBottom();
        const int tableScroll = summary->verticalScrollBar()->value();
        QVERIFY(tableScroll > 0);
        const int lastRow = summary->rowCount() - 1;
        const auto clickCell = [summary](int row, int column, bool doubleClick = false) {
            const QPoint center = summary->visualItemRect(summary->item(row, column)).center();
            QVERIFY(summary->viewport()->rect().contains(center));
            QTest::mouseClick(summary->viewport(), Qt::LeftButton, Qt::NoModifier, center);
            if (doubleClick)
                QTest::mouseDClick(summary->viewport(), Qt::LeftButton, Qt::NoModifier, center);
        };
        clickCell(lastRow, 0);
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), first.key());
        QCOMPARE(cardScroll->value(), cardScroll->maximum());
        QTest::keyClick(summary, Qt::Key_Return);
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), first.key());
        for (int column : {1, 2}) {
            clickCell(lastRow, column, true);
            QTRY_VERIFY(!window.meetingBusy_);
            QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), first.key());
            QCOMPARE(cardScroll->value(), cardScroll->maximum());
        }

        clickCell(lastRow, 0, true);
        QStringList cardOrder = tableOrder;
        cardOrder.move(lastRow, 0);
        for (int row = 0; row < tableOrder.size(); ++row) {
            QCOMPARE(summary->item(row, 0)->data(Qt::UserRole).toString(), tableOrder.at(row));
            const auto* card = window.meetingsLayout_->itemAtPosition(row, 0)->widget();
            QCOMPARE(card->property("meetingKey").toString(), cardOrder.at(row));
        }
        QCOMPARE(summary->item(lastRow, 1)->text(), "Disconnected");
        QCOMPARE(summary->item(lastRow, 2)->text(), "On");
        QTRY_COMPARE(cardScroll->value(), cardScroll->minimum());
        QCOMPARE(summary->verticalScrollBar()->value(), tableScroll);
        QCOMPARE(summary->currentRow(), lastRow);

        cardScroll->setValue(cardScroll->maximum());
        clickCell(lastRow, 0, true);
        QCOMPARE(cardScroll->value(), cardScroll->minimum());
        clickCell(lastRow - 1, 0, true);
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), tableOrder.at(lastRow - 1));
        QCOMPARE(window.meetingCards_.at(1)->property("meetingKey").toString(), tableOrder.last());
        QCOMPARE(tabActivation.count(), 3);
        QCOMPARE(tabActivation.first().first().toJsonObject().value("requestKey").toString(), tableOrder.last());
        QCOMPARE(tabActivation.last().first().toJsonObject().value("requestKey").toString(), tableOrder.at(lastRow - 1));
    }

    void muteAllFollowsCardOrderAndResolvedTabIds()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Unknown);
        const auto first = window.meetings_.first();
        auto second = first;
        setTestTab(second, "new-id");
        second.title = "Second meeting";
        window.meetings_.append(second);
        window.refreshMeetingCards();
        window.moveMeeting(second.key(), first.key());
        QSignalSpy started(window.batch_, &MeetingBatch::meetingStarted);
        QSignalSpy results(window.batch_, &MeetingBatch::meetingFinished);
        QSignalSpy done(window.batch_, &MeetingBatch::finished);
        QSignalSpy pickup(&window, &MeetingControllerPane::pickupRequested);
        QFrame* firstCard = nullptr;
        connect(window.batch_, &MeetingBatch::meetingFinished, this, [&](const QJsonObject& result) {
            if (result.value("requestKey").toString() != second.key())
                return;
            QVERIFY(window.meetingBusy_);
            QCOMPARE(window.meetingCountValue_->text(), "1/2");
            QCOMPARE(window.findMeeting(second.key())->tabRuntimeId, "resolved-tab");
            QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), second.key());
            QCOMPARE(window.audioSummary_->item(1, 0)->data(Qt::UserRole).toString(), second.key());
            QCOMPARE(window.audioSummary_->item(1, 1)->text(), "Muted");
            QCOMPARE(window.meetingCards_.at(1), firstCard);
            QCOMPARE(window.audioSummary_->item(0, 1)->text(), "Unknown");
            QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Unknown);
        });
        QCOMPARE(window.meetingCountValue_->text(), "0/2");
        window.dashboardMuteAllButton_->click();
        firstCard = window.meetingCards_.at(1);
        QCOMPARE(window.batchProgress_->text(), "Checking meeting 1 of 2");
        QVERIFY(!window.cancelRemaining_->isHidden());
        window.requestMuteAll();
        window.requestMeetingTabImport();
        QCOMPARE(pickup.size(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QCOMPARE(started.size(), 2);
        QCOMPARE(started.at(0).at(2).toString(), second.key());
        QCOMPARE(started.at(1).at(2).toString(), first.key());
        QCOMPARE(results.size(), 2);
        QCOMPARE(results.first().first().toJsonObject().value("fixturePid"),
                 results.last().first().toJsonObject().value("fixturePid"));
        QCOMPARE(window.meetingCountValue_->text(), "2/2");
        QVERIFY(window.batchProgress_->isHidden());
        QVERIFY(window.dashboardMuteAllButton_->isEnabled());
        QVERIFY(window.statusMessage().contains("2 muted, 0 already muted"));
        QCOMPARE(window.meetingCards_.first()->property("meetingKey").toString(), second.key());
        QCOMPARE(window.audioSummary_->item(0, 0)->data(Qt::UserRole).toString(), first.key());
        QCOMPARE(window.audioSummary_->item(1, 0)->data(Qt::UserRole).toString(), second.key());
    }

    void cancelRemainingFinishesCurrentAndSkipsTheRest()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Unmuted);
        QCOMPARE(window.audioSummary_->item(0, 1)->text(), "Unmuted");
        auto next = window.meetings_.first();
        setTestTab(next, "already");
        next.microphone = ManagedMeeting::Microphone::Muted;
        window.meetings_.append(next);
        auto skipped = window.meetings_.first();
        setTestTab(skipped, "skipped");
        window.meetings_.append(skipped);
        window.refreshMeetingCards();
        window.show();
        QCoreApplication::processEvents();
        const QColor unmutedRed = app_theme::warningBackground;
        const auto verifyHighlight = [&](int row, bool expected) {
            auto* card = window.meetingCards_.at(row);
            QCOMPARE(card->grab(QRect(card->width() / 2, 5, 1, 1)).toImage().pixelColor(0, 0) == unmutedRed, expected);
            auto* table = window.audioSummary_;
            for (int col = 0; col < table->columnCount(); ++col) {
                const QRect cell = table->visualItemRect(table->item(row, col));
                const QImage pixels = table->viewport()->grab(cell).toImage();
                int redPixels = 0;
                for (int y = 0; y < pixels.height(); ++y)
                    for (int x = 0; x < pixels.width(); ++x)
                        if (pixels.pixelColor(x, y) == unmutedRed) ++redPixels;
                QCOMPARE(redPixels > pixels.width() * pixels.height() / 2, expected);
            }
        };
        verifyHighlight(0, true);
        verifyHighlight(1, false);
        verifyHighlight(2, true);

        QSignalSpy started(window.batch_, &MeetingBatch::meetingStarted);
        QSignalSpy results(window.batch_, &MeetingBatch::meetingFinished);
        QSignalSpy done(window.batch_, &MeetingBatch::finished);
        const auto cancelClick = connect(window.batch_, &MeetingBatch::meetingStarted, this, [&](int number, int total, const QString&) {
            if (number != 2)
                return;
            QCOMPARE(total, 3);
            QCOMPARE(window.batchProgress_->text(), "Checking meeting 2 of 3");
            window.cancelRemaining_->click();
            QVERIFY(!window.cancelRemaining_->isEnabled());
            QVERIFY(window.meetingBusy_);
        });
        // Dismiss an unexpected prompt so the one-click assertion can report the regression.
        QTimer::singleShot(0, &window, [] {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        window.dashboardMuteAllButton_->click();
        QCOMPARE(started.size(), 1);
        QVERIFY(!QApplication::activeModalWidget());
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QCOMPARE(done.first().first().toInt(), 1);
        QCOMPARE(started.size(), 2);
        QCOMPARE(results.size(), 2);
        QCOMPARE(results.last().first().toJsonObject().value("requestKey").toString(), next.key());
        QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Muted);
        QCOMPARE(window.meetings_.last().microphone, skipped.microphone);
        verifyHighlight(0, false);
        verifyHighlight(2, true);
        QVERIFY(window.statusMessage().contains("1 muted, 1 already muted"));
        QVERIFY(window.statusMessage().contains("0 failed, 1 skipped"));
        QVERIFY(!window.meetingBusy_);
        QVERIFY(window.cancelRemaining_->isHidden());
        QVERIFY(window.dashboardMuteAllButton_->isEnabled());

        disconnect(cancelClick);
        window.dashboardMuteAllButton_->click();
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 2, 5000);
        QCOMPARE(done.last().first().toInt(), 0);
        QCOMPARE(results.size(), 5);
        QCOMPARE(results.last().first().toJsonObject().value("requestKey").toString(), skipped.key());
    }

    void batchRecoversFromWorkerFailure_data()
    {
        QTest::addColumn<QString>("fault");
        QTest::newRow("native call stalls") << QString("stall");
        QTest::newRow("worker exits") << QString("exit");
        QTest::newRow("mismatched meeting key") << QString("wrong-key");
    }

    void batchRecoversFromWorkerFailure()
    {
        QFETCH(QString, fault);
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        window.meetings_.first().tabRuntimeId = fault;
        window.refreshMeetingCards();
        MeetingBatch batch(nullptr, 1200);
        const QString failedKey = window.meetings_.first().key();
        connect(&batch, &MeetingBatch::meetingFinished, &window, [&](const QJsonObject& result) {
            if (result.value("requestKey").toString() == failedKey)
                window.onBatchMeetingFinished(result);
        });
        QSignalSpy started(&batch, &MeetingBatch::meetingStarted);
        QSignalSpy results(&batch, &MeetingBatch::meetingFinished);
        QSignalSpy done(&batch, &MeetingBatch::finished);
        QJsonArray targets;
        for (const QString& id : QStringList{"first", fault, "last"})
            targets.append(QJsonObject{{"requestKey", id == fault ? failedKey : "1234/" + id}, {"tabRuntimeId", id}});
        batch.start(MeetingBatch::Operation::Mute, targets);
        QTRY_COMPARE_WITH_TIMEOUT(done.size(), 1, 5000);
        QCOMPARE(done.first().first().toInt(), 0);
        QCOMPARE(started.size(), 3);
        QCOMPARE(results.size(), 3);
        const auto first = results.at(0).first().toJsonObject();
        const auto failed = results.at(1).first().toJsonObject();
        const auto last = results.at(2).first().toJsonObject();
        QCOMPARE(first.value("requestKey").toString(), "1234/first");
        QVERIFY(first.value("verified").toBool());
        QCOMPARE(failed.value("requestKey").toString(), failedKey);
        QVERIFY(!failed.value("ok").toBool());
        QVERIFY(!failed.value("verified").toBool());
        QCOMPARE(failed.value("timedOut").toBool(), fault == "stall");
        QCOMPARE(window.meetingCountValue_->text(), "0/1");
        QCOMPARE(window.meetings_.first().microphone, ManagedMeeting::Microphone::Unknown);
        QCOMPARE(window.meetingCards_.first()->objectName(), QString("meetingCard"));
        QCOMPARE(last.value("requestKey").toString(), "1234/last");
        QVERIFY(last.value("verified").toBool());
        QVERIFY(first.value("fixturePid") != last.value("fixturePid"));
    }

    void releaseWorkerRepliesWhileItsInputStaysOpen()
    {
        QProcess worker;
        worker.start(QString::fromUtf8(MEETING_APP_PATH), {"--meeting-batch-worker"});
        QVERIFY2(worker.waitForStarted(3000), qPrintable(worker.errorString()));
        for (const QString& handle : QStringList{"0", "ffffffffffffffff"})
        {
            const QJsonObject request{
                {"operation", static_cast<int>(MeetingBatch::Operation::Mute)},
                {"windowHandle", handle}, {"requestKey", handle}, {"tabRuntimeId", "missing"}
            };
            const auto line = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
            QCOMPARE(worker.write(line), line.size());
            QDeadlineTimer deadline(5000);
            QJsonObject reply;
            bool initialized = false;
            while (reply.isEmpty())
            {
                QVERIFY(!deadline.hasExpired());
                if (!worker.canReadLine())
                {
                    QVERIFY2(worker.waitForReadyRead(static_cast<int>(deadline.remainingTime())),
                             qPrintable(worker.errorString()));
                    continue;
                }
                const auto message = QJsonDocument::fromJson(worker.readLine()).object();
                if (message.value("type").toString() == "initialized")
                    initialized = message.value("ok").toBool();
                else if (message.value("type").toString() == "result")
                    reply = message.value("result").toObject();
            }
            QCOMPARE(reply.value("requestKey").toString(), handle);
            QVERIFY(!reply.value("ok").toBool());
            if (handle != "0")
                QVERIFY(initialized);
        }
        worker.closeWriteChannel();
        QVERIFY(worker.waitForFinished(3000));
        QCOMPARE(worker.exitCode(), 0);
    }

    void doubleClickRequestsTheChromeTab()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        QSignalSpy spy(&window, &MeetingControllerPane::activationRequested);
        QTest::mouseDClick(window.meetingCards_.first(), Qt::LeftButton, Qt::NoModifier, QPoint(8, 8));
        QCOMPARE(spy.count(), 1);
        const auto target = spy.takeFirst().first().toJsonObject();
        QCOMPARE(target, window.meetings_.first().automationTarget());
        QCOMPARE(target.value("meetingId").toString(), "123456789");
        window.onMeetingActivated({{"ok", true}, {"requestKey", target.value("requestKey")}});
        QSignalSpy muting(&window, &MeetingControllerPane::microphoneSetRequested);
        window.setMicrophone(window.meetings_.first().key(), false);
        QCOMPARE(muting.size(), 1);
        auto micTarget = muting.first().first().toJsonObject();
        QVERIFY(micTarget.take("bringToFront").toBool());
        QCOMPARE(micTarget, target);
        QVERIFY(!muting.first().at(1).toBool());
    }

    void meetingTabRecognition_data()
    {
        QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("title");
        QTest::addColumn<bool>("match");
        QTest::addColumn<QString>("id");
        QTest::newRow("web client") << "https://app.zoom.us/wc/12345678901/join" << "Weekly sync" << true << "12345678901";
        QTest::newRow("legacy join") << "https://zoomgov.com/wc/join/123456789" << "Weekly sync" << true << "123456789";
        QTest::newRow("invite") << "https://us02web.zoom.us/j/1234567890?pwd=example" << "Join" << true << "1234567890";
        QTest::newRow("personal room") << "https://company.zoom.com/my/personal.room" << "My room" << true << "";
        QTest::newRow("launcher") << "https://zoom.us/wc/launch?confno=123456789" << "Launch" << true << "123456789";
        QTest::newRow("background meeting") << "" << "Zoom Meeting - Zoom" << true << "";
        QTest::newRow("background call using mic") << "" << "Zoom Meeting - Microphone recording" << true << "";
        QTest::newRow("background call with audio") << "" << "Zoom Meeting - Zoom - Audio playing" << true << "";
        QTest::newRow("muted site with memory status") << "" << "Zoom Meeting - Audio muted - Memory usage - 17.0 MB" << true << "";
        QTest::newRow("background webinar") << "" << "Zoom Webinar" << true << "";
        QTest::newRow("background notes") << "" << "Zoom Meeting Notes" << false << "";
        QTest::newRow("search") << "" << "Zoom Meeting - Google Search" << false << "";
        QTest::newRow("unrelated tab with audio") << "" << "Zoom Meeting tips - Audio playing" << false << "";
        QTest::newRow("calendar") << "https://calendar.example/meetings" << "Zoom Meeting" << false << "";
        QTest::newRow("Zoom portal") << "https://zoom.us/account/meeting" << "Zoom Meeting" << false << "";
        QTest::newRow("lookalike host") << "https://zoom.us.example.com/j/123456789" << "Zoom Meeting" << false << "";
        QTest::newRow("internal page") << "chrome://settings" << "Zoom Meeting" << false << "";
        QTest::newRow("incomplete link") << "https://zoom.us/wc/join/123" << "Launch Meeting - Zoom" << false << "";
    }

    void meetingTabRecognition()
    {
        QFETCH(QString, address);
        QFETCH(QString, title);
        QFETCH(bool, match);
        QFETCH(QString, id);
        QString actualId = "old value";
        QCOMPARE(ActiveTabPicker::isZoomMeetingTab(QUrl(address), title, &actualId), match);
        QCOMPARE(actualId, id);
    }

    void pickupListsOnlyMeetingsAcrossProfiles()
    {
        MeetingControllerPane pane;
        QObject::disconnect(&pane, nullptr, pane.worker_, nullptr);
        const auto tab = [](QString name, QString profile, QString runtimeId, bool meeting) {
            return QJsonObject{{"tabName", name}, {"tabRuntimeId", runtimeId}, {"windowHandle", "1234"},
                {"profileName", profile}, {"profileKey", profile}, {"zoomMeeting", meeting}};
        };
        QJsonArray tabs{tab("Inbox", "Personal", "1", false)};
        connect(&pane, &MeetingControllerPane::pickupRequested, &pane, [&] {
            pane.onChromeTabsListed({{"ok", true}, {"tabs", tabs}, {"windowCount", 3}});
        });
        bool emptyMessage = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* message = qobject_cast<QMessageBox*>(dialog);
            emptyMessage = message && message->text().contains("No Zoom meeting tabs found");
            dialog->accept();
        });
        pane.dashboardPickUpButton_->click();
        QVERIFY(emptyMessage && pane.meetings_.isEmpty() && pane.dashboardPickUpButton_->isEnabled());

        tabs.append(tab("Design review", "Work", "2", true));
        tabs.append(tab("Zoom support", "Work", "3", false));
        tabs.append(tab("Standup", "Team", "4", true));
        tabs.append(tab("Planning", "Work", "5", true));
        QStringList shown, profiles;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            for (auto* label : dialog->findChildren<QLabel*>("profileHeading"))
                profiles.append(label->text());
            for (auto* box : dialog->findChildren<QCheckBox*>("tabImportCheck"))
                shown.append(box->text());
            for (auto* button : dialog->findChildren<QPushButton*>())
                if (button->text() == "Select all") button->click();
            auto* import = dialog->findChild<QPushButton*>("primaryButton");
            if (import && import->isEnabled()) import->click();
            else dialog->reject();
        });
        pane.dashboardPickUpButton_->click();
        QCOMPARE(profiles, QStringList({"Work", "Team"}));
        QCOMPARE(shown, QStringList({"Design review", "Planning", "Standup"}));
        QStringList imported;
        for (const auto& meeting : pane.meetings_) imported.append(meeting.tabRuntimeId);
        QCOMPARE(imported, QStringList({"2", "5", "4"}));
    }

    void importButtonCentersItsPlus_data()
    {
        QTest::addColumn<bool>("enabled");
        QTest::addColumn<bool>("pressed");
        QTest::addColumn<bool>("light");
        QTest::newRow("normal") << true << false << false;
        QTest::newRow("pressed") << true << true << false;
        QTest::newRow("disabled") << false << false << false;
        QTest::newRow("light") << true << false << true;
    }

    void importButtonCentersItsPlus()
    {
        QFETCH(bool, enabled);
        QFETCH(bool, pressed);
        QFETCH(bool, light);
        MeetingControllerPane window;
        window.show();
        app_theme::apply(light ? UiTheme::Light : UiTheme::Dark);
        auto* button = window.dashboardPickUpButton_;
        button->setEnabled(enabled);
        button->setDown(pressed);
        QCOMPARE(button->size(), QSize(24, 24));
        QCOMPARE(button->cursor().shape(), enabled ? Qt::PointingHandCursor : Qt::ArrowCursor);

        const QImage rendered = button->grab().toImage();
        for (qreal scale : {1.0, 2.0}) {
            const auto mode = enabled ? QIcon::Normal : QIcon::Disabled;
            const auto icon = button->icon().pixmap(button->iconSize(), scale, mode).toImage();
            QCOMPARE(icon.size(), button->iconSize() * scale);
            QCOMPARE(icon.pixelColor(0, 0).alpha(), 0);
            QCOMPARE(icon.pixelColor(icon.rect().center()),
                     qApp->palette().color(enabled ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText));
        }
        button->setIcon(QIcon());
        const QImage background = button->grab().toImage();
        QRect plus;
        for (int y = 0; y < rendered.height(); ++y) {
            for (int x = 0; x < rendered.width(); ++x) {
                if (rendered.pixel(x, y) != background.pixel(x, y))
                    plus |= QRect(x, y, 1, 1);
            }
        }
        QVERIFY(!plus.isEmpty());
        const QPoint offset = plus.center() - rendered.rect().center();
        const int tolerance = qCeil(rendered.devicePixelRatio());
        QVERIFY(qAbs(offset.x()) <= tolerance);
        QVERIFY(qAbs(offset.y()) <= tolerance);
        app_theme::apply(UiTheme::Dark);
    }

    void meetingGridFollowsItsViewport()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        for (int i = 1; i <= 3; ++i)
        {
            auto meeting = window.meetings_.first();
            setTestTab(meeting, QString::number(i));
            window.meetings_.append(meeting);
        }
        window.refreshMeetingCards();
        window.show();
        const auto lastCell = [&window] {
            const int item = window.meetingsLayout_->indexOf(window.meetingCards_.last());
            if (item < 0) return QPoint(-1, -1);
            int row, column, rowSpan, columnSpan;
            window.meetingsLayout_->getItemPosition(item, &row, &column, &rowSpan, &columnSpan);
            return QPoint(column, row);
        };
        const auto bounds = [&window](QWidget* widget) {
            return QRect(widget->mapTo(&window, QPoint()), widget->size());
        };
        for (const int width : {window.minimumWidth(), 512, 1500}) {
            window.resize(width, 720);
            QTRY_COMPARE(window.width(), width);
            QTRY_COMPARE(lastCell(), QPoint(0, 3));
            QTRY_COMPARE(window.meetingCards_.first()->width(), window.meetingsArea_->viewport()->width());
            const QRect header = bounds(window.collapseBar_);
            const QRect summary = bounds(window.audioSummary_);
            const QRect list = bounds(window.meetingsArea_);
            QVERIFY(header.bottom() < summary.top());
            QVERIFY(summary.bottom() < list.top());
            QCOMPARE(summary.left(), list.left());
            QCOMPARE(summary.right(), list.right());
            QCOMPARE(list.left(), window.width() - list.right() - 1);
            QRect previous = bounds(window.collapseButton_);
            for (auto* button : {window.dashboardMuteAllButton_, window.dashboardSoundOffButton_,
                                 window.dashboardPickUpButton_, window.connectionStatus_}) {
                const QRect current = bounds(button);
                QVERIFY(button->isVisible());
                QVERIFY(header.contains(current));
                QVERIFY(current.left() > previous.right());
                QVERIFY(qAbs(current.center().y() - header.center().y()) <= 1);
                previous = current;
            }
            for (auto* card : window.meetingCards_) {
                QCOMPARE(bounds(card).left(), bounds(window.meetingsArea_->viewport()).left());
                QCOMPARE(card->width(), window.meetingsArea_->viewport()->width());
            }
            QTRY_COMPARE(window.meetingsArea_->horizontalScrollBar()->maximum(), 0);
        }
        QVERIFY(bounds(window.meetingCards_.at(1)).top() >= bounds(window.meetingCards_.first()).bottom());
        window.resize(window.minimumWidth(), 360);
        QTRY_COMPARE(window.meetingsArea_->horizontalScrollBar()->maximum(), 0);
        QTRY_VERIFY(window.meetingsArea_->verticalScrollBar()->maximum() > 0);
        QTRY_COMPARE(window.audioSummary_->verticalScrollBar()->maximum(), 0);
        const int fourRowsHeight = window.audioSummary_->height();
        auto extra = window.meetings_.first();
        setTestTab(extra, "fifth-tab");
        window.meetings_.append(extra);
        window.refreshMeetingCards();
        QCOMPARE(window.audioSummary_->rowCount(), 5);
        QCOMPARE(window.audioSummary_->height(), fourRowsHeight);
        QTRY_VERIFY(window.audioSummary_->verticalScrollBar()->maximum() > 0);
        QVERIFY(window.meetingsArea_->height() > 0);
        window.setMeetingsCollapsed(true);
        QVERIFY(!window.audioSummary_->isVisible());
        QVERIFY(!window.dashboardMuteAllButton_->isVisible());
        QVERIFY(!window.dashboardSoundOffButton_->isVisible());
        window.setMeetingsCollapsed(false);
        QVERIFY(window.audioSummary_->isVisible());
        QVERIFY(window.dashboardMuteAllButton_->isVisible());
        QVERIFY(window.dashboardSoundOffButton_->isVisible());
    }

    void rendersCardStates()
    {
        MeetingControllerPane window;
        populate(window, ManagedMeeting::Microphone::Muted);
        window.meetings_.first().sound = ManagedMeeting::Sound::On;
        auto disconnected = window.meetings_.first();
        setTestTab(disconnected, "off-tab");
        disconnected.title = "Meeting with audio disconnected";
        disconnected.microphone = ManagedMeeting::Microphone::AudioNotConnected;
        disconnected.sound = ManagedMeeting::Sound::Off;
        window.meetings_.append(disconnected);
        auto unknown = disconnected;
        setTestTab(unknown, "unknown-tab");
        unknown.title = "Meeting awaiting a microphone read";
        unknown.profileName.clear();
        unknown.meetingId.clear();
        unknown.microphone = ManagedMeeting::Microphone::Unknown;
        unknown.sound = ManagedMeeting::Sound::Unknown;
        window.meetings_.append(unknown);
        window.refreshMeetingCards();
        QCOMPARE(window.meetingCards_.at(0)->objectName(), QString("meetingCardActive"));
        QCOMPARE(window.meetingCards_.at(1)->objectName(), QString("meetingCard"));
        QCOMPARE(window.meetingCards_.at(2)->objectName(), QString("meetingCard"));
        for (auto* card : window.meetingCards_) {
            QVERIFY(!card->findChild<QLabel*>("activeBadge"));
            QVERIFY(!card->findChild<QPushButton*>("activeRefreshButton"));
            QVERIFY(card->findChild<QCheckBox*>("pinMeetingWindow"));
        }
        QCOMPARE(window.meetingCountValue_->text(), QString("1/3"));
        window.show();
        QTest::qWait(100);
        auto* activeCard = window.meetingCards_.at(0);
        for (auto* button : activeCard->findChildren<QPushButton*>())
            QCOMPARE(button->cursor().shape(), button->isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
        QPushButton* unmute = nullptr;
        for (QPushButton* button : activeCard->findChildren<QPushButton*>())
        {
            if (button->text().contains(QStringLiteral("Unmute")))
                unmute = button;
        }
        auto* sound = activeCard->findChild<QPushButton*>("soundButton");
        QVERIFY(unmute != nullptr);
        QVERIFY(qAbs(unmute->width() * 2 - sound->width() * 3) <= 8);
        QCOMPARE(window.dashboardMuteAllButton_->accessibleName(), "Mute all meetings");
        QCOMPARE(window.dashboardSoundOffButton_->accessibleName(), "Sound off all meetings");
        for (auto* button : {window.dashboardMuteAllButton_, window.dashboardSoundOffButton_}) {
            QVERIFY(button->text().isEmpty());
            QVERIFY(!button->icon().pixmap(button->iconSize()).isNull());
            QVERIFY(button->toolTip().startsWith(button->accessibleName()));
            QCOMPARE(button->size(), window.dashboardPickUpButton_->size());
        }
        QCOMPARE(window.connectionStatus_->accessibleName(), QString("Connection status"));
        QCOMPARE(window.connectionStatus_->width(), window.connectionStatus_->height());
        QVERIFY(window.connectionStatus_->findChild<QLabel*>("railIcon") == nullptr);
        QCOMPARE(window.dashboardPickUpButton_->accessibleName(), QString("Pick up meeting tabs"));
        QVERIFY(window.dashboardPickUpButton_->findChild<QLabel*>("railCaption") == nullptr);
        QCOMPARE(window.meetingCountValue_->text(), QString("1/3"));
        QVERIFY(window.collapseButton_->text().contains(QStringLiteral("Meetings (1/3)")));
        QVERIFY(!window.uiaValue_->isVisible());
        for (QLabel* label : window.findChildren<QLabel*>())
        {
            QVERIFY(!label->text().contains(QStringLiteral("Managed Meetings")));
            QVERIFY(!label->text().contains(QStringLiteral("Controls read Zoom")));
            QVERIFY(!label->isVisible() || !label->text().contains(QStringLiteral("Active / total")));
            QVERIFY(!label->isVisible() || label->text() != QStringLiteral("Idle"));
        }
        QVERIFY(window.grab().save("meeting-card-sound-states.png"));
        window.resize(window.minimumWidth(), 720);
        QTest::qWait(100);
        const auto* lastSound = window.meetingCards_.last()->findChild<QPushButton*>("soundButton");
        QVERIFY(lastSound->width() >= lastSound->sizeHint().width());
        QVERIFY(window.grab().save("meeting-card-sound-states-minimum.png"));
        const QStringList microphones{"Muted", "Disconnected", "Unknown"};
        const QStringList soundStates{"On", "Off", "Unknown"};
        auto* summary = window.audioSummary_;
        QCOMPARE(window.findChildren<QTableWidget*>("meetingAudioStatus").size(), 1);
        QVERIFY(summary->isVisible());
        QCOMPARE(summary->rowCount(), window.meetingCards_.size());
        QCOMPARE(summary->horizontalHeaderItem(0)->text(), "Meeting");
        QCOMPARE(summary->horizontalHeaderItem(1)->text(), "Microphone");
        QCOMPARE(summary->horizontalHeaderItem(2)->text(), "Sound");
        QTRY_COMPARE(summary->horizontalScrollBar()->maximum(), 0);
        for (int index = 0; index < window.meetingCards_.size(); ++index)
        {
            const auto* card = window.meetingCards_.at(index);
            QVERIFY(!card->findChild<QWidget*>("meetingAudioStatus"));
            for (const auto* label : card->findChildren<QLabel*>()) {
                QVERIFY(label->text() != QStringLiteral("Test profile"));
                QVERIFY(!label->text().startsWith(QStringLiteral("Zoom Meeting ")));
                QVERIFY(!label->text().startsWith(QStringLiteral("Chrome (Window ")));
                QVERIFY(label->text() != QStringLiteral("Chrome tab"));
            }
            const auto* name = summary->item(index, 0);
            const auto* mic = summary->item(index, 1);
            const auto* soundState = summary->item(index, 2);
            QVERIFY(name && mic && soundState);
            QCOMPARE(name->text(), window.meetings_.at(index).title);
            QVERIFY(name->toolTip().contains(name->text()));
            QCOMPARE(mic->text(), microphones.at(index));
            QCOMPARE(soundState->text(), soundStates.at(index));
            for (const auto* value : {mic, soundState}) {
                const QRect cell = summary->visualItemRect(value);
                QVERIFY(summary->viewport()->rect().contains(cell));
                QVERIFY(cell.width() >= summary->fontMetrics().horizontalAdvance(value->text()));
            }
            int row = -1;
            int column = -1;
            int rowSpan = 0;
            int columnSpan = 0;
            window.meetingsLayout_->getItemPosition(
                window.meetingsLayout_->indexOf(window.meetingCards_.at(index)),
                &row, &column, &rowSpan, &columnSpan);
            QCOMPARE(row, index);
            QCOMPARE(column, 0);
            QCOMPARE(window.meetingCards_.at(index)->width(), window.meetingsArea_->viewport()->width());
        }
    }
};

int main(int argc, char* argv[])
{
    if (argc == 2 && std::strcmp(argv[1], "--meeting-batch-worker") == 0)
    {
        QCoreApplication app(argc, argv);
        return runTestBatchWorker();
    }
    QApplication app(argc, argv);
    MeetingControllerTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "MeetingControllerTests.moc"
