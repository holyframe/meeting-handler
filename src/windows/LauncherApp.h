#pragma once

#include <QIcon>
#include <QList>
#include <QString>
#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

struct LauncherWindow {
    HWND handle = nullptr;
    DWORD process = 0;
    QString title;
    bool valid() const;
    bool operator==(const LauncherWindow& other) const {
        return handle == other.handle && process == other.process;
    }
};

class LauncherApp {
public:
    static QList<LauncherApp> installed();
    static LauncherApp fromExecutable(const QString& path);

    QString id;
    QString name;
    QIcon icon() const;
    QList<LauncherWindow> windows(DWORD launchedProcess = 0) const;
    bool launch(HWND owner, DWORD& process) const;
    static bool hasPlacementSpace(HWND owner);
    static bool place(const LauncherWindow& target, HWND owner);

private:
    QString executable;
    QString appId;
    Microsoft::WRL::ComPtr<IShellItem> item;
};
