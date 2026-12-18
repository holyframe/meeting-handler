#include "LauncherApp.h"
#include "WindowActivation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QImage>
#include <QSet>
#include <algorithm>
#include <appmodel.h>
#include <dwmapi.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>

using Microsoft::WRL::ComPtr;

namespace {
QRect rectangle(const RECT& r) {
    return {r.left, r.top, r.right - r.left, r.bottom - r.top};
}

QRect visibleFrame(HWND hwnd) {
    RECT r{};
    if ((FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r))) ||
         IsRectEmpty(&r)) && !GetWindowRect(hwnd, &r)) return {};
    return rectangle(r);
}

QRect workArea(HWND owner) {
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return {};
    return rectangle(monitor.rcWork);
}

QRect adjacentPlacement(const QRect& owner, const QRect& work, QSize size, QSize minimum) {
    QRect spaces[] = {work, work, work, work};
    spaces[0].setBottom(std::min(work.bottom(), owner.top() - 1));
    spaces[1].setRight(std::min(work.right(), owner.left() - 1));
    spaces[2].setLeft(std::max(work.left(), owner.right() + 1));
    spaces[3].setTop(std::max(work.top(), owner.bottom() + 1));
    QRect best;
    int bestDistance = 0;
    for (int side = 0; side < 4; ++side) {
        const QRect space = spaces[side];
        const QSize fit = size.boundedTo(space.size());
        if (fit.width() < minimum.width() || fit.height() < minimum.height()) continue;
        QRect candidate(QPoint(), fit);
        candidate.moveCenter(owner.center());
        candidate.moveLeft(std::clamp(candidate.left(), space.left(), space.right() - fit.width() + 1));
        candidate.moveTop(std::clamp(candidate.top(), space.top(), space.bottom() - fit.height() + 1));
        if (side == 0 && fit == size) return candidate;
        const int distance = (candidate.center() - owner.center()).manhattanLength();
        const auto area = [](const QRect& r) { return qint64(r.width()) * r.height(); };
        if (best.isEmpty() || area(candidate) > area(best) ||
            (area(candidate) == area(best) && distance < bestDistance)) {
            best = candidate;
            bestDistance = distance;
        }
    }
    return best;
}

QString takeString(PWSTR text) {
    const auto value = QString::fromWCharArray(text);
    CoTaskMemFree(text);
    return value;
}

QString displayName(IShellItem* item, SIGDN kind) {
    PWSTR text = nullptr;
    return SUCCEEDED(item->GetDisplayName(kind, &text)) ? takeString(text) : QString();
}

QString property(IShellItem2* item, REFPROPERTYKEY key) {
    PWSTR text = nullptr;
    return item && SUCCEEDED(item->GetString(key, &text)) ? takeString(text) : QString();
}

bool samePath(const QString& left, const QString& right) {
    return !left.isEmpty() && left.compare(right, Qt::CaseInsensitive) == 0;
}

bool eligible(HWND hwnd, DWORD& pid) {
    if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) return false;
    wchar_t name[64]{};
    GetClassNameW(hwnd, name, int(std::size(name)));
    for (const auto* shell : {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW"})
        if (!wcscmp(name, shell)) return false;
    DWORD cloaked = 0;
    return IsWindowVisible(hwnd) && GetWindowThreadProcessId(hwnd, &pid) &&
           pid != GetCurrentProcessId() && !GetWindow(hwnd, GW_OWNER) &&
           !(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) &&
           (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) || !cloaked);
}

bool matches(HWND hwnd, DWORD pid, const QString& executable, const QString& appId) {
    if (!appId.isEmpty() && window_activation::applicationId(hwnd) == appId) return true;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    bool match = false;
    if (!executable.isEmpty()) {
        wchar_t path[32768];
        DWORD size = DWORD(std::size(path));
        if (QueryFullProcessImageNameW(process, 0, path, &size))
            match = samePath(executable, QDir::fromNativeSeparators(QString::fromWCharArray(path, size)));
    }
    if (!match && !appId.isEmpty()) {
        wchar_t id[APPLICATION_USER_MODEL_ID_MAX_LENGTH + 1];
        UINT32 size = UINT32(std::size(id));
        match = GetApplicationUserModelId(process, &size, id) == ERROR_SUCCESS &&
                appId == QString::fromWCharArray(id);
    }
    CloseHandle(process);
    return match;
}
}

bool LauncherWindow::valid() const {
    DWORD pid = 0;
    return eligible(handle, pid) && pid == process;
}

