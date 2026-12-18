#include "ui/MeetingHandlerWindow.h"
#include "ui/AppLauncher.h"
#include "ui/MeetingControllerPane.h"
#include "ui/AudioLevelControl.h"
#include "ui/CaptionPane.h"
#include "ui/AppTheme.h"
#include "ui/CaptionView.h"
#include "ui/PingStatusPanel.h"
#include "ui/SettingsDialog.h"
#include "ui/WindowPickOutline.h"
#include "captions/CaptureEngine.h"
#include "resource.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSignalSpy>
#include <QSlider>
#include <QSplitter>
#include <QTemporaryDir>
#include <QTest>
#include <QTime>
#include <QTimer>
#include <QTabWidget>
#include <QToolButton>
#include <QWheelEvent>
#include <dwmapi.h>

namespace {
QRect boundsIn(QWidget* widget, QWidget* parent) {
    return {widget->mapTo(parent, QPoint()), widget->size()};
}

QRect nativeBounds(HWND window) {
    RECT r{};
    if (!::GetWindowRect(window, &r)) return {};
    return {r.left, r.top, r.right - r.left, r.bottom - r.top};
}

void verifyControlsFit(QWidget* bar, std::initializer_list<const char*> names) {
    QList<QRect> seen;
    for (const auto* name : names) {
        auto* control = bar->findChild<QWidget*>(name);
        QVERIFY2(control && control->isVisible(), name);
        const QRect rect = boundsIn(control, bar);
        QVERIFY2(!rect.isEmpty() && bar->rect().contains(rect), name);
        for (const auto& other : seen) QVERIFY2(!rect.intersects(other), name);
        seen.append(rect);
    }
}

void showWithPingFixture(MeetingHandlerWindow& window, const QString& fixture = "--ping-healthy-fixture") {
    auto* panel = window.findChild<PingStatusPanel*>();
    auto* ping = panel ? panel->findChild<QProcess*>() : nullptr;
    QVERIFY(ping && ping->state() == QProcess::NotRunning);
    // Exercise startup without depending on DNS, ICMP permissions or an external host.
    ping->setProgram(QCoreApplication::applicationFilePath());
    ping->setArguments({fixture});
    window.show();
}

void verifyMeetingsDivider(QSplitter* columns) {
    auto* divider = columns->handle(2);
    auto* expand = divider->findChild<QToolButton*>("expandMeetingsButton");
    QVERIFY(expand && expand->isVisible() && expand->text().isEmpty());
    QCOMPARE(expand->accessibleName(), "Expand meetings");
    QVERIFY(columns->widget(1)->isHidden() && !columns->handle(1)->isVisible());
    const int left = columns->widget(0)->geometry().right() + 1;
    QCOMPARE(divider->geometry(), QRect(left, 0, columns->handleWidth(), columns->height()));
    QCOMPARE(columns->widget(2)->x(), left + divider->width());
    QCOMPARE(divider->width(), 9);
    QCOMPARE(expand->size(), QSize(9, 72));
    const auto grip = boundsIn(expand, divider);
    QVERIFY(qAbs(grip.center().y() - divider->rect().center().y()) <= 1);
    QCOMPARE(columns->childAt(expand->mapTo(columns, expand->rect().center())), expand);
    QCOMPARE(columns->childAt(divider->mapTo(columns, QPoint(divider->width() / 2, 4))), divider);

    const QImage rendered = expand->grab().toImage();
    const int centerX = rendered.width() / 2;
    const int inset = qMax(1, qRound(3 * rendered.devicePixelRatio()));
    const auto background = rendered.pixel(centerX, inset);
    int dots = 0, first = -1, last = -1;
    bool inDot = false;
    for (int y = inset; y < rendered.height() - inset; ++y) {
        const bool ink = rendered.pixel(centerX, y) != background;
        if (ink && !inDot) ++dots;
        if (ink) {
            if (first == -1) first = y;
            last = y;
        }
        inDot = ink;
    }
    QCOMPARE(dots, 5);
    QVERIFY(last - first >= 36 * rendered.devicePixelRatio());
    QVERIFY(qAbs(first + last - (rendered.height() - 1)) <= 2 * rendered.devicePixelRatio());
}

void verifyColumnsFit(QWidget* workspace) {
    auto* columns = workspace->findChild<QSplitter*>("workspaceColumns");
    auto* sidebar = workspace->findChild<QWidget*>("captionSidebar");
    auto* captions = workspace->findChild<CaptionPane*>();
    auto* controller = workspace->findChild<MeetingControllerPane*>();
    QVERIFY(columns && sidebar && captions && controller);
    QVERIFY(!workspace->findChild<QWidget*>("windowDragStrip"));
    auto* launcher = workspace->findChild<QWidget*>("appLauncher");
    auto* add = workspace->findChild<QToolButton*>("pinApplication");
    QVERIFY(launcher && launcher->isVisible() && add && add->isVisible());
    QCOMPARE(launcher->geometry(), QRect(0, 0, AppLauncher::railWidth, workspace->height()));
    QCOMPARE(columns->x(), launcher->geometry().right() + 1);
    QCOMPARE(add->cursor().shape(), Qt::PointingHandCursor);
    QCOMPARE(boundsIn(columns, workspace).top(), 0);
    auto* picker = sidebar->findChild<QToolButton*>("pickCaptionTarget");
    auto* more = sidebar->findChild<QToolButton*>("showPingStatus");
    auto* ping = sidebar->findChild<PingStatusPanel*>();
    auto* targetList = sidebar->findChild<QWidget*>("targetScroll");
    auto* meetingHeader = controller->findChild<QWidget*>("collapseBar");
    auto* formatting = captions->findChild<QWidget*>("captionFormattingBar");
    QVERIFY(picker && more && ping && targetList && meetingHeader && formatting);
    QVERIFY(!sidebar->findChild<QLabel*>("captionTargetHeading"));
    QVERIFY(picker->isVisible());
    const auto pickerRect = boundsIn(picker, workspace);
    const auto headerRect = boundsIn(formatting, workspace);
    QCOMPARE(headerRect.top(), 0);
    QCOMPARE(pickerRect.center().y(), headerRect.center().y());
    QVERIFY(qAbs(pickerRect.center().x() - boundsIn(sidebar, workspace).center().x()) <= 1);
    QCOMPARE(boundsIn(targetList, workspace).top(), headerRect.bottom() + 1);
    QVERIFY(more->isVisible());
    QCOMPARE(targetList->geometry().bottom() + 1, more->y());
    QCOMPARE(more->height(), 6);
    QCOMPARE(more->width(), sidebar->width());
    QVERIFY(more->isChecked() && ping->isVisible());
    QCOMPARE(more->geometry().bottom() + 1, ping->y());
    QCOMPARE(ping->geometry().bottom(), sidebar->rect().bottom());
    QCOMPARE(columns->count(), 3);
    QCOMPARE(columns->orientation(), Qt::Horizontal);
    QCOMPARE(columns->widget(0), sidebar);
    QCOMPARE(columns->widget(1), controller);
    QCOMPARE(columns->widget(2), captions);
    QCOMPARE(sidebar->x(), 0);
    if (controller->meetingsCollapsed()) {
        verifyMeetingsDivider(columns);
    } else {
        QCOMPARE(columns->handleWidth(), 6);
        QVERIFY(controller->isVisible() && meetingHeader->isVisible());
        QCOMPARE(sidebar->geometry().right() + 1 + columns->handleWidth(), controller->x());
        QCOMPARE(controller->geometry().right() + 1 + columns->handleWidth(), captions->x());
        QCOMPARE(controller->height(), columns->height());
        QCOMPARE(meetingHeader->height(), formatting->height());
        QCOMPARE(boundsIn(meetingHeader, workspace).top(), headerRect.top());
    }
    QCOMPARE(boundsIn(captions, workspace).right() + 1, workspace->width());
    QCOMPARE(sidebar->height(), columns->height());
    QCOMPARE(captions->height(), columns->height());
    auto* view = captions->findChild<CaptionView*>();
    auto* toolbar = captions->findChild<QWidget*>("captionToolbar");
    QVERIFY(view && formatting && toolbar);
    QCOMPARE(boundsIn(formatting, captions).topLeft(), QPoint());
    const auto background = [](QWidget* pane) { return pane->grab(QRect(0, 0, 2, 2)).toImage().pixelColor(0, 0); };
    const auto captionColor = background(formatting);
    QCOMPARE(captionColor, captions->palette().color(QPalette::AlternateBase));
    QCOMPARE(background(sidebar), captionColor);
    if (!controller->meetingsCollapsed()) {
        QCOMPARE(background(meetingHeader), captionColor);
        QCOMPARE(background(controller->findChild<QWidget*>("pageRoot")), captions->palette().base().color());
    }
    QCOMPARE(formatting->width(), captions->width());
    QCOMPARE(boundsIn(view, captions).topLeft(), QPoint(0, formatting->height()));
    QCOMPARE(boundsIn(view, captions).right(), captions->rect().right());
    QCOMPARE(boundsIn(toolbar, captions).bottom(), captions->rect().bottom());
    verifyControlsFit(formatting, {"captionClock", "captionFont", "captionSize", "captionSpacing"});
    verifyControlsFit(toolbar, {"sendCaption", "pressEnter", "toggleListening", "saveCaptions", "clearCaptions",
                                "captionPreferences", "toggleActivityLog", "speakerMute", "speakerVolume",
                                "speakerPeak", "speakerPercent", "speakerDeviceName"});
    QCOMPARE(toolbar->findChildren<AudioLevelControl*>().size(), 1);
    auto* deviceName = toolbar->findChild<QLabel*>("speakerDeviceName");
    auto* mute = toolbar->findChild<QToolButton*>("speakerMute");
    QVERIFY(deviceName->parentWidget()->width() <= 180);
    QVERIFY(boundsIn(deviceName, toolbar).top() > boundsIn(mute, toolbar).bottom());
    QRect previous;
    for (const char* name : {"sendCaption", "pressEnter",
                             "speakerMute", "speakerPercent", "toggleListening", "saveCaptions",
                             "clearCaptions", "captionPreferences", "toggleActivityLog"}) {
        const QRect next = boundsIn(toolbar->findChild<QWidget*>(name), toolbar);
        QVERIFY2(previous.isEmpty() || next.top() > previous.bottom() ||
                 (next.bottom() >= previous.top() && next.left() > previous.right()), name);
        previous = next;
    }
}
}

