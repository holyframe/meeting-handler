#include "UiaWorker.h"

#include "ActiveTabPicker.h"
#include "ChromeWindowEnumerator.h"
#include "UiaTreeInspector.h"
#include "meetings/ManagedMeeting.h"
#include "meetings/ChromeMeetingTab.h"
#include "meetings/ZoomMeetingController.h"

#include <QJsonObject>

#include <objbase.h>
#include <UIAutomation.h>

using Microsoft::WRL::ComPtr;

UiaWorker::UiaWorker(QObject* parent)
    : QObject(parent)
{
}

UiaWorker::~UiaWorker()
{
    automation2_.Reset();
    automation_.Reset();

    if (comInitialized_)
    {
        CoUninitialize();
        comInitialized_ = false;
    }
}

void UiaWorker::initialize()
{
    if (automation_)
        return;

    if (!comInitialized_)
    {
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        if (FAILED(comHr))
        {
            emit initialized(false,
                QString("CoInitializeEx failed: 0x%1")
                    .arg(static_cast<quint32>(comHr), 8, 16, QLatin1Char('0')));
            return;
        }

        comInitialized_ = true;
    }

    const HRESULT createHr = CoCreateInstance(
        CLSID_CUIAutomation,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(automation_.GetAddressOf()));

    if (FAILED(createHr) || !automation_)
    {
        emit initialized(false,
            QString("Could not create CUIAutomation: 0x%1")
                .arg(static_cast<quint32>(createHr), 8, 16, QLatin1Char('0')));
        return;
    }

    if (SUCCEEDED(automation_.As(&automation2_)) && automation2_)
    {
        // Bound provider wait time so a stale/hung Chrome window is less likely
        // to stall the controller for the full default timeout.
        automation2_->put_ConnectionTimeout(2000);
        automation2_->put_TransactionTimeout(3000);
    }

    emit initialized(true, "Windows UI Automation initialized.");
}

void UiaWorker::scanChromeWindows()
{
    const QJsonArray windows =
        ChromeWindowEnumerator::enumerateVisibleChromeWindows();

    emit chromeWindowsFound(windows);
}

void UiaWorker::inspectWindow(quintptr hwndValue)
{
    initialize();

    if (!automation_)
    {
        emit inspectionFinished(QJsonObject{
            {"ok", false},
            {"error", "UI Automation could not be initialized."}
        });
        return;
    }

    HWND hwnd = reinterpret_cast<HWND>(hwndValue);

    UiaTreeInspector inspector(automation_.Get());
    const QJsonObject result = inspector.inspectWindow(hwnd);

    emit inspectionFinished(result);
}

void UiaWorker::listChromeTabs()
{
    initialize();

    if (!automation_)
    {
        emit chromeTabsListed(QJsonObject{
            {"ok", false},
            {"error", "UI Automation could not be initialized."}
        });
        return;
    }

    ActiveTabPicker picker(automation_.Get());
    emit chromeTabsListed(picker.listChromeTabs());
}

void UiaWorker::activateMeeting(const QJsonObject& target)
{
    initialize();

    QJsonObject result = automation_
        ? ZoomMeetingController(automation_.Get())
              .activateTab(ManagedMeeting::fromTab(target))
        : QJsonObject{{"ok", false}, {"error", "UI Automation could not be initialized."}};

    result.insert("requestKey", target.value("requestKey"));
    emit meetingActivated(result);
}

void UiaWorker::closeMeetingTab(const QJsonObject& target)
{
    initialize();
    QString error;
    const bool closed = ChromeMeetingTab(automation_.Get()).close(ManagedMeeting::fromTab(target), error);
    emit meetingTabClosed({{"requestKey", target.value("requestKey")}, {"ok", closed}, {"error", error}});
}

void UiaWorker::readMicrophone(const QJsonObject& target)
{
    initialize();

    QJsonObject result = automation_
        ? ZoomMeetingController(automation_.Get())
              .microphone(ManagedMeeting::fromTab(target), std::nullopt, true)
        : QJsonObject{{"ok", false}, {"error", "UI Automation could not be initialized."}};

    result.insert("requestKey", target.value("requestKey"));
    emit microphoneRead(result);
}

void UiaWorker::setMicrophoneMuted(const QJsonObject& target, bool muted)
{
    initialize();

    QJsonObject result = automation_
        ? ZoomMeetingController(automation_.Get())
              .microphone(ManagedMeeting::fromTab(target), muted, target.value("bringToFront").toBool())
        : QJsonObject{{"ok", false}, {"error", "UI Automation could not be initialized."}};

    result.insert("requestKey", target.value("requestKey"));
    result.insert("requestedMuted", muted);
    emit microphoneSet(result);
}

QJsonObject UiaWorker::siteSound(const QJsonObject& target, std::optional<bool> turnOn)
{
    initialize();
    auto result = automation_
        ? ZoomMeetingController(automation_.Get()).siteSound(ManagedMeeting::fromTab(target), turnOn,
                                                              target.value("bringToFront").toBool())
        : QJsonObject{{"ok", false}, {"error", "UI Automation could not be initialized."}};
    result.insert("requestKey", target.value("requestKey"));
    return result;
}

void UiaWorker::prepareImportedMeetings(const QJsonArray& targets)
{
    initialize();

    QJsonArray results;
    if (!automation_)
    {
        emit importedMeetingsPrepared(results);
        return;
    }

    const ZoomMeetingController controller(automation_.Get());

    for (const QJsonValue& value : targets)
    {
        const QJsonObject target = value.toObject();

        auto selected = ManagedMeeting::fromTab(target);
        const bool foreground = target.value("bringToFront").toBool();
        auto result = controller.microphone(selected, std::nullopt, foreground);
        if (result.value("activated").toBool()) {
            selected.updateTabIdentity(result);
            result.insert("siteSound", controller.siteSound(selected, std::nullopt, foreground));
        }
        result.insert("requestKey", target.value("requestKey"));
        results.append(result);
    }

    emit importedMeetingsPrepared(results);
}

void UiaWorker::shutdown()
{
    automation2_.Reset();
    automation_.Reset();

    if (comInitialized_)
    {
        CoUninitialize();
        comInitialized_ = false;
    }
}
