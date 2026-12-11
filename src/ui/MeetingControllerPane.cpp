#include "MeetingControllerPane.h"
#include "WindowsTop.h"
#include "AppTheme.h"
#include "MeetingAudioSummary.h"
#include "windows/UiaWorker.h"

#include <algorithm>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCursor>
#include <QDateTime>
#include <QDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHash>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSizePolicy>
#include <QStyle>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWidget>
#include <QMetaObject>

namespace
{
using Operation = MeetingBatch::Operation;
using Sound = ManagedMeeting::Sound;

constexpr int kMeetingCardWidth = 300;
constexpr int kContentMargin = 12;
constexpr int kMeetingsColumnMinimum = kMeetingCardWidth + 2 * kContentMargin;

QLabel* makeMutedLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName("mutedText");
    label->setWordWrap(true);
    return label;
}

QFrame* makePanel(QWidget* parent, const QString& objectName = "panel")
{
    auto* panel = new QFrame(parent);
    panel->setObjectName(objectName);
    return panel;
}

QLabel* hiddenLabel(const QString& text, const QString& objectName, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(objectName);
    label->hide();
    return label;
}

}

MeetingControllerPane::MeetingControllerPane(QWidget* parent, WindowsTop* windowsTop)
    : QWidget(parent), windowsTop_(windowsTop)
{
    setObjectName("meetingControllerPane");
    setAttribute(Qt::WA_StyledBackground);
    setMinimumWidth(kMeetingsColumnMinimum);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto* shell = new QVBoxLayout(this);
    shell->setContentsMargins(0, 0, 0, 0);
    shell->setSpacing(0);

    collapseBar_ = new QFrame(this);
    collapseBar_->setObjectName("collapseBar");
    collapseBar_->setFixedHeight(app_theme::paneHeaderHeight);
    auto* barLayout = new QHBoxLayout(collapseBar_);
    barLayout->setContentsMargins(8, 0, 8, 0);
    barLayout->setSpacing(6);
    collapseButton_ = new QPushButton(collapseBar_);
    collapseButton_->setObjectName("collapseMeetingsButton");
    collapseButton_->setAccessibleName("Collapse meetings");
    collapseButton_->setToolTip("Hide the meeting controls");
    collapseButton_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    barLayout->addWidget(collapseButton_, 1);
    setFocusProxy(collapseButton_);

    const auto addHeaderButton = [this, barLayout](const QString& objectName, const QString& iconPath,
                                                  const QString& name) {
        auto* button = new QPushButton(collapseBar_);
        button->setObjectName(objectName);
        button->setProperty("meetingHeaderAction", true);
        button->setIcon(app_theme::buttonIcon(iconPath));
        button->setIconSize(QSize(16, 16));
        button->setAccessibleName(name);
        button->setFocusPolicy(Qt::StrongFocus);
        button->setFixedSize(24, 24);
        barLayout->addWidget(button, 0, Qt::AlignVCenter);
        return button;
    };
    dashboardMuteAllButton_ = addHeaderButton("muteAllMeetingsButton", ":/icons/microphone-off.svg",
                                              tr("Mute all meetings"));
    dashboardMuteAllButton_->setEnabled(false);
    dashboardSoundOffButton_ = addHeaderButton("soundOffAllMeetingsButton", ":/icons/speaker-off.svg",
                                               tr("Sound off all meetings"));
    dashboardSoundOffButton_->setEnabled(false);
    dashboardPickUpButton_ = addHeaderButton("importMeetingTabsButton", ":/icons/import-meeting-tabs.svg",
                                             tr("Pick up meeting tabs"));
    dashboardPickUpButton_->setToolTip(QStringLiteral("Pick up one or more Chrome meeting tabs."));

    connectionStatus_ = new QPushButton(collapseBar_);
    connectionStatus_->setObjectName("railConnectionButton");
    connectionStatus_->setFocusPolicy(Qt::StrongFocus);
    connectionStatus_->setAccessibleName("Connection status");
    connectionStatus_->setProperty("connection", "idle");
    connectionStatus_->setEnabled(false);
    connectionStatus_->setFixedSize(10, 10);
    barLayout->addWidget(connectionStatus_, 0, Qt::AlignVCenter);
    uiaValue_ = hiddenLabel("Idle", "railValue", connectionStatus_);
    uiaDetail_ = hiddenLabel("Starts on first inspection", "railDetail", connectionStatus_);

    dashboardPage_ = createDashboardPage();
    refreshCollapseTitle();
    shell->addWidget(collapseBar_);
    shell->addWidget(dashboardPage_, 1);
    logWindow_ = createLogWindow();
    connect(logWindow_, &QDialog::finished, this, [this] { emit logVisibilityChanged(false); });

    connect(collapseButton_, &QPushButton::clicked, this, [this] {
        setMeetingsCollapsed(true);
    });

    connect(dashboardPickUpButton_, &QPushButton::clicked,
            this, &MeetingControllerPane::requestMeetingTabImport);

    connect(inspectButton_, &QPushButton::clicked,
            this, &MeetingControllerPane::inspectSelectedWindow);

    connect(chromeWindowCombo_, &QComboBox::currentIndexChanged,
            this, [this](int index)
    {
        Q_UNUSED(index);
        inspectButton_->setEnabled(
            !chromeWindowCombo_->currentData().toString().isEmpty());
    });

    workerThread_ = new QThread(this);
    worker_ = new UiaWorker();
    worker_->moveToThread(workerThread_);

    connect(this, &MeetingControllerPane::scanRequested,
            worker_, &UiaWorker::scanChromeWindows, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::inspectRequested,
            worker_, &UiaWorker::inspectWindow, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::pickupRequested,
            worker_, &UiaWorker::listChromeTabs, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::chromeTabsListed,
            this, &MeetingControllerPane::onChromeTabsListed, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::activationRequested,
            worker_, &UiaWorker::activateMeeting, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::closeTabRequested, worker_, &UiaWorker::closeMeetingTab, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::meetingTabClosed, this, &MeetingControllerPane::onMeetingTabClosed);
    connect(worker_, &UiaWorker::meetingActivated,
            this, &MeetingControllerPane::onMeetingActivated, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::microphoneReadRequested,
            worker_, &UiaWorker::readMicrophone, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::microphoneRead,
            this, &MeetingControllerPane::onMicrophoneRead, Qt::QueuedConnection);
    connect(this, &MeetingControllerPane::microphoneSetRequested,
            worker_, &UiaWorker::setMicrophoneMuted, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::microphoneSet,
            this, &MeetingControllerPane::onMicrophoneSet, Qt::QueuedConnection);
    batch_ = new MeetingBatch(this);
    connect(batch_, &MeetingBatch::meetingStarted, this, [this](int number, int total, const QString& key) {
        if (!activeMeetingKey_.isEmpty())
            return;
        const auto* meeting = findMeeting(key);
        const QString progress = QString("Checking meeting %1 of %2").arg(number).arg(total);
        batchProgress_->setText(progress);
        batchProgress_->setToolTip(meeting ? meeting->title : QString());
        batchRow_->show();
        batchProgress_->show();
        cancelRemaining_->setEnabled(number < total);
        cancelRemaining_->show();
        setStatusMessage(meeting ? progress + " · " + meeting->title : progress);
    });
    connect(batch_, &MeetingBatch::meetingFinished, this, &MeetingControllerPane::onBatchMeetingFinished);
    connect(batch_, &MeetingBatch::finished, this, &MeetingControllerPane::onBatchFinished);
    connect(batch_, &MeetingBatch::initialized, this, &MeetingControllerPane::onInitialized);
    connect(batch_, &MeetingBatch::diagnostic, this, &MeetingControllerPane::appendLog);
    connect(cancelRemaining_, &QPushButton::clicked, this, [this] {
        batch_->cancelRemaining();
        cancelRemaining_->setEnabled(false);
        batchProgress_->setText("Finishing the current meeting");
        appendLog("Cancelled the remaining meetings in this batch.");
    });
    connect(this, &MeetingControllerPane::prepareImportedMeetingsRequested,
            worker_, &UiaWorker::prepareImportedMeetings, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::importedMeetingsPrepared,
            this, &MeetingControllerPane::onImportedMeetingsPrepared, Qt::QueuedConnection);

    connect(dashboardMuteAllButton_, &QPushButton::clicked,
            this, &MeetingControllerPane::requestMuteAll);
    connect(dashboardSoundOffButton_, &QPushButton::clicked,
            this, [this] { runMeetingAction(Operation::SoundOff); });
    connect(audioSummary_, &MeetingAudioSummary::siteSoundCheckRequested, this, [this](const QString& key) {
        runMeetingAction(Operation::ReadSound, key);
    });
    connect(worker_, &UiaWorker::initialized,
            this, &MeetingControllerPane::onInitialized, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::chromeWindowsFound,
            this, &MeetingControllerPane::onChromeWindowsFound, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::inspectionFinished,
            this, &MeetingControllerPane::onInspectionFinished, Qt::QueuedConnection);
    connect(worker_, &UiaWorker::diagnostic,
            this, &MeetingControllerPane::appendLog, Qt::QueuedConnection);
    connect(workerThread_, &QThread::finished,
            worker_, &QObject::deleteLater);

    setStatusMessage(
        "Ready · Pick up meeting tabs to check microphones and site sound");
    workerThread_->start();
}

