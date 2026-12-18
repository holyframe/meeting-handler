#pragma once

#include "windows/LauncherApp.h"
#include <QHash>
#include <QTimer>
#include <QWidget>

class QListWidget;
class QListWidgetItem;
class QSettings;
class QTimer;

class AppLauncher final : public QWidget {
public:
    static constexpr int railWidth = 46;
    AppLauncher(QSettings& settings, QWidget* parent);
    ~AppLauncher() override;

private:
    void chooseApp();
    void pin(const LauncherApp& app);
    void save();
    void open(QListWidgetItem* item, bool newWindow = false);
    void showWindow(const QString& appId, const LauncherWindow& target);
    void releasePresentation();
    void maintainPresentation();
    void notice(const QString& message);

    QSettings& settings_;
    QListWidget* pins_;
    QHash<QString, LauncherApp> apps_;
    QTimer* pending_ = nullptr;
    QString pendingId_;
    bool minimizeOnLaunch_ = false;
    QString presentedId_;
    LauncherWindow presented_;
    HWND ownerHandle_ = nullptr;
    bool ownerWasTopmost_ = false;
    bool appWasTopmost_ = false;
    QTimer presentationTimer_;
};
