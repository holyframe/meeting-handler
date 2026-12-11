#pragma once

#include <QJsonArray>
#include <QString>
#include <windows.h>

class ChromeWindowEnumerator
{
public:
    static QJsonArray enumerateVisibleChromeWindows(DWORD processId = 0);
    static QString windowHandleToString(quintptr hwnd);
    static QString windowProfile(HWND window);
};