MeetingControllerPane::~MeetingControllerPane()
{
    delete batch_;
    if (workerThread_ && workerThread_->isRunning())
    {
        if (worker_)
        {
            QMetaObject::invokeMethod(
                worker_, "shutdown", Qt::BlockingQueuedConnection);
        }

        workerThread_->quit();
        workerThread_->wait();
    }
}

QWidget* MeetingControllerPane::createDashboardPage()
{
    auto* page = new QWidget(this);
    page->setObjectName("pageRoot");
    page->setAttribute(Qt::WA_StyledBackground);

    auto* contentLayout = new QVBoxLayout(page);
    contentLayout->setContentsMargins(kContentMargin, 8, kContentMargin, 8);
    contentLayout->setSpacing(8);
    contentLayout->setAlignment(Qt::AlignTop);

    meetingCountValue_ = hiddenLabel("0/0", "railValue", page);
    meetingCountDetail_ = hiddenLabel("Active / total", "railDetail", page);
    meetingCountLabel_ = hiddenLabel("0", "countPill", page);

    audioSummary_ = new MeetingAudioSummary(page);
    connect(audioSummary_, &MeetingAudioSummary::meetingNameDoubleClicked, this, [this](const QString& key) {
        if (cardOrder_.isEmpty() || !ensureMeetingIdle())
            return;
        moveMeeting(key, meetings_.at(cardOrder_.first()).key());
        auto* scroll = meetingsArea_->verticalScrollBar();
        scroll->setValue(scroll->minimum());
        activateMeeting(key);
    });
    contentLayout->addWidget(audioSummary_);

    batchRow_ = new QWidget(page);
    batchRow_->setObjectName("batchRow");
    auto* meetingHeader = new QHBoxLayout(batchRow_);
    meetingHeader->setContentsMargins(0, 0, 0, 0);
    meetingHeader->setSpacing(8);
    batchProgress_ = new QLabel(batchRow_);
    batchProgress_->setObjectName("batchProgress");
    batchProgress_->setWordWrap(true);
    cancelRemaining_ = new QPushButton("Cancel remaining", batchRow_);
    cancelRemaining_->setObjectName("secondaryButton");
    cancelRemaining_->setToolTip("Finish the current meeting and skip the remaining meetings.");
    meetingHeader->addWidget(batchProgress_, 1);
    meetingHeader->addWidget(cancelRemaining_);
    batchRow_->hide();
    contentLayout->addWidget(batchRow_);

    auto* meetingsArea = new QScrollArea(page);
    meetingsArea_ = meetingsArea;
    meetingsArea->setObjectName("meetingsScrollArea");
    meetingsArea->setWidgetResizable(true);
    meetingsArea->setFrameShape(QFrame::NoFrame);
    meetingsArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    meetingsArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto* meetingsContent = new QWidget(meetingsArea);
    meetingsContent->setObjectName("meetingsContent");
    meetingsContent->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    auto* meetingsLayout = new QGridLayout(meetingsContent);
    meetingsLayout->setSizeConstraint(QLayout::SetNoConstraint);
    meetingsLayout->setContentsMargins(0, 0, 0, 0);
    meetingsLayout->setHorizontalSpacing(0);
    meetingsLayout->setVerticalSpacing(12);
    meetingsLayout->setAlignment(Qt::AlignTop);
    meetingsLayout_ = meetingsLayout;

    auto* emptyCard = makePanel(meetingsContent, "emptyMeetingsCard");
    meetingEmptyCard_ = emptyCard;
    auto* emptyLayout = new QVBoxLayout(emptyCard);
    emptyLayout->setSizeConstraint(QLayout::SetNoConstraint);
    emptyLayout->setContentsMargins(16, 10, 16, 10);
    emptyLayout->setSpacing(4);
    emptyLayout->setAlignment(Qt::AlignCenter);

    auto* emptyIcon = new QLabel("▣", emptyCard);
    emptyIcon->setObjectName("emptyIcon");
    emptyIcon->setAlignment(Qt::AlignCenter);
    auto* emptyTitle = new QLabel("No meetings picked up", emptyCard);
    emptyTitle->setObjectName("emptyTitle");
    emptyTitle->setAlignment(Qt::AlignCenter);
    auto* emptyDescription = makeMutedLabel("Select + to import Zoom meeting tabs from Chrome.", emptyCard);
    emptyDescription->setAlignment(Qt::AlignCenter);
    emptyDescription->setMinimumWidth(0);
    emptyDescription->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    emptyLayout->addWidget(emptyIcon);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(emptyDescription);

    meetingsArea->setWidget(meetingsContent);
    meetingsArea->viewport()->installEventFilter(this);
    contentLayout->addWidget(meetingsArea, 1);
    layoutMeetingCards();
    refreshHeaderActions();

    return page;
}

