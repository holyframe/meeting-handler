#pragma once

#include <string_view>

#include "CaptionSource.h"

// Pure window-identification rules kept separate from the UI Automation code
// so the source preference can be verified without requiring live caption
// windows to be open.
namespace caption_source_detail {

inline bool IsWindowForChoice(CaptionSourceChoice choice, std::wstring_view processImage,
                              std::wstring_view lowerWindowTitle) {
    switch (choice) {
        case CaptionSourceChoice::WindowsLiveCaptions:
            return processImage == L"livecaptions.exe";

        case CaptionSourceChoice::Chrome:
            return processImage == L"chrome.exe" &&
                   (lowerWindowTitle == L"live caption" || lowerWindowTitle == L"live captions");
    }
    return false;
}

inline bool IsChromeBubble(std::wstring_view windowClass, LONG_PTR style, LONG_PTR extended,
                           bool browserControls, bool addressedDocument) {
    return windowClass.starts_with(L"Chrome_WidgetWin_") &&
           ((style & WS_POPUP) || (extended & (WS_EX_TOOLWINDOW | WS_EX_TOPMOST))) &&
           !browserControls && !addressedDocument;
}

}  // namespace caption_source_detail
