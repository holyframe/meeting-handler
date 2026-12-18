#include "AppLauncher.h"
#include "AppTheme.h"
#include "windows/WindowActivation.h"
#include <dwmapi.h>

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>

namespace {
constexpr wchar_t presentationProperty[] = L"MeetingHandler.LauncherPresentation";
constexpr UINT stackFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;

bool topmost(HWND hwnd) {
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

bool competingWindow(HWND hwnd, HMONITOR monitor) {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || GetWindow(hwnd, GW_OWNER) ||
        MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) != monitor ||
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return false;
    wchar_t name[64]{};
    GetClassNameW(hwnd, name, 64);
    if (hwnd == GetShellWindow() || !wcscmp(name, L"Shell_TrayWnd") ||
        !wcscmp(name, L"Shell_SecondaryTrayWnd") || !wcscmp(name, L"WorkerW")) return false;
    DWORD cloaked = 0;
    return FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked;
}

// Extract icons only for rows the user actually sees in the application picker.
class ApplicationItem final : public QListWidgetItem {
public:
    explicit ApplicationItem(const LauncherApp& app) : QListWidgetItem(app.name), app_(app) {}
    QVariant data(int role) const override {
        if (role != Qt::DecorationRole) return QListWidgetItem::data(role);
        if (!loaded_) {
            icon_ = app_.icon();
            loaded_ = true;
        }
        return icon_;
    }
private:
    LauncherApp app_;
    mutable QIcon icon_;
    mutable bool loaded_ = false;
};

class PinDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void initStyleOption(QStyleOptionViewItem* option, const QModelIndex& index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        option->decorationPosition = QStyleOptionViewItem::Top;
        option->decorationAlignment = Qt::AlignCenter;
    }
};
}

AppLauncher::AppLauncher(QSettings& settings, QWidget* parent)
    : QWidget(parent), settings_(settings), pins_(new QListWidget(this)) {
    setObjectName("appLauncher");
    presentationTimer_.setInterval(250);
    connect(&presentationTimer_, &QTimer::timeout, this, &AppLauncher::maintainPresentation);
    setFixedWidth(railWidth);
    setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, app_theme::headerVerticalMargin, 1, 0);
    layout->setSpacing(app_theme::headerVerticalMargin);
    auto* add = app_theme::toolbarIconButton(this);
    add->setObjectName("pinApplication");
    add->setText(QChar(0xE710));
    add->setToolTip(tr("Pin an application"));
    add->setAccessibleName(add->toolTip());
    connect(add, &QToolButton::clicked, this, &AppLauncher::chooseApp);
    layout->addWidget(add, 0, Qt::AlignHCenter);

    pins_->setObjectName("pinnedApplications");
    pins_->setAccessibleName(tr("Pinned applications"));
    pins_->setItemDelegate(new PinDelegate(pins_));
    pins_->setIconSize({28, 28});
    pins_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    pins_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pins_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    pins_->setDragDropMode(QAbstractItemView::InternalMove);
    pins_->setDefaultDropAction(Qt::MoveAction);
    pins_->setContextMenuPolicy(Qt::CustomContextMenu);
    pins_->viewport()->setCursor(Qt::PointingHandCursor);
    layout->addWidget(pins_, 1);

    const auto saved = settings_.value("launcher/pins").toStringList();
    QList<LauncherApp> installed;
    if (std::any_of(saved.begin(), saved.end(), [](const QString& id) { return id.startsWith("app:"); }))
        installed = LauncherApp::installed();
    for (const auto& id : saved) {
        LauncherApp app;
        if (id.startsWith("exe:")) app = LauncherApp::fromExecutable(id.mid(4));
        else if (id.startsWith("app:")) {
            for (const auto& entry : installed) if (entry.id == id) { app = entry; break; }
        } else continue;
        if (app.id.isEmpty()) {
            app.id = id;
            app.name = tr("%1 (unavailable)").arg(id.mid(4));
        }
        pin(app);
    }

    connect(pins_->model(), &QAbstractItemModel::rowsMoved, this, [this] { save(); });
    connect(pins_, &QListWidget::itemClicked, this, [this](auto* item) { open(item); });
    for (auto key : {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space}) {
        auto* shortcut = new QShortcut(QKeySequence(key), pins_);
        shortcut->setContext(Qt::WidgetShortcut);
        connect(shortcut, &QShortcut::activated, this, [this] { open(pins_->currentItem()); });
    }
    connect(pins_, &QListWidget::customContextMenuRequested, this, [this](QPoint point) {
        const QPersistentModelIndex pin = pins_->indexAt(point);
        if (!pin.isValid()) return;
        auto* menu = new QMenu(this);
        menu->setObjectName("pinOptions");
        menu->setAttribute(Qt::WA_DeleteOnClose);
        menu->addAction(tr("Open new window"), this, [this, pin] {
            if (pin.isValid()) open(pins_->item(pin.row()), true);
        });
        menu->addAction(tr("Unpin"), this, [this, pin] {
            if (!pin.isValid()) return;
            const auto id = pin.data(Qt::UserRole).toString();
            if (presentedId_ == id) {
                releasePresentation();
                presentedId_.clear();
            }
            if (pending_ && pendingId_ == id) {
                pending_->stop();
                pending_->deleteLater();
                pending_ = nullptr;
            }
            apps_.remove(id);
            delete pins_->takeItem(pin.row());
            save();
        });
        menu->popup(pins_->viewport()->mapToGlobal(point));
    });
}