QDialog* MeetingControllerPane::createLogWindow()
{
    auto* page = new QDialog(this);
    page->setWindowTitle(tr("Meeting Handler — Activity Log"));
    page->resize(800, 500);
    page->setObjectName("appLogPanel");
    page->setAttribute(Qt::WA_StyledBackground);

    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(28, 22, 28, 20);
    layout->setSpacing(16);

    auto* title = new QLabel("Log", page);
    title->setObjectName("sectionTitle");
    auto* subtitle = makeMutedLabel(
        "Caption actions, meeting actions, and UI Automation events are kept here.",
        page);
    subtitle->setObjectName("pageSubtitle");
    layout->addWidget(title);
    layout->addWidget(subtitle);

    auto* browserPanel = makePanel(page, "panel");
    auto* browserLayout = new QVBoxLayout(browserPanel);
    browserLayout->setContentsMargins(16, 14, 16, 14);
    browserLayout->setSpacing(10);

    auto* browserTitle = new QLabel("CHROME WINDOW INSPECTOR", browserPanel);
    browserTitle->setObjectName("panelHeading");
    browserLayout->addWidget(browserTitle);

    auto* browserLabel = new QLabel("Chrome window", browserPanel);
    browserLabel->setObjectName("mutedText");

    chromeWindowCombo_ = new QComboBox(browserPanel);
    chromeWindowCombo_->setObjectName("chromeWindowCombo");
    chromeWindowCombo_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    chromeWindowCombo_->setMinimumContentsLength(22);
    browserLabel->setBuddy(chromeWindowCombo_);
    chromeWindowCombo_->addItem("Click Refresh to list Chrome windows", QString());

    auto* refreshButton = new QPushButton("⟳  Refresh", browserPanel);
    refreshButton->setObjectName("secondaryButton");
    refreshButton->setMinimumHeight(40);

    inspectButton_ = new QPushButton("Inspect Selected Window", browserPanel);
    inspectButton_->setObjectName("secondaryButton");
    inspectButton_->setMinimumHeight(40);
    inspectButton_->setEnabled(false);

    auto* selector = new QHBoxLayout;
    selector->addWidget(browserLabel);
    selector->addWidget(chromeWindowCombo_, 1);
    auto* actions = new QHBoxLayout;
    actions->addWidget(refreshButton);
    actions->addWidget(inspectButton_);
    actions->addStretch();
    auto* controls = new QFormLayout;
    controls->setRowWrapPolicy(QFormLayout::WrapLongRows);
    controls->setLayout(0, QFormLayout::LabelRole, selector);
    controls->setLayout(0, QFormLayout::FieldRole, actions);
    browserLayout->addLayout(controls);
    layout->addWidget(browserPanel);

    diagnosticsTabs_ = new QTabWidget(page);
    diagnosticsTabs_->setObjectName("diagnosticsTabs");

    liveDiagnostics_ = new QPlainTextEdit(diagnosticsTabs_);
    liveDiagnostics_->setObjectName("appLog");
    liveDiagnostics_->setReadOnly(true);
    liveDiagnostics_->setPlaceholderText(
        "Caption actions, meeting actions, and UI Automation events appear here.");

    accessibilityTree_ = new QPlainTextEdit(diagnosticsTabs_);
    accessibilityTree_->setObjectName("diagnosticsText");
    accessibilityTree_->setReadOnly(true);
    accessibilityTree_->setPlaceholderText(
        "Inspect a Chrome window to view its UI Automation accessibility tree.");

    diagnosticsTabs_->addTab(liveDiagnostics_, "Log");
    diagnosticsTabs_->addTab(accessibilityTree_, "Accessibility Tree");
    layout->addWidget(diagnosticsTabs_, 1);

    auto* note = makeMutedLabel(
        "Inspection reads the accessibility tree and does not change the meeting.",
        page);
    layout->addWidget(note);

    connect(refreshButton, &QPushButton::clicked,
            this, &MeetingControllerPane::refreshChromeWindows);

    return page;
}

void MeetingControllerPane::setLogVisible(bool visible)
{
    if (visible) {
        diagnosticsTabs_->setCurrentWidget(liveDiagnostics_);
        if (logWindow_->isMinimized()) logWindow_->showNormal();
        else logWindow_->show();
        logWindow_->raise();
        logWindow_->activateWindow();
    } else {
        logWindow_->hide();
    }
    emit logVisibilityChanged(visible);
}

void MeetingControllerPane::setMeetingsCollapsed(bool collapsed)
{
    if (meetingsCollapsed_ == collapsed)
        return;
    emit meetingsCollapseAboutToChange();
    meetingsCollapsed_ = collapsed;
    setVisible(!collapsed);
    emit meetingsCollapsedChanged(collapsed);
}

void MeetingControllerPane::onInitialized(bool success, const QString& message)
{
    updateUiaStatus(success, message);
}

void MeetingControllerPane::updateUiaStatus(bool ready, const QString& message)
{
    const QString state = ready ? "Ready" : "Unavailable";
    uiaValue_->setText(state);
    uiaDetail_->setText(ready
        ? "Windows UI Automation initialized"
        : "Initialization failed");
    refreshHeaderActions();

    if (!meetingBusy_)
        setStatusMessage(message);
    appendLog(message);
}

void MeetingControllerPane::refreshChromeWindows()
{
    if (scanInProgress_)
        return;

    scanInProgress_ = true;
    setStatusMessage("Scanning visible Chrome windows...");
    appendLog("Chrome window scan started.");
    emit scanRequested();
}

void MeetingControllerPane::onChromeWindowsFound(const QJsonArray& windows)
{
    scanInProgress_ = false;

    chromeWindowCombo_->clear();
    if (windows.isEmpty())
    {
        chromeWindowCombo_->addItem("No Chrome windows detected", QString());
    }
    else
    {
        for (const QJsonValue& value : windows)
        {
            const QJsonObject item = value.toObject();
            const QString title = item.value("title").toString().isEmpty()
                ? "Chrome window"
                : item.value("title").toString();
            const QString hwnd = item.value("hwnd").toString();
            const QString profile = item.value("profileName").toString();
            const QString label = profile.isEmpty()
                ? QString("%1  ·  PID %2").arg(title).arg(item.value("processId").toInteger())
                : QString("%1  ·  %2").arg(title, profile);
            chromeWindowCombo_->addItem(label, hwnd);
        }
    }

    const int count = windows.size();
    inspectButton_->setEnabled(
        !chromeWindowCombo_->currentData().toString().isEmpty());

    setStatusMessage(
        QString("Chrome scan complete · %1 visible window(s) detected").arg(count));
    appendLog(QString("Chrome window scan completed: %1 visible window(s) found.")
                  .arg(count));
}

quintptr MeetingControllerPane::selectedWindowHandle() const
{
    bool ok = false;
    const qulonglong value =
        chromeWindowCombo_->currentData().toString().toULongLong(&ok, 16);
    return ok ? static_cast<quintptr>(value) : 0;
}

void MeetingControllerPane::inspectSelectedWindow()
{
    const quintptr hwnd = selectedWindowHandle();
    if (!hwnd)
    {
        appendLog("Inspection skipped: no Chrome window is selected.");
        return;
    }

    inspectButton_->setEnabled(false);
    setStatusMessage("Inspecting selected Chrome window through UI Automation...");
    appendLog("UIA inspection requested for HWND 0x"
        + QString::number(static_cast<qulonglong>(hwnd), 16).toUpper());
    emit inspectRequested(hwnd);
}

void MeetingControllerPane::onInspectionFinished(const QJsonObject& result)
{
    accessibilityTree_->setPlainText(
        QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Indented)));
    setLogVisible(true);
    diagnosticsTabs_->setCurrentWidget(accessibilityTree_);

    if (result.value("ok").toBool())
    {
        const int count = result.value("visitedNodes").toInt();
        setStatusMessage(
            QString("UIA inspection complete · %1 nodes visited").arg(count));
        appendLog(QString("UIA inspection completed: %1 nodes visited.").arg(count));
    }
    else
    {
        const QString error = result.value("error").toString();
        setStatusMessage("UIA inspection failed");
        appendLog("UIA inspection failed: " + error);
    }

    inspectButton_->setEnabled(
        !chromeWindowCombo_->currentData().toString().isEmpty());
}

