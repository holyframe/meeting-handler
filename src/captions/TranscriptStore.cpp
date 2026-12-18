#include "TranscriptStore.h"

#include "Util.h"
#include <algorithm>

namespace {
bool writeAll(HANDLE file, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD written = 0;
        const DWORD count = static_cast<DWORD>(std::min<size_t>(bytes.size(), MAXDWORD));
        if (!::WriteFile(file, bytes.data(), count, &written, nullptr) || written == 0) return false;
        bytes.remove_prefix(written);
    }
    return true;
}
}

TranscriptStore::~TranscriptStore() { Close(); }

bool TranscriptStore::Open(const std::wstring& path) {
    if (!Close()) return false;

    m_file = ::CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_file == INVALID_HANDLE_VALUE) return false;

    m_path = path;

    LARGE_INTEGER size{};
    if (!::GetFileSizeEx(m_file, &size) || (size.QuadPart == 0 && !writeAll(m_file, "\xef\xbb\xbf"))) {
        Close();
        return false;
    }
    const bool isNew = size.QuadPart == 0;

    SYSTEMTIME now{};
    ::GetLocalTime(&now);
    wchar_t header[128];
    ::swprintf_s(header, L"%s----- session %04u-%02u-%02u %02u:%02u:%02u -----\r\n",
                 isNew ? L"" : L"\r\n", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute,
                 now.wSecond);
    if (WriteUtf8(header)) return true;
    Close();
    return false;
}

bool TranscriptStore::Close() {
    if (!IsOpen()) return true;
    const bool flushed = ::FlushFileBuffers(m_file) != FALSE;
    const bool closed = ::CloseHandle(m_file) != FALSE;
    m_file = INVALID_HANDLE_VALUE;
    m_path.clear();
    return flushed && closed;
}

bool TranscriptStore::AppendLines(const std::vector<std::wstring>& lines, size_t begin, size_t end) {
    if (!IsOpen() || begin > end || end > lines.size()) return false;

    std::wstring batch;
    for (size_t i = begin; i < end; ++i) {
        batch += lines[i];
        batch += L"\r\n";
    }
    return WriteUtf8(batch);
}

bool TranscriptStore::WriteUtf8(std::wstring_view text) {
    if (text.empty()) return true;
    const std::string utf8 = util::ToUtf8(text);
    return !utf8.empty() && writeAll(m_file, utf8) && ::FlushFileBuffers(m_file);
}
