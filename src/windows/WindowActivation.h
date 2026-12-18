#pragma once
#include <QString>
#include <windows.h>

namespace window_activation {
QString applicationId(HWND window);
bool isForeground(HWND window);
bool restore(HWND window);
bool bringToFront(HWND window);
}