namespace
{
QString tabDetailText(const QJsonObject& tab)
{
    QStringList parts;

    const QString id = tab.value("meetingId").toString();
    if (!id.isEmpty())
        parts.append(QString("Zoom meeting %1").arg(id));
    else if (tab.value("addressKnown").toBool())
        parts.append(tab.value("host").toString());
    else
        parts.append("Identified by Zoom tab title");

    if (tab.value("selected").toBool())
        parts.append("Shown in this window");

    return parts.join("   ·   ");
}

QList<int> askTabsToImport(QWidget* parent, const QJsonArray& tabs)
{
    QDialog dialog(parent);
    dialog.setObjectName("tabImportDialog");
    dialog.setWindowTitle("Import meeting tabs");
    dialog.setModal(true);
    dialog.resize(760, 560);

    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(12);

    auto* intro = new QLabel(
        "Select Zoom meeting tabs to import from Chrome. If a meeting is missing, "
        "show its tab in Chrome and open this picker again.",
        &dialog);
    intro->setObjectName("settingsBody");
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* listHost = new QWidget(scroll);
    auto* listLayout = new QVBoxLayout(listHost);
    listLayout->setContentsMargins(0, 0, 8, 0);
    listLayout->setSpacing(8);

    QList<QCheckBox*> boxes;
    boxes.reserve(tabs.size());

    QStringList profileOrder;
    QHash<QString, QList<int>> tabsByProfile;
    for (int index = 0; index < tabs.size(); ++index)
    {
        const QString profileKey = tabs.at(index).toObject().value("profileKey").toString();
        if (!tabsByProfile.contains(profileKey))
            profileOrder.append(profileKey);
        tabsByProfile[profileKey].append(index);
    }

    for (const QString& profileKey : profileOrder)
    {
        const QJsonObject first =
            tabs.at(tabsByProfile.value(profileKey).first()).toObject();
        const QString profileName = first.value("profileName").toString().isEmpty()
            ? QString("Google Chrome")
            : first.value("profileName").toString();

        auto* heading = new QLabel(profileName, listHost);
        heading->setObjectName("profileHeading");
        listLayout->addWidget(heading);

        for (int index : tabsByProfile.value(profileKey))
        {
        const QJsonObject tab = tabs.at(index).toObject();
        auto* row = new QWidget(listHost);
        row->setObjectName("tabImportRow");
        auto* rowLayout = new QVBoxLayout(row);
        rowLayout->setContentsMargins(12, 10, 12, 10);
        rowLayout->setSpacing(2);

        const QString name = tab.value("tabName").toString().isEmpty()
            ? QString("Untitled tab")
            : tab.value("tabName").toString();

        auto* box = new QCheckBox(name, row);
        box->setObjectName("tabImportCheck");
        box->setProperty("tabIndex", index);
        auto* detail = new QLabel(tabDetailText(tab), row);
        detail->setObjectName("mutedText");
        detail->setWordWrap(true);
        detail->setContentsMargins(26, 0, 0, 0);

        rowLayout->addWidget(box);
        rowLayout->addWidget(detail);
        listLayout->addWidget(row);
        boxes.append(box);
        }
    }

    listLayout->addStretch();
    scroll->setWidget(listHost);
    layout->addWidget(scroll, 1);

    auto* buttons = new QHBoxLayout();
    auto* selectAll = new QPushButton("Select all", &dialog);
    auto* clear = new QPushButton("Clear", &dialog);
    auto* cancel = new QPushButton("Cancel", &dialog);
    auto* import = new QPushButton("Import", &dialog);
    import->setObjectName("primaryButton");
    import->setDefault(true);
    import->setEnabled(false);

    buttons->addWidget(selectAll);
    buttons->addWidget(clear);
    buttons->addStretch();
    buttons->addWidget(cancel);
    buttons->addWidget(import);
    layout->addLayout(buttons);

    const auto updateImportEnabled = [boxes, import]
    {
        const bool anyChecked = std::any_of(
            boxes.cbegin(), boxes.cend(),
            [](const QCheckBox* box) { return box->isChecked(); });
        import->setEnabled(anyChecked);
    };

    for (QCheckBox* box : boxes)
        QObject::connect(box, &QCheckBox::toggled, &dialog, updateImportEnabled);

    QObject::connect(selectAll, &QPushButton::clicked, &dialog, [boxes, updateImportEnabled]
    {
        for (QCheckBox* box : boxes)
            box->setChecked(true);
        updateImportEnabled();
    });
    QObject::connect(clear, &QPushButton::clicked, &dialog, [boxes, updateImportEnabled]
    {
        for (QCheckBox* box : boxes)
            box->setChecked(false);
        updateImportEnabled();
    });
    QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(import, &QPushButton::clicked, &dialog, &QDialog::accept);

    if (dialog.exec() != QDialog::Accepted)
        return {};

    QList<int> selected;
    for (const QCheckBox* box : boxes)
    {
        if (box->isChecked())
            selected.append(box->property("tabIndex").toInt());
    }
    return selected;
}
}

void MeetingControllerPane::requestMeetingTabImport()
{
    if (pickupInProgress_ || meetingBusy_)
        return;

    pickupInProgress_ = true;
    dashboardPickUpButton_->setEnabled(false);
    setStatusMessage("Reading Chrome tabs through UI Automation...");
    appendLog("Chrome tab list requested.");
    emit pickupRequested();
}

void MeetingControllerPane::onChromeTabsListed(const QJsonObject& result)
{
    pickupInProgress_ = false;
    dashboardPickUpButton_->setEnabled(true);

    if (!result.value("ok").toBool())
    {
        const QString error = result.value("error").toString();
        setStatusMessage("Could not list Chrome tabs");
        appendLog("Chrome tab list failed: " + error);
        QMessageBox::warning(this, "Could not list Chrome tabs", error);
        return;
    }

    const QJsonArray chromeTabs = result.value("tabs").toArray();
    QJsonArray tabs;
    for (const auto& tab : chromeTabs) {
        if (tab.toObject().value("zoomMeeting").toBool())
            tabs.append(tab);
    }
    appendLog(QString("Found %1 Zoom meeting tab(s) across %2 Chrome window(s).")
                  .arg(tabs.size())
                  .arg(result.value("windowCount").toInt()));
    if (tabs.isEmpty()) {
        setStatusMessage(tr("No Zoom meeting tabs found"));
        QMessageBox::information(this, tr("Import meeting tabs"),
            tr("No Zoom meeting tabs found. Show a Zoom meeting in Chrome and try again."));
        return;
    }

    const QList<int> selected = askTabsToImport(this, tabs);
    if (selected.isEmpty())
    {
        setStatusMessage("Tab import cancelled");
        appendLog("Tab import cancelled.");
        return;
    }

    int imported = 0;
    int skipped = 0;
    QJsonArray targets;

    for (int index : selected)
    {
        const QJsonObject tab = tabs.at(index).toObject();

        auto known = std::find_if(meetings_.begin(), meetings_.end(),
            [&](const ManagedMeeting& existing) { return existing.isSameTab(tab); });
        if (known != meetings_.end())
        {
            known->updateTabIdentity(tab);
            updateMeetingCard(*known);
            if (selected.size() == 1) {
                activateMeeting(known->key());
                return;
            }
            ++skipped;
            appendLog(QString("Skipped \"%1\": already managed.").arg(known->title));
            continue;
        }

        // An explicit pick can reconnect one stale card. Keep independently
        // open copies of the same meeting, including copies in one profile.
        ManagedMeeting* stale = nullptr;
        for (auto& existing : meetings_) {
            if (!existing.recognizesMeeting(tab)) continue;
            const bool stillOpen = std::any_of(chromeTabs.begin(), chromeTabs.end(),
                [&](const QJsonValue& item) { return existing.isSameTab(item.toObject()); });
            if (stillOpen) continue;
            if (stale) { stale = nullptr; break; }
            stale = &existing;
        }
        if (stale) {
            stale->updateTabIdentity(tab);
            targets.append(stale->automationTarget());
            ++imported;
            appendLog(tr("Reconnected the Chrome tab for %1.").arg(stale->displayTitle()));
            continue;
        }

        const auto meeting = ManagedMeeting::fromTab(tab);
        meetings_.append(meeting);
        ++imported;
        targets.append(meeting.automationTarget());
        appendLog(QString("Imported \"%1\" from %2.")
                      .arg(meeting.title,
                           meeting.profileName.isEmpty()
                               ? QString("Google Chrome")
                               : meeting.profileName));
    }

    if (imported == 0)
    {
        setStatusMessage(
            QString("Imported 0 tab(s) · %1 already managed").arg(skipped));
        return;
    }

    appendLog(QString("Checking the microphone and Chrome site sound for %1 imported meeting(s).")
                  .arg(imported));
    setMeetingBusy(true, "Checking Zoom microphones and Chrome site sound...");
    refreshMeetingCards();
    auto lastPicked = targets.last().toObject();
    lastPicked.insert("bringToFront", true);
    targets.replace(targets.size() - 1, lastPicked);
    emit prepareImportedMeetingsRequested(targets);
}