void AppLauncher::pin(const LauncherApp& app) {
    if (apps_.contains(app.id)) return;
    apps_.insert(app.id, app);
    auto* item = new QListWidgetItem;
    const auto icon = app.icon();
    item->setIcon(icon.isNull() ? style()->standardIcon(QStyle::SP_ComputerIcon) : icon);
    item->setSizeHint({railWidth - 1, 42});
    item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
    item->setToolTip(app.name);
    item->setData(Qt::AccessibleTextRole, app.name);
    item->setData(Qt::UserRole, app.id);
    pins_->addItem(item);
}

void AppLauncher::save() {
    QStringList ids;
    for (int row = 0; row < pins_->count(); ++row)
        ids << pins_->item(row)->data(Qt::UserRole).toString();
    settings_.setValue("launcher/pins", ids);
    settings_.sync();
    if (settings_.status() != QSettings::NoError) notice(tr("Could not save pinned applications."));
}

void AppLauncher::chooseApp() {
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Pin an application"));
    dialog.resize(410, 490);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new QLineEdit(&dialog);
    search->setPlaceholderText(tr("Search installed applications"));
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto* list = new QListWidget(&dialog);
    list->setObjectName("installedApplications");
    list->setUniformItemSizes(true);
    list->setIconSize({24, 24});
    list->viewport()->setCursor(Qt::PointingHandCursor);
    layout->addWidget(list);
    const auto catalog = LauncherApp::installed();
    for (const auto& app : catalog) {
        auto* item = new ApplicationItem(app);
        if (apps_.contains(app.id)) {
            item->setText(tr("%1 (pinned)").arg(app.name));
            item->setFlags(Qt::NoItemFlags);
        }
        list->addItem(item);
    }
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* browse = buttons->addButton(tr("Browse…"), QDialogButtonBox::ActionRole);
    auto* accept = buttons->addButton(tr("Pin"), QDialogButtonBox::AcceptRole);
    accept->setDefault(true);
    accept->setEnabled(false);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(list, &QListWidget::itemActivated, &dialog, &QDialog::accept);
    connect(list, &QListWidget::currentRowChanged, &dialog, [=](int row) {
        accept->setEnabled(row >= 0 && list->item(row)->flags().testFlag(Qt::ItemIsEnabled));
    });
    const auto filter = [list](const QString& query) {
        int first = -1;
        for (int i = 0; i < list->count(); ++i) {
            auto* item = list->item(i);
            item->setHidden(!item->text().contains(query.trimmed(), Qt::CaseInsensitive));
            if (first < 0 && !item->isHidden() && item->flags().testFlag(Qt::ItemIsEnabled)) first = i;
        }
        list->setCurrentRow(first);
    };
    connect(search, &QLineEdit::textChanged, &dialog, filter);
    filter({});
    LauncherApp selected;
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, tr("Choose an application"), {}, tr("Applications (*.exe)"));
        if (path.isEmpty()) return;
        selected = LauncherApp::fromExecutable(path);
        if (selected.id.isEmpty()) {
            QToolTip::showText(browse->mapToGlobal(QPoint()), tr("Choose another local application."), browse);
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted) return;
    if (selected.id.isEmpty()) selected = catalog.value(list->currentRow());
    if (selected.id.isEmpty() || apps_.contains(selected.id)) return;
    pin(selected);
    pins_->scrollToBottom();
    save();
}