class WorkspaceTests : public QObject {
    Q_OBJECT
private slots:
    void launcherRestoresPinsAndPositionsWindow() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        const auto path = temp.filePath("LauncherFixture.exe");
        QVERIFY(QFile::copy(QCoreApplication::applicationDirPath() + "/LauncherFixture.exe", path));
        const auto target = LauncherApp::fromExecutable(path);
        QVERIFY(!target.id.isEmpty());
        QVERIFY(LauncherApp::fromExecutable(QCoreApplication::applicationFilePath()).id.isEmpty());
        QVERIFY(LauncherApp::fromExecutable(path + " --anything").id.isEmpty());
        QVERIFY(LauncherApp::fromExecutable("relative.exe").id.isEmpty());
        QSettings settings(temp.filePath("layout.ini"), QSettings::IniFormat);
        const auto missing = "exe:" + temp.filePath("removed.exe");
        settings.setValue("launcher/pins", QStringList{missing, target.id, target.id});
        WindowsTop top;
        QWidget competitor(nullptr, Qt::Window | Qt::WindowStaysOnTopHint);
        competitor.setGeometry(50, 80, 200, 100);
        competitor.show();
        QWidget owner;
        owner.setGeometry(100, 260, 560, 350);
        {
            AppLauncher launcher(settings, &owner);
            auto* list = launcher.findChild<QListWidget*>("pinnedApplications");
            QVERIFY(list);
            QCOMPARE(list->count(), 2);
            QVERIFY(list->model()->moveRow({}, 1, {}, 0));
            QCOMPARE(settings.value("launcher/pins").toStringList(), QStringList({target.id, missing}));
        }
        AppLauncher launcher(settings, &owner);
        launcher.resize(AppLauncher::railWidth, owner.height());
        auto* list = launcher.findChild<QListWidget*>("pinnedApplications");
        QVERIFY(list);
        QCOMPARE(list->count(), 2);
        QCOMPARE(list->item(0)->toolTip(), "LauncherFixture");
        QVERIFY(!list->item(0)->icon().isNull());
        QCOMPARE(list->viewport()->cursor().shape(), Qt::PointingHandCursor);
        owner.show();
        owner.activateWindow();
        QVERIFY(QTest::qWaitForWindowExposed(&owner));
        const auto hwnd = reinterpret_cast<HWND>(owner.winId());
        QVERIFY(top.setPinned(hwnd, true).isEmpty());
        auto cleanup = qScopeGuard([&] {
            for (const auto& w : target.windows()) PostMessageW(w.handle, WM_CLOSE, 0, 0);
            QTest::qWait(120);
        });
        const auto click = [&] {
            QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualItemRect(list->item(0)).center());
        };
        click();
        QTRY_COMPARE_WITH_TIMEOUT(target.windows().size(), 1, 8000);
        const auto child = target.windows().first().handle;
        const auto frame = [](HWND handle) {
            RECT r{};
            if (SUCCEEDED(DwmGetWindowAttribute(handle, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) && !IsRectEmpty(&r))
                return QRect(r.left, r.top, r.right - r.left, r.bottom - r.top);
            return nativeBounds(handle);
        };
        const auto above = [&] {
            const QRect app = frame(child);
            const QRect handler = frame(hwnd);
            return qAbs(app.center().x() - handler.center().x()) <= 2 && app.bottom() + 1 == handler.top();
        };
        QTRY_VERIFY(above());
        QTRY_VERIFY(::GetForegroundWindow() == child);
        const auto higherThan = [](HWND upper, HWND lower) {
            for (auto w = GetWindow(lower, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV))
                if (w == upper) return true;
            return false;
        };
        const HWND rival = reinterpret_cast<HWND>(competitor.winId());
        QTRY_VERIFY(GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_TOPMOST);
        QTRY_VERIFY(higherThan(hwnd, child) && higherThan(child, rival));
        QVERIFY(SetWindowPos(rival, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE));
        QTRY_VERIFY(higherThan(hwnd, child) && higherThan(child, rival));
        QVERIFY(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
        const auto original = nativeBounds(child).size();
        click();
        QTRY_VERIFY(IsIconic(child));
        QTRY_VERIFY(!(GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_TOPMOST));
        QTRY_VERIFY(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
        owner.move(210, 290);
        owner.activateWindow();
        click();
        QTRY_VERIFY(!IsIconic(child) && above());
        QCOMPARE(nativeBounds(child).size(), original);
        QCOMPARE(target.windows().size(), 1);
        for (auto* screen : QGuiApplication::screens()) {
            if (screen == owner.screen()) continue;
            owner.move(screen->availableGeometry().center() - owner.rect().center());
            QTRY_COMPARE(owner.screen(), screen);
            QTRY_COMPARE(MonitorFromWindow(child, MONITOR_DEFAULTTONEAREST),
                         MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
            break;
        }
        ShowWindowAsync(child, SW_MAXIMIZE);
        QTRY_VERIFY(IsZoomed(child));
        click();
        QTRY_VERIFY(IsIconic(child));
        click();
        QTRY_VERIFY(!IsZoomed(child) && above() && MonitorFromWindow(child, MONITOR_DEFAULTTONEAREST) ==
                    MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
        MONITORINFO monitor{sizeof(monitor)};
        QVERIFY(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor));
        const RECT work = monitor.rcWork;
        const auto placeOwner = [&](int w, int h) {
            click();
            QTRY_VERIFY(IsIconic(child));
            QVERIFY(SetWindowPos(hwnd, nullptr, work.left, work.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE));
            owner.activateWindow();
            click();
        };
        placeOwner((work.right - work.left) / 2, work.bottom - work.top);
        QTRY_COMPARE(frame(child).left(), frame(hwnd).right() + 1);
        QVERIFY(!frame(child).intersects(frame(hwnd)));
        placeOwner(work.right - work.left, (work.bottom - work.top) / 2);
        QTRY_COMPARE(frame(child).top(), frame(hwnd).bottom() + 1);
        QVERIFY(!frame(child).intersects(frame(hwnd)));
        QVERIFY(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST);
        click();
        QTRY_VERIFY(IsIconic(child));
        QVERIFY(top.setPinned(hwnd, false).isEmpty());
        QTRY_VERIFY(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST));
        click();
        QTRY_VERIFY(!IsIconic(child) && higherThan(hwnd, child) &&
                    (GetWindowLongPtrW(child, GWL_EXSTYLE) & WS_EX_TOPMOST));
        click();
        QTRY_VERIFY(IsIconic(child));
        QTRY_VERIFY(!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST));
        owner.activateWindow();
        emit list->customContextMenuRequested(list->visualItemRect(list->item(1)).center());
        auto* menu = launcher.findChild<QMenu*>("pinOptions");
        QVERIFY(menu && menu->isVisible());
        QCOMPARE(menu->actions().size(), 2);
        QCOMPARE(menu->actions().last()->text(), "Unpin");
        menu->actions().last()->trigger();
        menu->close();
        QCOMPARE(settings.value("launcher/pins").toStringList(), QStringList{target.id});
    }

    void installedAppPicker() {
        QTemporaryDir temp;
        QSettings settings(temp.filePath("layout.ini"), QSettings::IniFormat);
        AppLauncher launcher(settings, nullptr);
        auto* add = launcher.findChild<QToolButton*>("pinApplication");
        QVERIFY(add);
        int count = 0;
        QTimer::singleShot(0, &launcher, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* list = dialog->findChild<QListWidget*>("installedApplications");
            if (list && list->count()) {
                count = list->count();
                dialog->findChild<QLineEdit*>()->setText(list->item(0)->text());
                dialog->accept();
            } else dialog->reject();
        });
        add->click();
        QVERIFY(count > 0);
        const auto saved = settings.value("launcher/pins").toStringList();
        QCOMPARE(saved.size(), 1);
        QVERIFY(saved.first().startsWith("app:"));
    }

    void transcriptReportsErrorsAndPreservesUtf8() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        TranscriptStore store;
        const auto file = temp.filePath("captions.txt");
        QVERIFY(store.Open(file.toStdWString()));
        QVERIFY(store.AppendLines({L"café", L"two"}, 0, 2));
        QVERIFY(store.Close());
        QVERIFY(!store.AppendLines({L"closed"}, 0, 1));
        QFile saved(file);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const auto bytes = saved.readAll();
        QVERIFY(bytes.startsWith("\xef\xbb\xbf"));
        QVERIFY(bytes.endsWith("caf\xc3\xa9\r\ntwo\r\n"));
        saved.close();
        QVERIFY(store.Open(file.toStdWString()));
        const auto lock = CreateFileW(file.toStdWString().c_str(), GENERIC_READ | GENERIC_WRITE,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(lock != INVALID_HANDLE_VALUE);
        auto release = qScopeGuard([&] { CloseHandle(lock); });
        QVERIFY(LockFile(lock, 0, 0, MAXDWORD, 0));
        QVERIFY(!store.AppendLines({L"blocked"}, 0, 1));
        QVERIFY(UnlockFile(lock, 0, 0, MAXDWORD, 0));
        QVERIFY(store.Close());
        QWidget sidebar;
        CaptionPane pane(&sidebar, nullptr);
        Settings settings;
        settings.hotkeyVirtualKey = 0;
        settings.transcriptPath = temp.path().toStdWString();
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        QVERIFY(pane.initialize(settings));
        auto* warning = pane.findChild<QLabel*>("recordingWarning");
        QVERIFY(warning);
        QTRY_VERIFY(!warning->isHidden());
        QVERIFY(warning->text().contains("Save"));
        QCoreApplication::postEvent(&pane, new CaptionStatus(L"Connected"));
        QCoreApplication::sendPostedEvents(&pane);
        QVERIFY(!warning->isHidden());
    }

    void formattingClockShowsLocalTime() {
        QWidget sidebar;
        CaptionPane pane(&sidebar, nullptr);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        auto* bar = pane.findChild<QWidget*>("captionFormattingBar");
        auto* clock = pane.findChild<QLabel*>("captionClock");
        QVERIFY(bar && clock);
        QVERIFY(clock->alignment().testFlag(Qt::AlignLeft));
        QVERIFY(QRegularExpression("^(0[1-9]|1[0-2]):[0-5][0-9] (AM|PM)$").match(clock->text()).hasMatch());
        clock->clear();
        QTRY_COMPARE_WITH_TIMEOUT(clock->text(), QTime::currentTime().toString("hh:mm AP"), 2500);
        for (int width : {950, pane.minimumWidth()}) {
            pane.resize(width, 350);
            QCoreApplication::processEvents();
            verifyControlsFit(bar, {"captionClock", "captionFont", "captionSize", "captionSpacing"});
            QCOMPARE(clock->x(), bar->layout()->contentsMargins().left());
            QVERIFY(clock->width() >= clock->fontMetrics().horizontalAdvance(clock->text()));
        }
    }

    void formattingDropdownsIgnoreMouseWheel() {
        QWidget sidebar;
        CaptionPane pane(&sidebar, nullptr);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        for (const char* name : {"captionFont", "captionSize", "captionSpacing"}) {
            auto* box = pane.findChild<QComboBox*>(name);
            QVERIFY2(box && box->count() >= 3, name);
            box->setCurrentIndex(1);
            QSignalSpy changed(box, &QComboBox::currentIndexChanged);
            for (bool focus : {false, true}) {
                if (focus) box->setFocus();
                else box->clearFocus();
                const QPoint pos = box->rect().center();
                for (int delta : {120, -120}) {
                    QWheelEvent wheel(pos, box->mapToGlobal(pos), {}, QPoint(0, delta),
                                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                    QApplication::sendEvent(box, &wheel);
                    QCOMPARE(box->currentIndex(), 1);
                }
            }
            QCOMPARE(changed.count(), 0);
            QTest::keyClick(box, Qt::Key_Down);
            QCOMPARE(box->currentIndex(), 2);
        }
    }

    void pickerOutlineFollowsNativeFrames() {
        QList<QRect> displays;
        QVERIFY(::EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT r, LPARAM data) -> BOOL {
            auto& list = *reinterpret_cast<QList<QRect>*>(data);
            const QRect screen(r->left, r->top, r->right - r->left, r->bottom - r->top);
            if (screen.contains(QPoint(0, 0))) list.prepend(screen);
            else list.append(screen);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&displays)));
        QVERIFY(!displays.isEmpty());

        QWidget owner;
        owner.setAttribute(Qt::WA_ShowWithoutActivating);
        owner.setGeometry(20, 20, 80, 60);
        owner.show();
        QWidget target(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
        target.setAttribute(Qt::WA_ShowWithoutActivating);
        target.show();
        WindowPickOutline outline(&owner);
        const auto targetWindow = reinterpret_cast<HWND>(target.winId());
        const auto checkFrame = [&](QRect frame) {
            QVERIFY(::SetWindowPos(targetWindow, HWND_TOP, frame.x(), frame.y(), frame.width(), frame.height(),
                                   SWP_NOACTIVATE));
            QCoreApplication::processEvents();
            QCOMPARE(nativeBounds(targetWindow), frame);
            outline.showAround(targetWindow);
            QCoreApplication::processEvents();
            QVERIFY(outline.isVisible());
            const auto overlay = reinterpret_cast<HWND>(outline.winId());
            QTRY_COMPARE(nativeBounds(overlay), frame);
            QCOMPARE(::MonitorFromWindow(overlay, MONITOR_DEFAULTTONEAREST),
                     ::MonitorFromWindow(targetWindow, MONITOR_DEFAULTTONEAREST));
            QVERIFY(::GetForegroundWindow() != overlay);
            QVERIFY(::WindowFromPoint({frame.center().x(), frame.center().y()}) != overlay);
            QVERIFY(::WindowFromPoint({frame.left() + 1, frame.top() + 1}) != overlay);
            HRGN nativeRegion = ::CreateRectRgn(0, 0, 0, 0);
            QVERIFY(nativeRegion);
            const int kind = ::GetWindowRgn(overlay, nativeRegion);
            const QRegion ring = QRegion::fromHRGN(nativeRegion);
            ::DeleteObject(nativeRegion);
            QCOMPARE(kind, int(COMPLEXREGION));
            QCOMPARE(ring.boundingRect(), QRect(QPoint(), frame.size()));
            QVERIFY(!ring.contains(ring.boundingRect().center()));
            QVERIFY(ring.contains(QPoint(1, 1)) && ring.contains(QPoint(frame.width() - 2, frame.height() - 2)));
            const QImage pixels = outline.grab().toImage();
            QVERIFY(!pixels.isNull());
            QCOMPARE(pixels.pixelColor(1, 1), QColor(Qt::red));
            QCOMPARE(pixels.pixelColor(pixels.width() - 2, pixels.height() - 2), QColor(Qt::red));
        };

        // Start on a secondary display, then reuse the visible overlay across monitors.
        for (auto it = displays.crbegin(); it != displays.crend(); ++it) {
            qInfo() << "Checking picker on native display" << *it;
            checkFrame(QRect(it->topLeft() + QPoint(80, 60), QSize(320, 180)));
        }
        outline.hide();
        checkFrame(displays.last()); // All four edges of a full-screen target must be visible.
        checkFrame(QRect(displays.first().topLeft() - QPoint(35, 20), QSize(280, 180)));
        outline.showAround(nullptr);
        QVERIFY(!outline.isVisible());
    }

    void sidebarPingStartsOpenStreamsAndStops() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        MeetingHandlerWindow window(settings, layout);
        QVERIFY(window.captionsReady());
        window.resize(1100, 520);

        auto* sidebar = window.findChild<QWidget*>("captionSidebar");
        auto* columns = window.findChild<QSplitter*>("workspaceColumns");
        QVERIFY(sidebar && columns);
        auto* panel = sidebar->findChild<PingStatusPanel*>("pingStatusPanel");
        auto* toggle = sidebar->findChild<QToolButton*>("showPingStatus");
        auto* targets = sidebar->findChild<QWidget*>("targetScroll");
        QVERIFY(panel && toggle && targets);
        QCOMPARE(panel->parentWidget(), sidebar);
        QCOMPARE(panel->window(), &window);
        QVERIFY(!panel->isWindow() && toggle->isCheckable());

        auto* ping = panel->findChild<QProcess*>();
        auto* output = panel->findChild<QPlainTextEdit*>("pingOutput");
        auto* retry = panel->findChild<QTimer*>(QString(), Qt::FindDirectChildrenOnly);
        QVERIFY(ping && output && retry);
        const QString program = ping->program();
        const QFileInfo executable(program);
        QVERIFY(executable.isAbsolute() && executable.isFile());
        QCOMPARE(executable.fileName().toLower(), "ping.exe");
        QCOMPARE(ping->arguments(), QStringList({"google.com", "-t"}));
        QCOMPARE(ping->state(), QProcess::NotRunning);
        QVERIFY(output->isReadOnly() && output->maximumBlockCount() > 0);
        const QString unavailable = QStringLiteral("bytes=— time=— TTL=—");
        QCOMPARE(output->placeholderText(), unavailable);
        QVERIFY(panel->findChildren<QLabel*>().isEmpty());
        QCOMPARE(output->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QCOMPARE(output->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);

        QSignalSpy starts(ping, &QProcess::started);
        QList<QColor> pingBackgrounds;
        auto* controller = window.findChild<MeetingControllerPane*>();
        auto* transcript = window.findChild<CaptionView*>();
        QVERIFY(controller && transcript);
        const auto paneColors = [&] {
            return QList<QColor>{sidebar->palette().color(QPalette::Window),
                                 controller->palette().color(QPalette::Window),
                                 transcript->palette().color(QPalette::Base)};
        };
        const auto normalColors = paneColors();
        QList<QList<QColor>> observedColors;
        const QColor warningRed("#861e2b");
        connect(output, &QPlainTextEdit::textChanged, output, [&] {
            if (!output->toPlainText().isEmpty()) {
                pingBackgrounds.append(output->palette().color(QPalette::Base));
                observedColors.append(paneColors());
            }
        });
        showWithPingFixture(window, "--ping-stream-fixture");
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_COMPARE(starts.size(), 1);
        QVERIFY(panel->isVisible() && toggle->isChecked());
        QCOMPARE(toggle->accessibleName(), "Hide ping status for google.com");
        const auto widths = columns->sizes();
        const QSize stripSize = toggle->size();
        const int expandedTargetHeight = targets->height();
        QCOMPARE(stripSize, QSize(sidebar->width(), columns->handleWidth()));
        QVERIFY(expandedTargetHeight > panel->height());
        QCOMPARE(targets->geometry().bottom() + 1, toggle->y());
        QCOMPARE(toggle->geometry().bottom() + 1, panel->y());
        QCOMPARE(panel->geometry().bottom(), sidebar->rect().bottom());
        QVERIFY(sidebar->rect().contains(panel->geometry()));
        QVERIFY(panel->rect().contains(output->geometry()));
        const auto expected = QStringList({
            "Unreachable",
            "bytes=32 time=17ms TTL=117",
            "bytes=32 time<1ms TTL=128",
            "bytes=64 time=23ms TTL=59",
            QStringLiteral("bytes=— time=9ms TTL=—"),
            "Unreachable"
        }).join(u'\n');
        QTRY_COMPARE(output->toPlainText(), expected);
        QCOMPARE(pingBackgrounds.size(), 6);
        QCOMPARE(pingBackgrounds.first(), warningRed);
        QVERIFY(pingBackgrounds.at(1) != warningRed);
        QCOMPARE(pingBackgrounds.last(), warningRed);
        for (const auto& color : observedColors.first())
            QVERIFY(color.red() > 2 * color.green() && color.red() > 2 * color.blue());
        QCOMPARE(observedColors.at(1), normalColors);
        QCOMPARE(observedColors.last(), observedColors.first());
        QCOMPARE(output->palette().color(QPalette::Text), QColor("#ffe2e5"));
        QCOMPARE(starts.size(), 1);
        const int originalHeight = panel->height();
        const auto drag = [toggle](int dy) {
            const QPoint center = toggle->rect().center();
            QTest::mousePress(toggle, Qt::LeftButton, {}, center);
            QTest::mouseMove(toggle, center + QPoint(0, dy));
            QTest::mouseRelease(toggle, Qt::LeftButton, {}, center);
        };
        drag(-80);
        QCOMPARE(panel->height(), originalHeight + 80);
        drag(32);
        const int resizedHeight = originalHeight + 48;
        QCOMPARE(panel->height(), resizedHeight);
        QCOMPARE(targets->height(), expandedTargetHeight - 48);
        QCOMPARE(columns->sizes(), widths);
        QVERIFY(toggle->isChecked() && ping->state() == QProcess::Running);
        QCOMPARE(starts.size(), 1);
        QTest::mouseClick(toggle, Qt::LeftButton, {}, toggle->rect().center());
        QVERIFY(panel->isHidden() && !toggle->isChecked());
        QCOMPARE(paneColors(), normalColors);
        QCOMPARE(toggle->accessibleName(), "Show ping status for google.com");
        QTRY_VERIFY(targets->height() > expandedTargetHeight);
        QCOMPARE(toggle->size(), stripSize);
        QCOMPARE(toggle->geometry().bottom(), sidebar->rect().bottom());
        QCOMPARE(columns->sizes(), widths);
        QCOMPARE(ping->state(), QProcess::NotRunning);
        QVERIFY(!retry->isActive());

        const QImage grip = toggle->grab().toImage();
        const int middleRow = grip.height() / 2;
        const QRgb background = grip.pixel(grip.width() / 4, middleRow);
        int dotCount = 0;
        bool insideDot = false;
        for (int x = grip.width() / 4; x < 3 * grip.width() / 4; ++x) {
            const bool ink = grip.pixel(x, middleRow) != background;
            if (ink && !insideDot) ++dotCount;
            insideDot = ink;
        }
        QCOMPARE(dotCount, 5);

        columns->setSizes({240, widths.at(1), widths.at(2) - (240 - widths.first())});
        const auto widerWidths = columns->sizes();
        ping->setProgram(temp.filePath("missing-ping.exe"));
        QTest::mouseClick(toggle, Qt::LeftButton, {}, toggle->rect().center());
        QVERIFY(panel->isVisible() && toggle->isChecked());
        QTRY_VERIFY(retry->isActive());
        QCOMPARE(panel->height(), resizedHeight);
        QCOMPARE(output->toPlainText(), QStringLiteral("Ping unavailable"));
        QVERIFY(output->toolTip().contains("Could not start ping"));
        QCOMPARE(columns->sizes(), widerWidths);
        QCOMPARE(panel->width(), sidebar->width());
        QCOMPARE(toggle->width(), sidebar->width());
        QCOMPARE(toggle->geometry().bottom() + 1, panel->y());
        QTest::mouseClick(toggle, Qt::LeftButton, {}, QPoint(toggle->width() - 2, toggle->height() / 2));
        QVERIFY(!retry->isActive());
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_VERIFY(retry->isActive());
        ping->setProgram(QCoreApplication::applicationFilePath());
        retry->setInterval(200);
        QTRY_COMPARE(starts.size(), 2);
        ping->kill();
        QTRY_COMPARE(starts.size(), 3);
        QVERIFY(window.close());
        QCOMPARE(ping->state(), QProcess::NotRunning);
        QVERIFY(!retry->isActive());
    }

    void windowsSpeakerMuteIcon() {
        AudioLevelControl control(nullptr);
        app_theme::apply(UiTheme::Dark);
        auto* button = control.findChild<QToolButton*>("speakerMute");
        auto* slider = control.findChild<QSlider*>();
        QVERIFY(button && slider);
        QSignalSpy requests(&control, &AudioLevelControl::muteRequested);
        QSignalSpy volumeWrites(&control, &AudioLevelControl::volumeRequested);
        QVERIFY(button->isCheckable() && !button->isEnabled());
        QCOMPARE(button->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(slider->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(button->focusPolicy(), Qt::StrongFocus);
        control.setLevels({"device A", 55, 10, false});
        control.show();
        QVERIFY(button->isEnabled() && !button->isChecked());
        QCOMPARE(button->cursor().shape(), Qt::PointingHandCursor);
        QCOMPARE(slider->cursor().shape(), Qt::PointingHandCursor);
        const auto buttonFill = [button] { return button->grab(QRect(3, 3, 1, 1)).toImage().pixelColor(0, 0); };
        QCOMPARE(buttonFill(), control.palette().button().color());
        const QString onGlyph = button->text();
        QCOMPARE(onGlyph.size(), 1);
        QVERIFY(button->fontMetrics().inFont(onGlyph.front()));
        QCOMPARE(button->accessibleName(), "Mute Windows sound");
        QCOMPARE(button->toolTip(), button->accessibleName());
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(requests.size(), 1);
        const auto mute = requests.takeFirst();
        QCOMPARE(mute.at(0).toString(), "device A");
        QCOMPARE(mute.at(1).toBool(), true);
        QVERIFY(!button->isChecked());

        control.setLevels({"device A", 55, 0, true});
        QVERIFY(button->isChecked());
        QCOMPARE(buttonFill(), QColor("#a32434"));
        app_theme::apply(UiTheme::Light);
        QCOMPARE(buttonFill(), QColor("#a32434"));
        QVERIFY(button->text() != onGlyph && button->fontMetrics().inFont(button->text().front()));
        QCOMPARE(button->accessibleName(), "Unmute Windows sound");
        QCOMPARE(button->toolTip(), button->accessibleName());
        QCOMPARE(slider->value(), 55);
        QVERIFY(requests.isEmpty());
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(requests.size(), 1);
        const auto unmute = requests.takeFirst();
        QCOMPARE(unmute.at(0).toString(), "device A");
        QCOMPARE(unmute.at(1).toBool(), false);
        QVERIFY(button->isChecked());
        control.setLevels({"device A", 55, 4, false});
        QCOMPARE(buttonFill(), control.palette().button().color());
        QCOMPARE(button->text(), onGlyph);
        QTest::keyClick(button, Qt::Key_Space);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(requests.takeFirst().at(1).toBool(), true);

        QTest::mousePress(button, Qt::LeftButton);
        QVERIFY(button->isDown());
        control.setLevels({"device B", 32, 4, false});
        QTest::mouseRelease(button, Qt::LeftButton);
        QVERIFY(requests.isEmpty());
        control.setLevels({"device B", 32, 0, std::nullopt});
        QVERIFY(!button->isEnabled() && slider->isEnabled());
        QCOMPARE(button->cursor().shape(), Qt::ArrowCursor);
        QCOMPARE(slider->cursor().shape(), Qt::PointingHandCursor);
        button->click();
        QVERIFY(requests.isEmpty() && volumeWrites.isEmpty());
        QTest::keyClick(slider, Qt::Key_Right);
        QCOMPARE(volumeWrites.size(), 1);
        QVERIFY(requests.isEmpty());
    }

    void playbackWorkerRejectsWritesForAStaleDevice() {
        WindowsAudioLevels audio;
        QSignalSpy levels(&audio, &WindowsAudioLevels::levelsChanged);
        QSignalSpy failures(&audio, &WindowsAudioLevels::writeFailed);
        audio.setMonitoring(true);
        levels.clear();
        const QString missingId = "unavailable-test-output";
        audio.setVolume(missingId, 40);
        QCOMPARE(levels.size(), 1);
        QVERIFY(levels.takeFirst().first().value<AudioLevels>().deviceId != missingId);
        audio.setMuted(missingId, true);
        QCOMPARE(failures.size(), 1);
        QCOMPARE(levels.size(), 1);
        audio.setMonitoring(false);
    }

    void playbackSelectionFollowsTheChosenOutput() {
        WindowsAudioLevels audio;
        QSignalSpy inventory(&audio, &WindowsAudioLevels::outputDevicesListed);
        QSignalSpy levels(&audio, &WindowsAudioLevels::levelsChanged);
        audio.listOutputDevices();
        QCOMPARE(inventory.size(), 1);
        const auto outputs = inventory.takeFirst().first().value<QList<SoundOutputDevice>>();
        audio.setMonitoring(true);
        audio.selectOutputDevice({});
        const QString defaultId = levels.last().first().value<AudioLevels>().deviceId;
        for (const auto& output : outputs) {
            QVERIFY(!output.id.isEmpty() && !output.name.isEmpty());
            audio.selectOutputDevice(output.id);
            QCOMPARE(levels.last().first().value<AudioLevels>().deviceId, output.id);
        }
        audio.selectOutputDevice("offline-test-output");
        const auto offline = levels.last().first().value<AudioLevels>();
        QVERIFY(offline.deviceId.isEmpty());
        QVERIFY(!offline.volumePercent && !offline.peakPercent && !offline.muted.has_value());
        audio.selectOutputDevice({});
        QCOMPARE(levels.last().first().value<AudioLevels>().deviceId, defaultId);
        audio.setMonitoring(false);
    }

    void globalShortcutsIgnoreTheLegacyMicrophoneChord() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        constexpr unsigned mods = MOD_ALT | MOD_CONTROL | MOD_SHIFT;
        const auto qtMods = Qt::AltModifier | Qt::ControlModifier | Qt::ShiftModifier;
        constexpr auto pin = size_t(WindowAction::Pin);
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("capture.txt").toStdWString();
        settings.hotkeyModifiers = mods;
        settings.hotkeyVirtualKey = VK_F21;
        settings.windowsTop.shortcuts[pin] = {mods, VK_F20};
        settings.Save();
        const auto ini = Settings::FilePath();
        const auto cleanLegacyKeys = qScopeGuard([&] {
            ::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneHotkeyModifiers", nullptr, ini.c_str());
            ::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneHotkeyVirtualKey", nullptr, ini.c_str());
            ::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneDeviceId", nullptr, ini.c_str());
        });
        QVERIFY(::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneHotkeyModifiers",
                                             std::to_wstring(mods).c_str(), ini.c_str()));
        QVERIFY(::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneHotkeyVirtualKey",
                                             std::to_wstring(VK_F22).c_str(), ini.c_str()));
        QVERIFY(::WritePrivateProfileStringW(L"LiveCaptionView", L"MicrophoneDeviceId", L"old-input", ini.c_str()));
        Settings loaded;
        loaded.Load();
        QVERIFY(loaded.outputDeviceId.empty());
        QWidget owner, sidebar(&owner), otherApp;
        const auto otherFrame = reinterpret_cast<HWND>(otherApp.winId());
        CaptionPane pane(&sidebar, &owner);
        QVERIFY(pane.initialize(loaded));
        // Another app can claim the old microphone shortcut immediately after startup.
        QVERIFY(::RegisterHotKey(otherFrame, 1, mods | MOD_NOREPEAT, VK_F22));
        QVERIFY(::RegisterHotKey(otherFrame, 2, mods | MOD_NOREPEAT, VK_F23));
        auto* preferences = pane.findChild<QToolButton*>("captionPreferences");
        QVERIFY(preferences);
        bool duplicateRejected = false, reservedRejected = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            auto* edit = dialog->findChild<QLineEdit*>("windowPinHotkey");
            auto* ok = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
            auto* error = dialog->findChild<QLabel*>("shortcutError");
            dialog->findChild<QTabWidget*>()->setCurrentWidget(edit->parentWidget());
            QTest::keyClick(edit, Qt::Key_F21, qtMods);
            ok->click();
            duplicateRejected = dialog->isVisible() && error->text().contains("different shortcuts");
            QTest::keyClick(edit, Qt::Key_F23, qtMods);
            ok->click();
            reservedRejected = dialog->isVisible() && error->text().contains("unavailable");
            dialog->reject();
        });
        preferences->click();
        QVERIFY(duplicateRejected && reservedRejected);
        QVERIFY(!::RegisterHotKey(otherFrame, 3, mods | MOD_NOREPEAT, VK_F20));

        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            dialog->findChild<QPushButton*>("windowPinHotkeyClear")->click();
            dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
        preferences->click();
        QVERIFY(::RegisterHotKey(otherFrame, 3, mods | MOD_NOREPEAT, VK_F20));
        for (int id : {1, 2, 3}) ::UnregisterHotKey(otherFrame, id);
        Settings saved;
        saved.Load();
        QCOMPARE(saved.windowsTop.shortcuts[pin].key, 0U);
        QCOMPARE(saved.hotkeyVirtualKey, unsigned(VK_F21));
    }

    void speakerControlFollowsWindowsWithoutWritingOnRefresh() {
        AudioLevelControl speakers(nullptr);
        auto* slider = speakers.findChild<QSlider*>("speakerVolume");
        auto* meter = speakers.findChild<QProgressBar*>("speakerPeak");
        auto* percent = speakers.findChild<QLabel*>("speakerPercent");
        auto* name = speakers.findChild<QLabel*>("speakerDeviceName");
        QVERIFY(slider && meter && percent && name);
        QSignalSpy writes(&speakers, &AudioLevelControl::volumeRequested);
        QVERIFY(!slider->isEnabled());
        QCOMPARE(percent->text(), QStringLiteral("—"));

        speakers.setLevels({"output A", 31, 24, false, "Headset"});
        QCOMPARE(name->text(), "Headset");
        QVERIFY(slider->isEnabled());
        QCOMPARE(slider->value(), 31);
        QCOMPARE(meter->value(), 24);
        QVERIFY(writes.isEmpty());

        QTest::keyClick(slider, Qt::Key_Right);
        QCOMPARE(writes.size(), 1);
        const auto step = writes.takeFirst();
        QCOMPARE(step.at(0).toString(), "output A");
        QCOMPARE(step.at(1).toInt(), 32);
        const QString longName = "Conference room USB speakers with a long device name";
        speakers.setLevels({"output A", 32, 79, false, longName});
        QVERIFY(name->text().endsWith(QChar(0x2026)));
        QCOMPARE(name->toolTip(), longName);
        QCOMPARE(percent->text(), "32%");
        QCOMPARE(meter->value(), 79);
        QVERIFY(writes.isEmpty());

        slider->setSliderDown(true);
        slider->setSliderPosition(37);
        slider->setSliderDown(false);
        QCOMPARE(writes.size(), 1);
        const auto drag = writes.takeFirst();
        QCOMPARE(drag.at(0).toString(), "output A");
        QCOMPARE(drag.at(1).toInt(), 37);
        slider->setSliderDown(true);
        slider->setSliderPosition(89);
        speakers.setLevels({"output B", 18, std::nullopt, false, "Laptop speakers"});
        QCOMPARE(name->text(), "Laptop speakers");
        slider->setSliderDown(false);
        QCOMPARE(slider->value(), 18);
        QVERIFY(!meter->isEnabled());
        speakers.setLevels({});
        QCOMPARE(name->accessibleName(), "Device unavailable");
        QVERIFY(!slider->isEnabled());
        QCOMPARE(percent->text(), QStringLiteral("—"));
        QVERIFY(writes.isEmpty());
    }

    void speakerVolumeArrowsRespectFocusAndSettings() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        QList<bool> requests;
        MeetingHandlerWindow window(settings, layout);
        auto* captions = window.findChild<CaptionPane*>();
        auto* picker = window.findChild<QToolButton*>("pickCaptionTarget");
        auto* meetings = window.findChild<QPushButton*>("collapseMeetingsButton");
        auto* view = window.findChild<CaptionView*>();
        auto* spacing = window.findChild<QComboBox*>("captionSpacing");
        auto* speaker = window.findChild<QSlider*>("speakerVolume");
        auto* preferences = window.findChild<QToolButton*>("captionPreferences");
        QVERIFY(window.captionsReady() && captions && picker && meetings && view && spacing && speaker && preferences);
        // Record the command without changing the machine's actual speaker volume.
        QVERIFY(disconnect(captions, &CaptionPane::speakerVolumeStepRequested, nullptr, nullptr));
        connect(captions, &CaptionPane::speakerVolumeStepRequested, &window,
                [&](bool increase) { requests.append(increase); });
        showWithPingFixture(window);
        window.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&window));
        for (auto* widget : QList<QWidget*>{picker, meetings, view}) {
            widget->setFocus();
            QTest::keyClick(widget, Qt::Key_Up);
            QTest::keyClick(widget, Qt::Key_Down);
            QCOMPARE(requests, QList<bool>({true, false}));
            requests.clear();
        }
        QTest::keyClick(view, Qt::Key_Up, Qt::ShiftModifier);
        QTest::keyClick(view, Qt::Key_Down, Qt::ControlModifier);
        spacing->setFocus();
        const int previousSpacing = spacing->currentIndex();
        QTest::keyClick(spacing, Qt::Key_Down);
        QCOMPARE(spacing->currentIndex(), previousSpacing + 1);
        {
            const QSignalBlocker blockVolumeWrites(speaker);
            speaker->setEnabled(true);
            speaker->setValue(40);
            speaker->setFocus();
            QTest::keyClick(speaker, Qt::Key_Up);
            QCOMPARE(speaker->value(), 40 + speaker->singleStep());
        }
        QMenu menu(&window);
        auto* first = menu.addAction("First");
        auto* second = menu.addAction("Second");
        view->setFocus();
        menu.popup(window.mapToGlobal(QPoint(20, 20)));
        menu.setActiveAction(first);
        QTest::keyClick(&menu, Qt::Key_Down);
        QCOMPARE(menu.activeAction(), second);
        menu.close();
        QVERIFY(requests.isEmpty());

        const auto setOption = [&](bool enabled) {
            bool previousValueFound = false;
            QTimer::singleShot(0, &window, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                if (auto* box = dialog->findChild<QCheckBox*>("speakerVolumeArrowKeys")) {
                    previousValueFound = box->isChecked() != enabled;
                    box->setFocus();
                    QTest::keyClick(box, Qt::Key_Down);
                    box->setChecked(enabled);
                }
                dialog->accept();
            });
            preferences->click();
            QVERIFY(previousValueFound && requests.isEmpty());
            view->setFocus();
        };
        setOption(false);
        QTest::keyClick(view, Qt::Key_Up);
        QTest::keyClick(view, Qt::Key_Down);
        QVERIFY(requests.isEmpty());
        setOption(true);
        QTest::keyClick(view, Qt::Key_Up);
        QTest::keyClick(view, Qt::Key_Up);
        QCOMPARE(requests, QList<bool>({true, true}));

        QWidget otherWindow;
        otherWindow.show();
        otherWindow.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&otherWindow));
        QTest::keyClick(&otherWindow, Qt::Key_Down);
        QCOMPARE(requests.size(), 2);
    }

    void listeningStartsWindowsCaptionsOnce() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::WindowsLiveCaptions;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        bool windowOpen = false;
        int launches = 0;
        QWidget owner, sidebar(&owner);
        CaptionPane pane(&sidebar, &owner, {
            [&] { return windowOpen; }, [&] { ++launches; return true; }
        });
        QVERIFY(pane.initialize(settings));
        auto* listen = pane.findChild<QToolButton*>("toggleListening");
        auto* view = pane.findChild<CaptionView*>();
        QVERIFY(listen && view);
        QCOMPARE(launches, 0);
        QCOMPARE(listen->accessibleName(), "Start Windows Live Captions and listen");
        listen->click();
        QCOMPARE(launches, 1);
        QVERIFY(!listen->isEnabled());
        listen->click();
        QTest::qWait(350);
        QCOMPARE(launches, 1);
        QVERIFY(!listen->isEnabled());

        windowOpen = true;
        QTRY_COMPARE(listen->accessibleName(), "Stop caption listening");
        QVERIFY(listen->isEnabled());
        listen->click();
        QCOMPARE(listen->accessibleName(), "Resume caption listening");
        QCoreApplication::postEvent(&pane, new CaptionUpdate(0, {L"Existing caption"}));
        QTRY_COMPARE(QString::fromStdWString(view->FullText()), QStringLiteral("Existing caption\r\n"));
        listen->click();
        QCOMPARE(listen->accessibleName(), "Stop caption listening");
        QCOMPARE(QString::fromStdWString(view->FullText()), QStringLiteral("Existing caption\r\n"));
        QCOMPARE(launches, 1);
    }

    void failedWindowsStartCanRetryAndSwitchToChrome() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::WindowsLiveCaptions;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        int launches = 0;
        int windowChecks = 0;
        bool windowOpen = false;
        QWidget owner, sidebar(&owner);
        CaptionPane pane(&sidebar, &owner, {
            [&] { ++windowChecks; return windowOpen; }, [&] { return ++launches > 1; }
        });
        QVERIFY(pane.initialize(settings));
        auto* listen = pane.findChild<QToolButton*>("toggleListening");
        auto* preferences = pane.findChild<QToolButton*>("captionPreferences");
        QVERIFY(listen && preferences);
        listen->click();
        auto* warning = pane.findChild<QMessageBox*>();
        QVERIFY(warning && warning->isVisible());
        QVERIFY(listen->isEnabled());
        QCOMPARE(listen->accessibleName(), "Start Windows Live Captions and listen");
        warning->accept();
        listen->click();
        QCOMPARE(launches, 2);
        QVERIFY(!listen->isEnabled());

        bool choseChrome = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* source = dialog->findChild<QComboBox*>("captionSource");
            if (source) {
                source->setCurrentText("Chrome Live Caption");
                choseChrome = source->currentIndex() == 1;
            }
            dialog->accept();
        });
        preferences->click();
        QVERIFY(choseChrome);
        const int checksBeforeChrome = windowChecks;
        windowOpen = true;
        QTest::qWait(350);
        QVERIFY(listen->isEnabled());
        QCOMPARE(listen->accessibleName(), "Resume caption listening");
        listen->click();
        QCOMPARE(listen->accessibleName(), "Stop caption listening");
        listen->click();
        QCOMPARE(listen->accessibleName(), "Resume caption listening");
        QCOMPARE(launches, 2);
        QCOMPARE(windowChecks, checksBeforeChrome);
    }

    void outputPickerRemembersDisconnectedAndRenamedDevices() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("capture.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        WindowsAudioLevels audio;
        QWidget owner;
        QTimer::singleShot(0, &owner, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto close = qScopeGuard([&] { dialog->accept(); });
            auto* output = dialog->findChild<QComboBox*>("soundOutputDevice");
            QVERIFY(output);
            const SoundOutputDevice speakers{"usb-a", "USB audio"};
            const SoundOutputDevice headphones{"usb-b", "USB audio"};
            emit audio.outputDevicesListed({speakers, headphones});
            QCOMPARE(output->count(), 3);
            output->setCurrentIndex(2);
            emit audio.outputDevicesListed({speakers});
            QCOMPARE(output->currentText(), "USB audio (unavailable)");
            QCOMPARE(output->currentData().value<SoundOutputDevice>().id, headphones.id);
            emit audio.outputDevicesListed({{headphones.id, "Desk headphones"}, speakers});
            QCOMPARE(output->currentText(), "Desk headphones");
            QCOMPARE(output->currentData().value<SoundOutputDevice>().id, headphones.id);
        });
        QVERIFY(ShowSettingsDialog(&owner, settings, audio));
        settings.Save();
        Settings saved;
        saved.Load();
        QCOMPARE(saved.outputDeviceId, L"usb-b");
        QCOMPARE(saved.outputDeviceName, L"Desk headphones");

        QWidget sidebar(&owner);
        CaptionPane pane(&sidebar, &owner);
        QSignalSpy selections(&pane, &CaptionPane::outputDeviceSelected);
        QVERIFY(pane.initialize(saved));
        QCOMPARE(selections.size(), 1);
        QCOMPARE(selections.takeFirst().first().toString(), "usb-b");
        auto* preferences = pane.findChild<QToolButton*>("captionPreferences");
        QVERIFY(preferences);
        for (bool accept : {false, true}) {
            QTimer::singleShot(0, &pane, [accept] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                const auto close = qScopeGuard([&] { dialog->done(accept ? QDialog::Accepted : QDialog::Rejected); });
                auto* output = dialog->findChild<QComboBox*>("soundOutputDevice");
                QVERIFY(output);
                QCOMPARE(output->currentText(), "Desk headphones (unavailable)");
                output->setCurrentIndex(0);
                QCOMPARE(output->currentText(), "Windows default");
            });
            preferences->click();
            saved.Load();
            QCOMPARE(selections.size(), accept ? 1 : 0);
            QCOMPARE(saved.outputDeviceId, accept ? L"" : L"usb-b");
            QCOMPARE(saved.outputDeviceName, accept ? L"" : L"Desk headphones");
        }
        QVERIFY(selections.first().first().toString().isEmpty());
    }

    void captionDialogSettingsAndSave() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.transcriptPath = temp.filePath("capture.txt").toStdWString();
        settings.saveFolder = temp.path().toStdWString();
        settings.hotkeyVirtualKey = 0;
        WindowsAudioLevels audio;
        QWidget owner;
        bool fieldsFound = false;
        const auto editSettings = [&](bool accept) {
            QTimer::singleShot(0, &owner, [&, accept] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                auto* source = dialog->findChild<QComboBox*>("captionSource");
                auto* theme = dialog->findChild<QComboBox*>("captionTheme");
                auto* hotkey = dialog->findChild<QLineEdit*>("sendHotkey");
                auto* copySelection = dialog->findChild<QCheckBox*>("copySelectedCaptions");
                auto* arrows = dialog->findChild<QCheckBox*>("speakerVolumeArrowKeys");
                auto* output = dialog->findChild<QComboBox*>("soundOutputDevice");
                auto* pin = dialog->findChild<QLineEdit*>("windowPinHotkey");
                auto* border = dialog->findChild<QSlider*>("windowBorderWidth");
                auto* opacity = dialog->findChild<QSlider*>("windowOpacityPercent");
                auto* hover = dialog->findChild<QCheckBox*>("windowOpaqueOnHover");
                auto* controlPreview = dialog->findChild<QCheckBox*>("interactivePreview");
                auto* tabs = dialog->findChild<QTabWidget*>();
                fieldsFound = source && theme && hotkey && copySelection && copySelection->isChecked() &&
                              arrows && arrows->isChecked() && output &&
                              output->currentText() == "Windows default" &&
                              !dialog->findChild<QWidget*>("microphoneDevice") && !dialog->findChild<QWidget*>("microphoneHotkey") &&
                              pin && border && opacity && hover && controlPreview &&
                              tabs && tabs->count() == 4 && tabs->currentIndex() == 0 &&
                              tabs->tabText(0) == "General" && tabs->widget(0)->isAncestorOf(source) && tabs->widget(0)->isAncestorOf(output) &&
                              tabs->tabText(1) == "Always on Top" && tabs->widget(1)->isAncestorOf(pin) &&
                              tabs->tabText(2) == "PiP && Crop" && tabs->widget(2)->isAncestorOf(controlPreview) &&
                              tabs->tabText(3) == "Opacity" && tabs->widget(3)->isAncestorOf(opacity);
                if (fieldsFound) {
                    for (auto* button : dialog->findChildren<QAbstractButton*>())
                        fieldsFound = fieldsFound && button->cursor().shape() ==
                            (button->isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
                    const auto appBackground = qApp->palette().window().color();
                    source->setCurrentIndex(1);
                    theme->setCurrentIndex(1);
                    fieldsFound = fieldsFound && dialog->palette().window().color() == Qt::white &&
                                  qApp->palette().window().color() == appBackground;
                    arrows->setChecked(false);
                    copySelection->setChecked(false);
                    QTest::keyClick(hotkey, Qt::Key_F8, Qt::ControlModifier | Qt::AltModifier);
                    tabs->setCurrentIndex(1);
                    QTest::keyClick(pin, Qt::Key_F11, Qt::AltModifier | Qt::ShiftModifier);
                    border->setValue(307);
                    tabs->setCurrentIndex(2);
                    controlPreview->setChecked(false);
                    tabs->setCurrentIndex(3);
                    opacity->setValue(53);
                    hover->setChecked(true);
                }
                if (accept) dialog->accept();
                else dialog->reject();
            });
            return ShowSettingsDialog(&owner, settings, audio);
        };
        QVERIFY(!editSettings(false));
        QVERIFY(fieldsFound);
        QCOMPARE(settings.theme, UiTheme::Dark);
        QCOMPARE(settings.hotkeyVirtualKey, 0U);
        QCOMPARE(settings.windowsTop.borderWidth, WindowsTopSettings::defaultBorderWidth);
        QCOMPARE(settings.windowsTop.shortcuts[size_t(WindowAction::Pin)].key, 0U);
        QVERIFY(!settings.windowsTop.opaqueOnHover && settings.windowsTop.interactivePreview);
        QVERIFY(settings.speakerVolumeArrowKeys);
        QVERIFY(settings.copySelectedCaptions);
        QVERIFY(editSettings(true));
        QVERIFY(fieldsFound);
        settings.Save();
        Settings savedSettings;
        savedSettings.Load();
        QCOMPARE(savedSettings.windowsTop.shortcuts[size_t(WindowAction::Pin)].key, unsigned(VK_F11));
        QCOMPARE(savedSettings.windowsTop.shortcuts[size_t(WindowAction::Pin)].modifiers, unsigned(MOD_ALT | MOD_SHIFT));
        QCOMPARE(savedSettings.windowsTop.borderWidth, 307);
        QCOMPARE(savedSettings.windowsTop.opacityPercent, 53);
        QVERIFY(savedSettings.windowsTop.opaqueOnHover && !savedSettings.windowsTop.interactivePreview);
        QCOMPARE(savedSettings.captionSource, CaptionSourcePreference::ChromeLiveCaption);
        QVERIFY(!savedSettings.speakerVolumeArrowKeys);
        QVERIFY(!savedSettings.copySelectedCaptions);
        QCOMPARE(settings.theme, UiTheme::Light);
        QCOMPARE(settings.captionSource, CaptionSourcePreference::ChromeLiveCaption);
        QCOMPARE(settings.hotkeyVirtualKey, unsigned(VK_F8));
        QCOMPARE(settings.hotkeyModifiers, unsigned(MOD_CONTROL | MOD_ALT));
        settings.hotkeyVirtualKey = 0;

        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        MeetingHandlerWindow window(settings, layout);
        QVERIFY(window.captionsReady());
        window.resize(1200, 640);
        showWithPingFixture(window);
        verifyColumnsFit(window.centralWidget());
        auto* captions = window.findChild<CaptionPane*>();
        QVERIFY(captions);
        auto* rows = captions->findChild<QSplitter*>("captionRows");
        QCOMPARE(rows->sizes().last(), qMax(settings.bottomPanelHeight, rows->widget(1)->minimumSizeHint().height()));
        auto* view = captions->findChild<CaptionView*>();
        auto* save = captions->findChild<QToolButton*>("saveCaptions");
        auto* listen = captions->findChild<QToolButton*>("toggleListening");
        QVERIFY(view && save && listen);
        listen->click();
        auto sendUpdate = [&](const wchar_t* text) {
            QCoreApplication::postEvent(captions, new CaptionUpdate(0, {text}));
        };
        sendUpdate(L"First caption");
        QTRY_VERIFY(!view->Empty());
        bool qtChooser = false;
        const QString path = temp.filePath("saved.txt");
        const auto saveCaptions = [&](bool accept) {
            QTimer::singleShot(0, &window, [&, accept] {
                auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                qtChooser = dialog->testOption(QFileDialog::DontUseNativeDialog);
                if (!accept) { dialog->reject(); return; }
                dialog->selectFile(path);
                sendUpdate(L"Final café caption");
                static_cast<QDialog*>(dialog)->accept();
            });
            save->click();
        };
        saveCaptions(false);
        QVERIFY(qtChooser);
        QCOMPARE(QString::fromStdWString(view->FullText()), QStringLiteral("First caption\r\n"));
        QVERIFY(!QFile::exists(path));
        saveCaptions(true);
        QFile saved(path);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), QByteArray::fromHex("efbbbf") + QStringLiteral("Final café caption\r\n").toUtf8());
        QVERIFY(view->Empty());
    }

    void upgradesSavedCollapsedMeetingRail_data() {
        QTest::addColumn<int>("savedDividerWidth");
        QTest::newRow("original rail without a stored width") << 0;
        QTest::newRow("six-pixel splitter") << 6;
    }

    void upgradesSavedCollapsedMeetingRail() {
        QFETCH(int, savedDividerWidth);
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        settings.sidePanelWidth = 160;
        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        QMainWindow previous;
        previous.resize(1000, 560);
        previous.show();
        QVERIFY(QTest::qWaitForWindowExposed(&previous));
        layout.setValue("geometry", previous.saveGeometry());
        layout.setValue("meetingsCollapsed", true);
        if (savedDividerWidth > 0) layout.setValue("collapsedDividerWidth", savedDividerWidth);
        previous.hide();

        MeetingHandlerWindow window(settings, layout);
        QVERIFY(window.captionsReady());
        showWithPingFixture(window);
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* columns = window.findChild<QSplitter*>("workspaceColumns");
        QVERIFY(columns);
        verifyMeetingsDivider(columns);
        const int previousSpan = savedDividerWidth > 0 ? savedDividerWidth : 48 + 2 * 6;
        QCOMPARE(window.width(), AppLauncher::railWidth + previous.width() - previousSpan + columns->handleWidth());
        QCOMPARE(columns->sizes().first(), settings.sidePanelWidth);
        QCOMPARE(columns->sizes().last(), previous.width() - previousSpan - settings.sidePanelWidth);
    }

    void threeColumnsShareOneWindow() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QSettings layout(temp.filePath("layout.ini"), QSettings::IniFormat);
        Settings settings;
        settings.captionSource = CaptionSourcePreference::ChromeLiveCaption;
        settings.transcriptPath = temp.filePath("captions.txt").toStdWString();
        settings.hotkeyVirtualKey = 0;
        settings.sidePanelWidth = 273;
        QPointer<CaptionView> formerView;
        int savedMeetingsWidth = 0;
        QList<int> savedCollapsedWidths;
        {
            MeetingHandlerWindow window(settings, layout);
            QVERIFY(window.captionsReady());
            window.resize(1200, 640);
            showWithPingFixture(window);
            window.activateWindow();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            auto* workspace = window.findChild<QWidget*>("workspace");
            QVERIFY(workspace);
            verifyColumnsFit(workspace);
            QVERIFY(!QIcon(":/icons/meeting-handler.ico").pixmap(16, 16).isNull());
            auto* captions = workspace->findChild<CaptionPane*>();
            auto* columns = workspace->findChild<QSplitter*>("workspaceColumns");
            QCOMPARE(columns->sizes().first(), settings.sidePanelWidth);
            auto* controller = workspace->findChild<MeetingControllerPane*>();
            QVERIFY(controller && !controller->isWindow() && controller->styleSheet().isEmpty());
            QVERIFY(!qApp->styleSheet().isEmpty());
            auto* log = window.findChild<QPlainTextEdit*>("appLog");
            auto* logPanel = window.findChild<QDialog*>("appLogPanel");
            QVERIFY(log && logPanel && !logPanel->isVisible());
            QVERIFY(logPanel->isWindow() && !logPanel->isModal());
            QVERIFY(log->toPlainText().contains("Ready"));
            auto* collapse = controller->findChild<QPushButton*>("collapseMeetingsButton");
            QVERIFY(collapse);
            QVERIFY(window.windowTitle().contains("No target selected"));
            auto* view = captions->findChild<CaptionView*>();
            formerView = view;
            QCOMPARE(view->viewport()->grab(QRect(0, 0, 8, 8)).toImage().pixelColor(1, 1), QColor(43, 43, 43));
            auto* listen = captions->findChild<QToolButton*>("toggleListening");
            auto* toggleLog = captions->findChild<QToolButton*>("toggleActivityLog");
            auto* send = captions->findChild<QPushButton*>("sendCaption");
            auto* pressEnter = captions->findChild<QCheckBox*>("pressEnter");
            QVERIFY(view && listen && toggleLog && send && pressEnter);
            QCOMPARE(view->window(), &window);
            listen->click();
            QCOMPARE(listen->accessibleName(), "Resume caption listening");

            QCOMPARE(window.findChildren<QPushButton*>("pageNavButton").size(), 0);
            QVERIFY(!window.findChild<QWidget*>("pageStack"));
            const QRect originalColumns = columns->geometry();
            toggleLog->click();
            QTRY_VERIFY(logPanel->isVisible());
            QCOMPARE(log->window(), logPanel);
            QCOMPARE(columns->geometry(), originalColumns);
            QVERIFY(toggleLog->isChecked());
            QVERIFY(view->isVisible());
            QVERIFY(logPanel->close());
            QVERIFY(!toggleLog->isChecked() && window.isVisible());
            controller->appendLog("Entry while the log window is closed");
            toggleLog->click();
            QVERIFY(logPanel->isVisible() && log->toPlainText().contains("Entry while the log window is closed"));
            toggleLog->click();
            QTRY_VERIFY(!logPanel->isVisible());
            window.activateWindow();
            QTRY_VERIFY(window.isActiveWindow());
            QTRY_COMPARE(columns->geometry().bottom(), workspace->rect().bottom());

            view->setFocus();
            QTest::keyClick(view, Qt::Key_Tab);
            QVERIFY(captions->isAncestorOf(QApplication::focusWidget()) && !view->hasFocus());
            send->setFocus();
            QTest::keyClick(send, Qt::Key_Tab);
            QTRY_COMPARE(QApplication::focusWidget(), pressEnter);
            auto* spacing = captions->findChild<QComboBox*>("captionSpacing");
            QVERIFY(spacing);
            spacing->setFocus();
            QTest::keyClick(spacing, Qt::Key_Tab);
            QCOMPARE(QApplication::focusWidget(), view);
            toggleLog->setFocus();
            for (int i = 0; i < 12 && !controller->isAncestorOf(QApplication::focusWidget()); ++i)
                QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
            QVERIFY(controller->isAncestorOf(QApplication::focusWidget()));

            QCoreApplication::postEvent(captions, new CaptionUpdate(0, {L"We'll review the meeting agenda and then take questions."}));
            QTRY_COMPARE(QString::fromStdWString(view->FullText()), QStringLiteral("We'll review the meeting agenda and then take questions.\r\n"));
            QVERIFY(window.grab().save("three-column-workspace.png"));
            QTest::keyClick(controller, Qt::Key_Return);
            QVERIFY(!log->toPlainText().contains("Select caption text before sending."));
            QTest::mouseDClick(view->viewport(), Qt::LeftButton, {}, QPoint(122, 15));
            QVERIFY(!log->toPlainText().contains("Pick a web tab before sending."));
            QTest::mouseClick(view->viewport(), Qt::LeftButton, {}, QPoint(5, 15));
            QTest::keyClick(view, Qt::Key_Return);
            QVERIFY(log->toPlainText().contains("Pick a web tab before sending."));
            send->click();
            QVERIFY(log->toPlainText().contains("Pick a web tab before sending."));
            QTest::keyClick(view, Qt::Key_Escape);
            ::PostMessageW(reinterpret_cast<HWND>(window.winId()), WM_HOTKEY, HOTKEY_SEND, 0);
            QTRY_VERIFY(log->toPlainText().contains("Select caption text before sending."));

            const auto expandedWidths = columns->sizes();
            const QSize expandedWindow = window.size();
            const int transcriptViewport = view->viewport()->width();
            auto* divider = columns->handle(2);
            auto* expand = divider->findChild<QToolButton*>("expandMeetingsButton");
            QVERIFY(expand && !expand->isVisible());
            QTest::mouseClick(collapse, Qt::LeftButton);
            QTRY_VERIFY(controller->meetingsCollapsed());
            verifyMeetingsDivider(columns);
            QVERIFY(!window.findChild<QWidget*>("pageRoot")->isVisible());
            QCOMPARE(columns->sizes().first(), expandedWidths.first());
            QCOMPARE(captions->width(), expandedWidths.last());
            QCOMPARE(view->viewport()->width(), transcriptViewport);
            QCOMPARE(window.size(), QSize(AppLauncher::railWidth + expandedWidths.first() + divider->width() + expandedWidths.last(), expandedWindow.height()));
            const auto dragDivider = [divider](int distance) {
                const QPoint start(divider->width() / 2, divider->height() / 4);
                QTest::mousePress(divider, Qt::LeftButton, {}, start);
                QTest::mouseMove(divider, start + QPoint(distance, 0));
                QTest::mouseRelease(divider, Qt::LeftButton, {}, start);
            };
            dragDivider(24);
            QTRY_COMPARE(columns->sizes().first(), expandedWidths.first() + 24);
            QVERIFY(controller->meetingsCollapsed());
            dragDivider(-24);
            QTRY_COMPARE(columns->sizes().first(), expandedWidths.first());
            expand->setFocus();
            QTest::keyClick(expand, Qt::Key_Space);
            QTRY_VERIFY(!controller->meetingsCollapsed());
            QVERIFY(!expand->isVisible() && collapse->hasFocus());
            QVERIFY(collapse->text().contains(QStringLiteral("Meetings (0/0)")));
            QVERIFY(window.findChild<QWidget*>("pageRoot")->isVisible());
            QTRY_COMPARE(columns->sizes(), expandedWidths);
            QCOMPARE(window.size(), expandedWindow);

            auto* preferences = captions->findChild<QToolButton*>("captionPreferences");
            QVERIFY(preferences);
            bool foundSettings = false;
            QTimer::singleShot(0, &window, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                foundSettings = dialog->parentWidget() == &window && dialog->findChild<QComboBox*>("captionSource")
                    && dialog->findChild<QLineEdit*>("sendHotkey") && dialog->findChild<QLineEdit*>("saveFolder");
                auto* theme = dialog->findChild<QComboBox*>("captionTheme");
                if (!theme) { dialog->reject(); return; }
                theme->setCurrentIndex(static_cast<int>(UiTheme::Light));
                dialog->accept();
            });
            preferences->click();
            QVERIFY(foundSettings);
            QVERIFY(window.isEnabled());
            QCOMPARE(captions->palette().color(QPalette::AlternateBase), QColor(246, 246, 246));
            verifyColumnsFit(workspace);

            window.resize(window.minimumWidth(), window.height());
            columns->setSizes({950, 324, 100});
            QCoreApplication::processEvents();
            verifyColumnsFit(workspace);
            toggleLog->click();
            const auto narrowWidths = columns->sizes();
            const QSize narrowWindow = window.size();
            collapse->click();
            QTRY_COMPARE(captions->width(), narrowWidths.last());
            QCOMPARE(columns->sizes().first(), narrowWidths.first());
            QCOMPARE(window.size(), QSize(AppLauncher::railWidth + narrowWidths.first() + divider->width() + narrowWidths.last(), narrowWindow.height()));
            auto* chromeWindows = logPanel->findChild<QComboBox*>("chromeWindowCombo");
            QVERIFY(logPanel->isVisible() && chromeWindows && logPanel->rect().contains(boundsIn(chromeWindows, logPanel)));
            QTest::mouseClick(expand, Qt::LeftButton);
            QCOMPARE(columns->sizes(), narrowWidths);
            toggleLog->click();
            auto* speaker = captions->findChild<QToolButton*>("speakerMute");
            QVERIFY(speaker);
            QVERIFY(boundsIn(speaker, captions).top() > boundsIn(send, captions).bottom());
            QVERIFY(boundsIn(spacing, captions).bottom() < boundsIn(view, captions).top());

            window.resize(expandedWindow);
            const int available = columns->width() - 2 * columns->handleWidth();
            columns->setSizes({settings.sidePanelWidth, 360, available - settings.sidePanelWidth - 360});
            auto* handle = columns->handle(2);
            const QPoint center = handle->rect().center();
            QTest::mousePress(handle, Qt::LeftButton, {}, center);
            QTest::mouseMove(handle, center + QPoint(36, 0));
            QTest::mouseRelease(handle, Qt::LeftButton);
            QTRY_VERIFY(controller->width() > 360);
            savedMeetingsWidth = controller->width();
            collapse->click();
            savedCollapsedWidths = columns->sizes();
            auto* pingToggle = window.findChild<QToolButton*>("showPingStatus");
            QVERIFY(pingToggle && pingToggle->isChecked());
            pingToggle->click();

            QTimer::singleShot(0, &window, &QWidget::close);
            QCOMPARE(QApplication::exec(), 0);
            QVERIFY(layout.value("splitter").toByteArray().isEmpty());
            QVERIFY(!layout.value("geometry").toByteArray().isEmpty());
            QVERIFY(layout.value("meetingsCollapsed").toBool());
            QCOMPARE(layout.value("meetingColumnWidth").toInt(), savedMeetingsWidth);
            QCOMPARE(layout.value("collapsedDividerWidth").toInt(), columns->handleWidth());
        }
        QVERIFY(formerView.isNull());
        settings.theme = UiTheme::Light;
        MeetingHandlerWindow reopened(settings, layout);
        QVERIFY(reopened.captionsReady());
        auto* workspace = reopened.findChild<QWidget*>("workspace");
        QVERIFY(workspace);
        showWithPingFixture(reopened);
        QVERIFY(QTest::qWaitForWindowExposed(&reopened));
        verifyColumnsFit(workspace);
        auto* controller = workspace->findChild<MeetingControllerPane*>();
        auto* columns = workspace->findChild<QSplitter*>("workspaceColumns");
        QVERIFY(controller->meetingsCollapsed());
        QCOMPARE(columns->sizes(), savedCollapsedWidths);
        controller->setMeetingsCollapsed(false);
        QTRY_COMPARE(controller->width(), savedMeetingsWidth);
        QCOMPARE(workspace->findChild<CaptionView*>()->viewport()->grab(QRect(0, 0, 8, 8)).toImage().pixelColor(1, 1),
                 QColor(Qt::white));
        const QSize normalWindow = reopened.size();
        const auto normalWidths = columns->sizes();
        reopened.showMaximized();
        QTRY_VERIFY(reopened.isMaximized());
        QCoreApplication::processEvents();
        verifyColumnsFit(workspace);
        const QSize maximizedWindow = reopened.size();
        const auto maximizedWidths = columns->sizes();
        controller->setMeetingsCollapsed(true);
        QCOMPARE(reopened.size(), maximizedWindow);
        verifyMeetingsDivider(columns);
        QCOMPARE(columns->sizes(), QList<int>({columns->width() - columns->handleWidth() - maximizedWidths.last(),
                                               0, maximizedWidths.last()}));
        controller->setMeetingsCollapsed(false);
        QCOMPARE(columns->sizes(), maximizedWidths);
        controller->setMeetingsCollapsed(true);
        reopened.showNormal();
        QTRY_COMPARE(reopened.size(), QSize(AppLauncher::railWidth + normalWidths.first() + columns->handleWidth() + normalWidths.last(), normalWindow.height()));
        QCOMPARE(columns->sizes(), QList<int>({normalWidths.first(), 0, normalWidths.last()}));
        controller->setMeetingsCollapsed(false);
        QCOMPARE(reopened.size(), normalWindow);
        QCOMPARE(columns->sizes(), normalWidths);
    }
};