QList<LauncherApp> LauncherApp::installed() {
    QList<LauncherApp> apps;
    ComPtr<IShellItem> folder;
    ComPtr<IEnumShellItems> items;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr,
                                     IID_PPV_ARGS(folder.GetAddressOf()))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(items.GetAddressOf()))))
        return apps;

    QSet<QString> seen;
    ComPtr<IShellItem> item;
    while (items->Next(1, item.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
        LauncherApp app;
        ComPtr<IShellItem2> info;
        item.As(&info);
        app.name = displayName(item.Get(), SIGDN_NORMALDISPLAY);
        app.appId = property(info.Get(), PKEY_AppUserModel_ID);
        const auto key = app.appId.isEmpty() ? displayName(item.Get(), SIGDN_PARENTRELATIVEPARSING) : app.appId;
        if (key.isEmpty() || app.name.isEmpty() || seen.contains(key)) continue;
        auto path = property(info.Get(), PKEY_Link_TargetParsingPath);
        if (path.isEmpty()) path = displayName(item.Get(), SIGDN_FILESYSPATH);
        if (path.endsWith(".exe", Qt::CaseInsensitive)) app.executable = QDir::fromNativeSeparators(path);
        if (samePath(app.executable, QCoreApplication::applicationFilePath())) continue;
        app.id = "app:" + key;
        app.item = item;
        seen.insert(key);
        apps.append(std::move(app));
    }
    std::sort(apps.begin(), apps.end(), [](const auto& a, const auto& b) {
        return a.name.localeAwareCompare(b.name) < 0;
    });
    return apps;
}

LauncherApp LauncherApp::fromExecutable(const QString& path) {
    LauncherApp app;
    const auto file = QDir::fromNativeSeparators(path);
    if (!file.endsWith(".exe", Qt::CaseInsensitive) || !QDir::isAbsolutePath(file) ||
        file.startsWith("//") || file.contains(QChar::Null)) return {};
    const QFileInfo info(file);
    const auto canonical = info.canonicalFilePath();
    if (!info.isFile() || !canonical.endsWith(".exe", Qt::CaseInsensitive) || canonical.startsWith("//") ||
        samePath(canonical, QCoreApplication::applicationFilePath())) return {};
    app.name = info.completeBaseName();
    app.executable = canonical;
    app.id = "exe:" + canonical;
    return app;
}

namespace {
QImage shellIconImage(HBITMAP bitmap) {
    BITMAP source{};
    if (!GetObjectW(bitmap, sizeof(source), &source)) return {};
    QImage image(source.bmWidth, source.bmHeight, QImage::Format_ARGB32_Premultiplied);
    if (image.isNull()) return {};

    // Request top-down rows explicitly for both bottom-up and top-down shell bitmaps.
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width();
    info.bmiHeader.biHeight = -image.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return {};
    const int rows = GetDIBits(dc, bitmap, 0, image.height(), image.bits(), &info, DIB_RGB_COLORS);
    DeleteDC(dc);
    if (rows != image.height()) return {};
    if (source.bmBitsPixel < 32) image.reinterpretAsFormat(QImage::Format_RGB32);
    return image;
}
}

QIcon LauncherApp::icon() const {
    ComPtr<IShellItemImageFactory> factory;
    HBITMAP bitmap = nullptr;
    if (item && SUCCEEDED(item.As(&factory)) &&
        SUCCEEDED(factory->GetImage({48, 48}, SIIGBF_ICONONLY, &bitmap)) && bitmap) {
        const auto image = shellIconImage(bitmap);
        DeleteObject(bitmap);
        if (!image.isNull()) return QIcon(QPixmap::fromImage(image));
    }
    return executable.isEmpty() ? QIcon() : QFileIconProvider().icon(QFileInfo(executable));
}

QList<LauncherWindow> LauncherApp::windows(DWORD launchedProcess) const {
    if (!launchedProcess && executable.isEmpty() && appId.isEmpty()) return {};
    struct Search {
        const LauncherApp& app;
        DWORD launched;
        QList<LauncherWindow> result;
    } search{*this, launchedProcess, {}};
    EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
        auto& s = *reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        if (!eligible(hwnd, pid) || (pid != s.launched && !matches(hwnd, pid, s.app.executable, s.app.appId)))
            return TRUE;
        wchar_t title[512]{};
        GetWindowTextW(hwnd, title, int(std::size(title)));
        s.result.append({hwnd, pid, QString::fromWCharArray(title)});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.result;
}