void MeetingControllerPane::onImportedMeetingsPrepared(const QJsonArray& results)
{
    QStringList failures;
    bool soundUnread = results.isEmpty();

    for (const QJsonValue& value : results)
    {
        const QJsonObject result = value.toObject();
        ManagedMeeting* meeting = findMeeting(result.value("requestKey").toString());
        if (!meeting)
            continue;

        meeting->applyObservation(result);
        const auto siteSound = result.value("siteSound").toObject();
        meeting->applySiteSound(siteSound);
        if (meeting->sound == Sound::Unknown) {
            soundUnread = true;
            appendLog(tr("%1 · Site sound unknown. %2").arg(meeting->title, siteSound.value("error").toString()));
        } else {
            appendLog(tr("%1 · Site sound %2").arg(meeting->title, siteSound.value("soundState").toString()));
        }

        if (!result.value("ok").toBool())
        {
            const QString error = result.value("error").toString();
            failures.append(QString("%1: %2")
                                .arg(meeting->title, error));
            appendLog(QString("Could not prepare \"%1\": %2")
                          .arg(meeting->title, error));
        }
        else
        {
            appendLog(QString("\"%1\" microphone is %2.")
                          .arg(meeting->title, result.value("state").toString()));
        }
    }

    refreshMeetingCards();
    setMeetingBusy(false, failures.isEmpty() && !soundUnread
        ? tr("Imported meetings and checked microphones and site sound")
        : tr("Imported meetings with some audio states unknown"));

    if (!failures.isEmpty())
    {
        QMessageBox::warning(
        this,
            "Some meetings could not be read",
            failures.join("\n\n"));
    }
}

QFrame* MeetingControllerPane::createMeetingCard(const ManagedMeeting& meeting)
{
    const QString key = meeting.key();
    const bool isActive = meeting.hasKnownMicrophone();

    auto* card = makePanel(
        meetingsLayout_->parentWidget(), isActive ? "meetingCardActive" : "meetingCard");
    if (key == activeMeetingKey_)
        card->setEnabled(false);
    card->setProperty("unmuted", meeting.microphone == ManagedMeeting::Microphone::Unmuted);
    auto* layout = new QVBoxLayout(card);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    layout->setContentsMargins(12, 14, 12, 14);
    layout->setSpacing(10);

    auto* headerRow = new QHBoxLayout();
    headerRow->setSpacing(11);

    auto* iconTile = new QLabel("▣", card);
    iconTile->setObjectName("meetingIcon");
    iconTile->setAlignment(Qt::AlignCenter);
    iconTile->setFixedSize(38, 38);

    auto* title = new QLabel(meeting.displayTitle(), card);
    title->setObjectName("meetingTitle");
    title->setTextFormat(Qt::PlainText);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    title->setToolTip(meeting.displayTitle());
    headerRow->addWidget(iconTile, 0, Qt::AlignVCenter);
    headerRow->addWidget(title, 1, Qt::AlignVCenter);
    iconTile->setAttribute(Qt::WA_TransparentForMouseEvents);

    auto* pin = new QCheckBox(tr("On top"), card);
    pin->setObjectName("pinMeetingWindow");
    pin->setAccessibleName(tr("Always on top for %1").arg(meeting.displayTitle()));
    pin->setToolTip(tr("Select this tab and keep its Chrome window above other apps."));
    const auto handle = meeting.handle();
    const auto hwnd = reinterpret_cast<HWND>(handle);
    pin->setEnabled(windowsTop_ != nullptr);
    if (windowsTop_) {
        pin->setChecked(windowsTop_->isPinned(hwnd));
        connect(windowsTop_, &WindowsTop::pinChanged, pin, [pin, handle](quintptr changed, bool checked) {
            if (changed == handle) pin->setChecked(checked);
        });
        connect(pin, &QCheckBox::clicked, this, [this, pin, key, hwnd](bool checked) {
            pin->setChecked(windowsTop_->isPinned(hwnd));
            if (!ensureMeetingIdle()) return;
            if (checked) {
                pendingPinKey_ = key;
                activateMeeting(key);
            } else {
                const QString error = windowsTop_->setPinned(hwnd, false);
                if (!error.isEmpty()) QMessageBox::warning(this, tr("Always on Top"), error);
            }
        });
    }
    headerRow->addWidget(pin, 0, Qt::AlignVCenter);

    auto* closeButton = new QPushButton(QStringLiteral("×"), card);
    closeButton->setObjectName("cardCloseButton");
    closeButton->setFixedSize(28, 28);
    closeButton->setToolTip(tr("Close this meeting’s Chrome tab and remove its card"));
    closeButton->setAccessibleName(tr("Close meeting tab"));
    connect(closeButton, &QPushButton::clicked, this, [this, key] {
        const auto* target = findMeeting(key);
        if (!target || !ensureMeetingIdle()) return;
        setMeetingBusy(true, tr("Closing tab · %1").arg(target->displayTitle()), key);
        emit closeTabRequested(target->automationTarget());
    });
    headerRow->addWidget(closeButton, 0, Qt::AlignVCenter);

    layout->addLayout(headerRow);

    auto* actionRow = new QHBoxLayout();
    actionRow->setSpacing(8);

    const auto addMicrophoneButton = [this, card, actionRow, key](const QString& label, bool mute)
    {
        auto* button = new QPushButton(label, card);
        button->setObjectName(mute ? "dangerButton" : "secondaryButton");
        button->setMinimumWidth(0);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        connect(button, &QPushButton::clicked,
                this, [this, key, mute] { setMicrophone(key, mute); });
        actionRow->addWidget(button, 3);
    };

    if (meeting.microphone == ManagedMeeting::Microphone::Muted)
        addMicrophoneButton("◉  Unmute", false);
    else if (meeting.microphone == ManagedMeeting::Microphone::Unmuted)
        addMicrophoneButton("◉  Mute", true);
    else if (meeting.microphone != ManagedMeeting::Microphone::AudioNotConnected)
    {
        addMicrophoneButton("◉  Mute", true);
        addMicrophoneButton("◉  Unmute", false);
    }

    auto* soundButton = new QPushButton(card);
    soundButton->setObjectName("soundButton");
    soundButton->setMinimumWidth(0);
    soundButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    const bool unread = meeting.sound == Sound::Unknown;
    const bool turnOn = meeting.sound == Sound::Off;
    const auto action = unread ? Operation::ReadSound : turnOn ? Operation::SoundOn : Operation::SoundOff;
    soundButton->setText(unread ? tr("Read Sound") : turnOn ? tr("Sound On") : tr("Sound Off"));
    soundButton->setIcon(style()->standardIcon(unread ? QStyle::SP_BrowserReload
        : turnOn ? QStyle::SP_MediaVolume : QStyle::SP_MediaVolumeMuted));
    const QString command = turnOn ? tr("Unmute site") : tr("Mute site");
    const QString site = meeting.host.isEmpty() ? tr("this site") : meeting.host;
    soundButton->setToolTip(unread ? tr("Check the site sound setting in Chrome's tab menu.")
        : tr("%1 affects all tabs for %2 in this Chrome profile. Zoom's microphone is independent.").arg(command, site));
    connect(soundButton, &QPushButton::clicked, this, [this, key, action] { runMeetingAction(action, key); });

    actionRow->addWidget(soundButton, 2);
    layout->addLayout(actionRow);

    card->setProperty("meetingKey", key);
    card->setCursor(Qt::PointingHandCursor);
    card->setToolTip("Double-click to bring this Chrome tab forward. Drag to change the order.");
    card->setAttribute(Qt::WA_Hover, true);
    card->installEventFilter(this);
    for (QWidget* child : card->findChildren<QWidget*>())
    {
        child->setAttribute(Qt::WA_Hover, true);
        child->installEventFilter(this);
    }

    return card;
}