void AppLauncher::notice(const QString& message) {
    QToolTip::showText(mapToGlobal(QPoint(width(), app_theme::paneHeaderHeight)), message, this);
}

AppLauncher::~AppLauncher() {
    releasePresentation();
}

void AppLauncher::releasePresentation() {
    presentationTimer_.stop();
    if (!ownerHandle_) return;
    if (GetPropW(presented_.handle, presentationProperty) == this) {
        if (!appWasTopmost_)
            SetWindowPos(presented_.handle, HWND_NOTOPMOST, 0, 0, 0, 0, stackFlags | SWP_ASYNCWINDOWPOS);
        RemovePropW(presented_.handle, presentationProperty);
    }
    if (!ownerWasTopmost_ && IsWindow(ownerHandle_))
        SetWindowPos(ownerHandle_, HWND_NOTOPMOST, 0, 0, 0, 0, stackFlags);
    ownerHandle_ = nullptr;
}

void AppLauncher::maintainPresentation() {
    const HWND target = presented_.handle;
    if (!presented_.valid() || IsIconic(target) || GetPropW(target, presentationProperty) != this) {
        releasePresentation();
        return;
    }
    const auto monitor = MonitorFromWindow(ownerHandle_, MONITOR_DEFAULTTONEAREST);
    if (!IsIconic(ownerHandle_) && MonitorFromWindow(target, MONITOR_DEFAULTTONEAREST) != monitor &&
        !LauncherApp::place(presented_, ownerHandle_)) {
        releasePresentation();
        notice(tr("Make room beside Meeting Handler to show the application on this monitor."));
        return;
    }
    bool ownerAbove = false;
    bool competitorAbove = false;
    for (HWND w = GetWindow(target, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == ownerHandle_) ownerAbove = true;
        else if (topmost(w) && competingWindow(w, monitor)) { competitorAbove = true; break; }
    }
    if (ownerAbove && !competitorAbove && topmost(target) && topmost(ownerHandle_)) return;
    if (!topmost(target)) SetWindowPos(target, HWND_TOPMOST, 0, 0, 0, 0, stackFlags | SWP_ASYNCWINDOWPOS);
    SetWindowPos(ownerHandle_, HWND_TOPMOST, 0, 0, 0, 0, stackFlags);
    SetWindowPos(target, ownerHandle_, 0, 0, 0, 0, stackFlags | SWP_ASYNCWINDOWPOS);
}

void AppLauncher::showWindow(const QString& appId, const LauncherWindow& target) {
    const auto owner = reinterpret_cast<HWND>(window()->winId());
    if (!LauncherApp::place(target, owner) || !window_activation::bringToFront(target.handle))
        return notice(tr("Could not show the application next to Meeting Handler."));
    releasePresentation();
    if (!SetPropW(target.handle, presentationProperty, this))
        return notice(tr("Windows could not keep this application on top."));
    ownerHandle_ = owner;
    presented_ = target;
    presentedId_ = appId;
    ownerWasTopmost_ = topmost(owner);
    appWasTopmost_ = topmost(target.handle);
    maintainPresentation();
    if (ownerHandle_) presentationTimer_.start();
}

