#pragma once
#include <windows.h>

namespace window_activation {
bool isForeground(HWND window);
bool restore(HWND window);
bool bringToFront(HWND window);
}