void MeetingControllerPane::refreshMeetingCards()
{
    clearDrag();

    for (QFrame* card : std::as_const(meetingCards_))
    {
        meetingsLayout_->removeWidget(card);
        card->deleteLater();
    }
    meetingCards_.clear();

    meetingEmptyCard_->setVisible(meetings_.isEmpty());

    while (cardOrder_.size() < meetings_.size())
        cardOrder_.append(static_cast<int>(cardOrder_.size()));
    for (int row : std::as_const(cardOrder_))
    {
        QFrame* card = createMeetingCard(meetings_.at(row));
        meetingCards_.append(card);
    }
    audioSummary_->setMeetings(meetings_);
    layoutMeetingCards();
    updateMeetingCounts();
    refreshHeaderActions();
}

void MeetingControllerPane::refreshHeaderActions()
{
    const bool canUseMeetings = !meetings_.isEmpty() && !meetingBusy_;
    dashboardMuteAllButton_->setEnabled(canUseMeetings);
    dashboardSoundOffButton_->setEnabled(canUseMeetings);
    const QString needMeetings = QStringLiteral("Pick up a meeting tab first.");
    dashboardMuteAllButton_->setToolTip(dashboardMuteAllButton_->accessibleName() + '\n' +
        (meetings_.isEmpty() ? needMeetings
            : tr("Switches to each meeting tab and verifies that its microphone is muted.")));
    dashboardSoundOffButton_->setToolTip(dashboardSoundOffButton_->accessibleName() + '\n' +
        (meetings_.isEmpty() ? needMeetings
            : tr("Mute each meeting site in Chrome. Other tabs for the same site and profile are also affected.")));
    connectionStatus_->setToolTip(QString("Connection status · %1\n%2")
                                      .arg(uiaValue_->text(), uiaDetail_->text()));
    connectionStatus_->setProperty(
        "connection",
        uiaValue_->text() == "Ready" ? "ready"
        : uiaValue_->text() == "Unavailable" ? "unavailable" : "idle");
    connectionStatus_->style()->unpolish(connectionStatus_);
    connectionStatus_->style()->polish(connectionStatus_);
}

void MeetingControllerPane::updateMeetingCounts()
{
    const auto active = std::count_if(meetings_.cbegin(), meetings_.cend(),
        [](const ManagedMeeting& meeting) { return meeting.hasKnownMicrophone(); });
    meetingCountValue_->setText(QString("%1/%2").arg(active).arg(meetings_.size()));
    meetingCountDetail_->setText(meetings_.isEmpty() ? "No meetings picked up yet" : "Active / total");
    meetingCountLabel_->setText(QString::number(meetings_.size()));
    refreshCollapseTitle();
    const bool anyUnmuted = std::any_of(meetings_.cbegin(), meetings_.cend(), [](const ManagedMeeting& meeting) {
        return meeting.microphone == ManagedMeeting::Microphone::Unmuted;
    });
    if (anyUnmuted_ != anyUnmuted) {
        anyUnmuted_ = anyUnmuted;
        emit unmutedMeetingsChanged(anyUnmuted);
    }
}

void MeetingControllerPane::refreshCollapseTitle()
{
    if (collapseButton_ && meetingCountValue_)
        collapseButton_->setText(QString("%1  Meetings (%2)")
                                      .arg(QStringLiteral("\u25C0"), meetingCountValue_->text()));
}

void MeetingControllerPane::updateMeetingCard(const ManagedMeeting& meeting)
{
    for (int row = 0; row < meetingCards_.size(); ++row)
    {
        QFrame*& card = meetingCards_[row];
        if (card->property("meetingKey").toString() != meeting.key())
            continue;
        QFrame* replacement = createMeetingCard(meeting);
        delete meetingsLayout_->replaceWidget(card, replacement);
        card->hide();
        card->deleteLater();
        card = replacement;
        replacement->show();
        audioSummary_->updateMeeting(cardOrder_.at(row), meeting);
        break;
    }
    fitMeetingCards();
    updateMeetingCounts();
}

ManagedMeeting* MeetingControllerPane::findMeeting(const QString& key)
{
    if (key.isEmpty())
        return nullptr;

    for (ManagedMeeting& meeting : meetings_)
    {
        if (meeting.key() == key)
            return &meeting;
    }

    return nullptr;
}

void MeetingControllerPane::layoutMeetingCards()
{
    const int count = meetingCards_.size();
    meetingCardColumns_ = 1;
    for (QFrame* card : std::as_const(meetingCards_))
        meetingsLayout_->removeWidget(card);
    meetingsLayout_->removeWidget(meetingEmptyCard_);
    for (int column = 0; column < meetingsLayout_->columnCount(); ++column)
        meetingsLayout_->setColumnStretch(column, 0);
    for (int row = 0; row < meetingsLayout_->rowCount(); ++row)
        meetingsLayout_->setRowStretch(row, 0);

    auto* content = meetingsLayout_->parentWidget();
    content->setMinimumWidth(0);
    content->setMaximumWidth(QWIDGETSIZE_MAX);
    if (count == 0)
    {
        meetingEmptyCard_->setMinimumWidth(0);
        meetingEmptyCard_->setMaximumWidth(QWIDGETSIZE_MAX);
        meetingEmptyCard_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        meetingsLayout_->setColumnStretch(0, 1);
        meetingsLayout_->addWidget(meetingEmptyCard_, 0, 0);
        meetingsLayout_->setRowStretch(1, 1);
    }
    else
    {
        for (int index = 0; index < count; ++index)
        {
            QFrame* card = meetingCards_.at(index);
            card->setMinimumWidth(0);
            card->setMaximumWidth(QWIDGETSIZE_MAX);
            card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
            meetingsLayout_->addWidget(card, index, 0);
        }
        meetingsLayout_->setColumnStretch(0, 1);
        meetingsLayout_->setRowStretch(count, 1);
    }
    syncMeetingsStrip();
    fitMeetingCards();
}

void MeetingControllerPane::fitMeetingCards()
{
    if (!meetingsArea_ || !meetingsLayout_)
        return;
    const int available = meetingsArea_->viewport()->width();
    if (available <= 0)
        return;
    const auto fit = [available](QWidget* widget) {
        if (!widget)
            return;
        widget->setFixedWidth(available);
    };
    if (meetingCards_.isEmpty())
        fit(meetingEmptyCard_);
    else {
        for (QFrame* card : std::as_const(meetingCards_))
            fit(card);
    }
}

void MeetingControllerPane::syncMeetingsStrip()
{
    if (!meetingsArea_)
        return;
    meetingsArea_->setMinimumHeight(0);
    meetingsArea_->setMaximumHeight(QWIDGETSIZE_MAX);
}

QFrame* MeetingControllerPane::meetingCardFor(QWidget* widget) const
{
    while (widget)
    {
        if (auto* card = qobject_cast<QFrame*>(widget); card && meetingCards_.contains(card))
            return card;
        widget = widget->parentWidget();
    }
    return nullptr;
}

QFrame* MeetingControllerPane::meetingCardAt(const QPoint& globalPos) const
{
    return meetingCardFor(QApplication::widgetAt(globalPos));
}

void MeetingControllerPane::setCardFlag(QFrame* card, const char* name, bool on)
{
    if (!card || card->property(name).toBool() == on)
        return;

    card->setProperty(name, on);
    card->style()->unpolish(card);
    card->style()->polish(card);
    card->update();
}

void MeetingControllerPane::setDropHover(QFrame* card)
{
    if (dropHoverCard_ == card)
        return;

    setCardFlag(dropHoverCard_, "dropHover", false);
    dropHoverCard_ = card;
    setCardFlag(dropHoverCard_, "dropHover", true);
}