bool LauncherApp::launch(HWND owner, DWORD& process) const {
    // Only execute an actual AppsFolder item or a validated local executable.
    SHELLEXECUTEINFOW info{sizeof(info)};
    info.hwnd = owner;
    info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    info.nShow = SW_SHOWNORMAL;
    PIDLIST_ABSOLUTE pidl = nullptr;
    const auto path = QDir::toNativeSeparators(executable).toStdWString();
    std::wstring directory;
    if (item) {
        if (FAILED(SHGetIDListFromObject(item.Get(), &pidl))) return false;
        info.fMask |= SEE_MASK_IDLIST;
        info.lpIDList = pidl;
    } else {
        if (executable.isEmpty() || fromExecutable(executable).id != id) return false;
        directory = QDir::toNativeSeparators(QFileInfo(executable).absolutePath()).toStdWString();
        info.lpFile = path.c_str();
        info.lpDirectory = directory.c_str();
    }
    const bool ok = ShellExecuteExW(&info);
    CoTaskMemFree(pidl);
    process = info.hProcess ? GetProcessId(info.hProcess) : 0;
    if (info.hProcess) CloseHandle(info.hProcess);
    return ok;
}

bool LauncherApp::hasPlacementSpace(HWND owner) {
    const QRect frame = visibleFrame(owner), work = workArea(owner);
    return !frame.isEmpty() && !work.isEmpty() && !frame.contains(work);
}

bool LauncherApp::place(const LauncherWindow& target, HWND owner) {
    const auto hwnd = target.handle;
    if (!target.valid() || IsHungAppWindow(hwnd)) return false;
    if (IsIconic(hwnd) || IsZoomed(hwnd)) {
        // A minimized window may have been maximized. Ask for normal bounds
        // directly and let DWM finish restoring its frame before measuring it.
        if (!ShowWindowAsync(hwnd, SW_SHOWNORMAL)) return false;
        const auto deadline = GetTickCount64() + 1200;
        QRect previous;
        int stable = 0;
        do {
            Sleep(20);
            RECT raw{};
            const QRect visible = visibleFrame(hwnd);
            if (IsIconic(hwnd) || IsZoomed(hwnd) || visible.isEmpty() || !GetWindowRect(hwnd, &raw) ||
                !rectangle(raw).contains(visible)) {
                stable = 0;
                continue;
            }
            stable = visible == previous ? stable + 1 : 0;
            previous = visible;
        } while (stable < 4 && GetTickCount64() < deadline);
        if (stable < 4) return false;
    }
    const QRect frame = visibleFrame(owner), work = workArea(owner);
    if (frame.isEmpty() || work.isEmpty()) return false;
    // A move between monitors can change the target's DPI and frame margins.
    for (int pass = 0; pass < 2; ++pass) {
        RECT raw{};
        if (!target.valid() || !GetWindowRect(hwnd, &raw)) return false;
        const QRect current = visibleFrame(hwnd);
        if (current.isEmpty()) return false;
        const QRect outer = rectangle(raw);
        const QSize borders = outer.size() - current.size();
        QRect placement = adjacentPlacement(frame, work, current.size(), current.size());
        if (placement.isEmpty() && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) {
            MINMAXINFO limits{};
            const UINT dpi = GetDpiForWindow(hwnd);
            limits.ptMinTrackSize = {GetSystemMetricsForDpi(SM_CXMINTRACK, dpi), GetSystemMetricsForDpi(SM_CYMINTRACK, dpi)};
            if (SendMessageTimeoutW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits),
                                    SMTO_ABORTIFHUNG | SMTO_BLOCK, 200, nullptr)) {
                const QSize minimum(limits.ptMinTrackSize.x, limits.ptMinTrackSize.y);
                placement = adjacentPlacement(frame, work, current.size(), (minimum - borders).expandedTo(QSize(1, 1)));
            }
        }
        if (placement.isEmpty()) return false;
        if (placement == current) return true;
        const QPoint pos = placement.topLeft() + outer.topLeft() - current.topLeft();
        const QSize size = placement.size() + borders;
        if (!SetWindowPos(hwnd, nullptr, pos.x(), pos.y(), size.width(), size.height(),
                          SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS)) return false;
        const auto deadline = GetTickCount64() + 400;
        do {
            if (visibleFrame(hwnd) == placement) return target.valid();
            Sleep(15);
        } while (GetTickCount64() < deadline);
    }
    return false;
}