void AppLauncher::open(QListWidgetItem* item, bool newWindow) {
    if (!item) return;
    const auto app = apps_.value(item->data(Qt::UserRole).toString());
    if (pending_) {
        if (!newWindow && pendingId_ == app.id) {
            minimizeOnLaunch_ = !minimizeOnLaunch_;
            return;
        }
        pending_->stop();
        pending_->deleteLater();
        pending_ = nullptr;
    }
    const auto owner = reinterpret_cast<HWND>(window()->winId());
    const auto before = app.windows();
    if (!newWindow && app.id == presentedId_ && before.contains(presented_)) {
        if (!IsIconic(presented_.handle)) {
            if (ShowWindowAsync(presented_.handle, SW_MINIMIZE)) releasePresentation();
            else notice(tr("Windows could not minimize this application."));
            return;
        }
        return showWindow(app.id, presented_);
    }
    if (!LauncherApp::hasPlacementSpace(owner))
        return notice(tr("Move or resize Meeting Handler to make room for the application."));
    if (!newWindow && !before.isEmpty()) {
        if (before.size() == 1) return showWindow(app.id, before.first());
        auto* windows = new QMenu(this);
        windows->setObjectName("launcherWindows");
        windows->setAttribute(Qt::WA_DeleteOnClose);
        for (const auto& target : before) {
            auto title = target.title.isEmpty() ? app.name : target.title;
            windows->addAction(title.replace("&", "&&"), this, [this, id = app.id, target] { showWindow(id, target); });
        }
        const auto pos = pins_->viewport()->mapToGlobal(pins_->visualItemRect(item).topRight());
        windows->popup(pos);
        return;
    }
    DWORD launched = 0;
    const auto previousForeground = GetForegroundWindow();
    LASTINPUTINFO input{sizeof(input)};
    GetLastInputInfo(&input);
    if (!app.launch(owner, launched)) {
        notice(tr("Could not open %1. Check that it is still installed.").arg(app.name));
        return;
    }
    // A shell activation may create a new process, hand off to an existing
    // instance, or reuse a single window. Never move an unrelated foreground app.
    pending_ = new QTimer(this);
    pendingId_ = app.id;
    minimizeOnLaunch_ = false;
    connect(pending_, &QTimer::timeout, this, [this, app, launched, before, owner, previousForeground, input, attempts = 0]() mutable {
        const auto windows = app.windows(launched);
        const HWND foreground = GetForegroundWindow();
        const LauncherWindow* candidate = nullptr;
        for (const auto& target : windows) {
            if (!before.contains(target) && (!candidate || target.handle == foreground)) candidate = &target;
        }
        if (!candidate && ++attempts >= 8) {
            for (const auto& target : windows) if (target.handle == foreground) candidate = &target;
        }
        if (!candidate && attempts < 60) return;
        pending_->stop();
        pending_->deleteLater();
        pending_ = nullptr;
        if (!candidate) return notice(tr("No window was found for %1.").arg(app.name));
        if (minimizeOnLaunch_) {
            releasePresentation();
            presented_ = *candidate;
            presentedId_ = app.id;
            ShowWindowAsync(candidate->handle, SW_MINIMIZE);
            return;
        }
        // Windows may leave the original foreground window in place on launch.
        // Honor an intervening switch to another window while the app started.
        LASTINPUTINFO now{sizeof(now)};
        const bool noNewInput = GetLastInputInfo(&now) && input.dwTime == now.dwTime;
        if (noNewInput || !foreground || foreground == previousForeground || foreground == owner || foreground == candidate->handle)
            showWindow(app.id, *candidate);
    });
    pending_->start(200);
}