void MeetingControllerPane::clearDrag()
{
    if (QWidget* grabbed = QWidget::mouseGrabber())
    {
        if (meetingCardFor(grabbed))
            grabbed->releaseMouse();
    }
    if (dragCursorSet_)
    {
        QApplication::restoreOverrideCursor();
        dragCursorSet_ = false;
    }
    dragSourceKey_.clear();
    dragMoved_ = false;
    setDropHover(nullptr);
}

bool MeetingControllerPane::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::Resize && meetingsArea_ && watched == meetingsArea_->viewport())
        fitMeetingCards();
    const bool entered = event->type() == QEvent::Enter || event->type() == QEvent::HoverEnter;
    const bool left = event->type() == QEvent::Leave || event->type() == QEvent::HoverLeave;
    auto* mouse = dynamic_cast<QMouseEvent*>(event);
    if (!entered && !left && !mouse)
        return QWidget::eventFilter(watched, event);

    auto* widget = qobject_cast<QWidget*>(watched);
    QFrame* card = widget ? meetingCardFor(widget) : nullptr;
    if (!card)
        return QWidget::eventFilter(watched, event);

    if (entered)
    {
        setCardFlag(card, "hovered", true);
        return QWidget::eventFilter(watched, event);
    }
    if (left)
    {
        setCardFlag(card, "hovered", card->rect().contains(card->mapFromGlobal(QCursor::pos())));
        return QWidget::eventFilter(watched, event);
    }

    if (!mouse || qobject_cast<QAbstractButton*>(widget))
        return QWidget::eventFilter(watched, event);

    const QString key = card->property("meetingKey").toString();
    if (event->type() == QEvent::MouseButtonDblClick && mouse->button() == Qt::LeftButton)
    {
        if (!dragMoved_)
            activateMeeting(key);
        return true;
    }

    if (meetingBusy_)
        return QWidget::eventFilter(watched, event);

    if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton)
    {
        dragSourceKey_ = key;
        dragPressGlobal_ = mouse->globalPosition().toPoint();
        dragMoved_ = false;
        return QWidget::eventFilter(watched, event);
    }

    if (event->type() == QEvent::MouseMove
        && !dragSourceKey_.isEmpty()
        && (mouse->buttons() & Qt::LeftButton))
    {
        if ((mouse->globalPosition().toPoint() - dragPressGlobal_).manhattanLength()
            >= QApplication::startDragDistance())
        {
            if (!dragMoved_)
            {
                dragMoved_ = true;
                card->grabMouse();
                QApplication::setOverrideCursor(Qt::ClosedHandCursor);
                dragCursorSet_ = true;
            }
            setDropHover(meetingCardAt(mouse->globalPosition().toPoint()));
        }
        if (dragMoved_)
            return true;
    }

    if (event->type() == QEvent::MouseButtonRelease
        && mouse->button() == Qt::LeftButton
        && dragSourceKey_ == key)
    {
        const bool moved = dragMoved_;
        const QString from = dragSourceKey_;
        QFrame* target = meetingCardAt(mouse->globalPosition().toPoint());
        const QString to = target ? target->property("meetingKey").toString() : QString();
        clearDrag();
        if (moved)
        {
            QTimer::singleShot(0, this, [this, from, to] { moveMeeting(from, to); });
            return true;
        }
    }

    return QWidget::eventFilter(watched, event);
}

bool MeetingControllerPane::ensureMeetingIdle()
{
    if (!meetingBusy_ && !pickupInProgress_)
        return true;
    if (!activeMeetingKey_.isEmpty())
        QToolTip::showText(QCursor::pos(), tr("%1\nTry again when this finishes.").arg(statusMessage_), this);
    return false;
}

void MeetingControllerPane::setMeetingBusy(bool busy, const QString& statusMessage, const QString& key)
{
    const QString cardKey = busy ? key : activeMeetingKey_;
    meetingBusy_ = busy;
    activeMeetingKey_ = busy ? key : QString();

    if (cardKey.isEmpty()) {
        meetingsArea_->widget()->setEnabled(!busy);
    } else {
        for (auto* card : std::as_const(meetingCards_)) {
            if (card->property("meetingKey").toString() == cardKey) {
                card->setEnabled(!busy);
                break;
            }
        }
    }

    if (!statusMessage.isEmpty())
        setStatusMessage(statusMessage);

    dashboardPickUpButton_->setEnabled(!busy);
    refreshHeaderActions();
}

void MeetingControllerPane::moveMeeting(const QString& fromKey, const QString& toKey)
{
    if (fromKey.isEmpty() || toKey.isEmpty() || fromKey == toKey)
        return;

    int from = -1;
    int to = -1;
    for (int index = 0; index < cardOrder_.size(); ++index)
    {
        const QString key = meetings_.at(cardOrder_.at(index)).key();
        if (key == fromKey)
            from = index;
        if (key == toKey)
            to = index;
    }
    if (from < 0 || to < 0 || from == to)
        return;

    clearDrag();
    cardOrder_.move(from, to);
    meetingCards_.move(from, to);
    layoutMeetingCards();
    appendLog(QString("Moved \"%1\" in the card list.").arg(meetings_.at(cardOrder_.at(to)).title));
}

void MeetingControllerPane::onMeetingTabClosed(const QJsonObject& result)
{
    const QString key = result.value("requestKey").toString();
    if (!meetingBusy_ || activeMeetingKey_ != key) return;
    if (result.value("ok").toBool()) {
        setMeetingBusy(false, tr("Meeting tab closed"));
        removeMeeting(key);
        return;
    }
    const QString error = result.value("error").toString();
    appendLog(error);
    setMeetingBusy(false, error);
    QMessageBox message(QMessageBox::Warning, tr("Could not confirm tab closure"), error,
                        QMessageBox::Cancel, this);
    auto* remove = message.addButton(tr("Remove card only"), QMessageBox::ActionRole);
    message.setDefaultButton(QMessageBox::Cancel);
    message.exec();
    if (message.clickedButton() == remove) removeMeeting(key);
}

void MeetingControllerPane::removeMeeting(const QString& key)
{
    for (int index = 0; index < meetings_.size(); ++index)
    {
        if (meetings_.at(index).key() != key)
            continue;

        const QString label = meetings_.at(index).meetingId.isEmpty()
            ? meetings_.at(index).title
            : QString("meeting %1").arg(meetings_.at(index).meetingId);
        appendLog(QString("Removed %1 from managed meetings.").arg(label));

        meetings_.removeAt(index);
        cardOrder_.removeOne(index);
        for (int& row : cardOrder_) {
            if (row > index)
                --row;
        }
        refreshMeetingCards();
        return;
    }
}

void MeetingControllerPane::activateMeeting(const QString& key)
{
    const ManagedMeeting* meeting = findMeeting(key);
    if (!meeting || !ensureMeetingIdle())
        return;

    appendLog(QString("Switching Chrome to \"%1\".").arg(meeting->title));
    setMeetingBusy(true, tr("Switching to %1").arg(meeting->displayTitle()), key);
    emit activationRequested(meeting->automationTarget());
}

void MeetingControllerPane::readMicrophone(const QString& key)
{
    const ManagedMeeting* meeting = findMeeting(key);
    if (!meeting || !ensureMeetingIdle())
        return;

    appendLog(QString("Reading the microphone control of \"%1\".").arg(meeting->title));
    setMeetingBusy(true, tr("Checking microphone · %1").arg(meeting->displayTitle()), key);
    emit microphoneReadRequested(meeting->automationTarget());
}