int main(int argc, char** argv) {
    const QByteArrayView fixture = argc == 2 ? argv[1] : "";
    if (fixture == "--ping-healthy-fixture" || fixture == "--ping-stream-fixture") {
        const HANDLE pipe = ::GetStdHandle(STD_OUTPUT_HANDLE);
        const auto chunks = fixture == "--ping-healthy-fixture" ? QList<QByteArrayView>{
            "Pinging google.com [192.0.2.1] with 32 bytes of data:\r\n"
            "Reply from 192.0.2.1: bytes=32 time=17ms TTL=117\r\n"
        } : QList<QByteArrayView>{
            "\r\nPinging google.com [192.0.2.1] with 32 bytes of data:\r\n"
            "Request timed out.\r\nReply from 192.0.2.1: byt",
            "es=32 time=17ms TTL=117\r\n",
            "Reply from 192.0.2.1: bytes=32 time<1ms TTL=128\r\n"
            "Antwort von 192.0.2.1: Bytes=64 Zeit=23 ms TTL=59\r\n",
            "Reply from 2001:db8::1: time=9ms \r\n"
            "Reply from 192.0.2.2: Destination host unreachable.\r\n"
            "\r\nPing statistics for 192.0.2.1:\r\n"
            "    Packets: Sent = 6, Received = 4, Lost = 2 (33% loss),\r\n"
            "Approximate round trip times in milli-seconds:\r\n"
            "    Minimum = 0ms, Maximum = 23ms, Average = 12ms\r\n"
        };
        for (const auto chunk : chunks) {
            DWORD written = 0;
            if (!::WriteFile(pipe, chunk.data(), static_cast<DWORD>(chunk.size()), &written, nullptr)) return 1;
            ::Sleep(75);
        }
        ::Sleep(7500); // Keep the child alive so the test can stop it through the sidebar.
        return 0;
    }
    if (FAILED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    int result;
    {
        QApplication app(argc, argv);
        WorkspaceTests tests;
        result = QTest::qExec(&tests, argc, argv);
    }
    ::CoUninitialize();
    return result;
}
#include "WorkspaceTests.moc"