void MeetingControllerPane::setMicrophone(const QString& key, bool muted)
{
    const ManagedMeeting* meeting = findMeeting(key);
    if (!meeting || !ensureMeetingIdle())
        return;

    appendLog(QString("%1 \"%2\".")
                  .arg(muted ? "Muting" : "Unmuting", meeting->title));
    setMeetingBusy(true, (muted ? tr("Muting · %1") : tr("Unmuting · %1")).arg(meeting->displayTitle()), key);
    auto target = meeting->automationTarget();
    target.insert("bringToFront", true);
    emit microphoneSetRequested(target, muted);
}

void MeetingControllerPane::onMeetingActivated(const QJsonObject& result)
{
    const QString key = result.value("requestKey").toString();
    const bool pin = !pendingPinKey_.isEmpty() && pendingPinKey_ == key;
    if (pin) pendingPinKey_.clear();
    auto* meeting = findMeeting(key);
    if (meeting && result.contains("tabRuntimeId")) {
        meeting->updateTabIdentity(result);
        updateMeetingCard(*meeting);
    }

    if (!result.value("ok").toBool())
    {
        const QString error = result.value("error").toString();
        appendLog("Could not switch to the meeting tab: " + error);
        setMeetingBusy(false, "Could not switch to the meeting tab");
        QMessageBox::warning(this, "Could not switch to the meeting tab", error);
        return;
    }

    if (meeting)
    {
        appendLog(QString("Switched Chrome to \"%1\".").arg(meeting->title));
        if (pin) {
            const auto hwnd = reinterpret_cast<HWND>(meeting->handle());
            DWORD pid = 0;
            ::GetWindowThreadProcessId(hwnd, &pid);
            const QString error = pid && pid == meeting->processId
                ? windowsTop_->setPinned(hwnd, true) : tr("The meeting window is no longer available.");
            setMeetingBusy(false, error.isEmpty() ? tr("Meeting window pinned on top.") : error);
            if (!error.isEmpty()) QMessageBox::warning(this, tr("Always on Top"), error);
            return;
        }
    }

    setMeetingBusy(false, "Switched Chrome to the meeting tab");
}

void MeetingControllerPane::applyMicrophoneResult(const QJsonObject& result, const QString& action)
{
    const QString key = result.value("requestKey").toString();
    ManagedMeeting* meeting = findMeeting(key);
    if (meeting) {
        meeting->applyObservation(result);
        updateMeetingCard(*meeting);
    }

    if (!result.value("ok").toBool())
    {
        const QString error = result.value("error").toString();
        appendLog(action + " failed: " + error);

        setMeetingBusy(false, action + " failed");
        QMessageBox::warning(this, action + " failed", error);
        return;
    }

    const QString state = result.value("state").toString();

    const QString title = meeting ? meeting->title : QString("meeting");
    const QString verb = result.value("changed").toBool()
        ? QString("is now")
        : QString("was already");

    appendLog(result.contains("changed")
        ? QString("\"%1\" %2 %3 (control reads \"%4\").")
              .arg(title, verb, state, result.value("controlName").toString())
        : QString("\"%1\" microphone reads %2 (control reads \"%3\").")
              .arg(title, state, result.value("controlName").toString()));

    setMeetingBusy(false, QString("%1 · %2").arg(title, state));
}

void MeetingControllerPane::onMicrophoneRead(const QJsonObject& result)
{
    applyMicrophoneResult(result, "Reading the microphone");
}

void MeetingControllerPane::onMicrophoneSet(const QJsonObject& result)
{
    applyMicrophoneResult(
        result, result.value("requestedMuted").toBool() ? "Muting" : "Unmuting");
}

void MeetingControllerPane::requestMuteAll()
{
    runMeetingAction(Operation::Mute);
}

void MeetingControllerPane::runMeetingAction(Operation operation, std::optional<QString> key)
{
    if (meetings_.isEmpty() || !ensureMeetingIdle())
        return;

    QJsonArray targets;
    QString message;
    if (!key) {
        for (int row : std::as_const(cardOrder_))
            targets.append(meetings_.at(row).automationTarget());
        message = operation == Operation::Mute ? tr("Mute All") : tr("Sound Off All");
    } else {
        const auto* meeting = findMeeting(*key);
        if (!meeting) return;
        auto target = meeting->automationTarget();
        target.insert("bringToFront", true);
        targets.append(target);
        const auto action = operation == Operation::ReadSound ? tr("Checking site sound")
            : operation == Operation::SoundOn ? tr("Unmute site") : tr("Mute site");
        message = action + " · " + meeting->displayTitle();
    }
    batchChanged_ = 0;
    batchAlready_ = 0;
    batchFailures_.clear();
    appendLog(message);
    setMeetingBusy(true, message, key.value_or(QString()));
    batch_->start(operation, targets);
}

void MeetingControllerPane::onBatchMeetingFinished(const QJsonObject& result)
{
    const QString key = result.value("requestKey").toString();
    ManagedMeeting* meeting = findMeeting(key);
    const QString title = meeting ? meeting->title : QStringLiteral("Meeting");
    const auto operation = batch_->operation();
    const bool microphone = operation == Operation::Mute;
    const bool readOnly = operation == Operation::ReadSound;
    const QString state = result.value(microphone ? "state" : "soundState").toString();
    const QString wanted = microphone ? "muted" : operation == Operation::SoundOn ? "on" : "off";
    const bool verified = result.value("ok").toBool() && result.value("verified").toBool() &&
        (readOnly ? (state == "on" || state == "off") : state == wanted);

    if (meeting)
    {
        QJsonObject observation = result;
        observation.insert("ok", verified);
        if (microphone)
            meeting->applyObservation(observation);
        else
            meeting->applySiteSound(observation);
        updateMeetingCard(*meeting);
    }
    if (verified)
    {
        const bool changed = result.value("changed").toBool();
        if (changed)
            ++batchChanged_;
        else if (!readOnly)
            ++batchAlready_;
        const auto description = microphone ? tr("microphone muted") : tr("site sound %1").arg(state);
        appendLog(title + " · " + description);
    }
    else
    {
        const QString failure = title + " · " + result.value("error").toString("The state could not be verified.");
        batchFailures_.append(failure);
        appendLog(failure);
    }
}

void MeetingControllerPane::onBatchFinished(int skipped)
{
    batchRow_->hide();
    batchProgress_->hide();
    cancelRemaining_->hide();
    QString summary;
    const bool singleMeeting = !activeMeetingKey_.isEmpty();
    if (const auto* meeting = findMeeting(activeMeetingKey_)) {
        const auto state = meeting->sound == Sound::On ? tr("on") : meeting->sound == Sound::Off ? tr("off") : tr("unknown");
        summary = tr("%1 · Site sound %2").arg(meeting->displayTitle(), state);
    } else {
        summary = (batch_->operation() == Operation::Mute ? tr("Mute All · %1 muted, %2 already muted")
            : tr("Sound Off All · %1 off, %2 already off")).arg(batchChanged_).arg(batchAlready_);
        summary += QString(", %1 failed").arg(batchFailures_.size());
    }
    if (skipped > 0)
        summary += QString(", %1 skipped").arg(skipped);
    appendLog(summary);
    setMeetingBusy(false, summary);
    if (!batchFailures_.isEmpty())
        QMessageBox::warning(this, singleMeeting ? tr("Could not verify this meeting's sound")
            : tr("Some meetings could not be verified"), batchFailures_.join("\n\n"));
}

void MeetingControllerPane::setStatusMessage(const QString& message)
{
    statusMessage_ = message;
    emit statusMessageChanged(message);
    appendLog(message);
}

void MeetingControllerPane::appendLog(const QString& message)
{
    if (!liveDiagnostics_ || message.isEmpty() || message == lastLog_)
        return;

    lastLog_ = message;
    const QString timestamp =
        QDateTime::currentDateTime().toString("HH:mm:ss.zzz");
    liveDiagnostics_->appendPlainText(QString("[%1] %2").arg(timestamp, message));
}
