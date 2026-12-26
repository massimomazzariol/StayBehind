#include "events.h"
#include <algorithm>

namespace fg {

static const size_t kStampLen = 25;    // "2026-12-26 16:39:57.644  ", see LogWrite
static const ULONGLONG kTicks = 10000; // FILETIME units in a millisecond

static bool Starts(const std::wstring& s, const wchar_t* with) { return !s.compare(0, wcslen(with), with); }

static bool Stamp(const std::wstring& line, ULONGLONG& t)
{
    SYSTEMTIME s{}; FILETIME f{};
    if (swscanf_s(line.c_str(), L"%4hu-%2hu-%2hu %2hu:%2hu:%2hu.%3hu", &s.wYear, &s.wMonth, &s.wDay, &s.wHour, &s.wMinute,
                  &s.wSecond, &s.wMilliseconds) != 7 || !SystemTimeToFileTime(&s, &f)) return false;
    t = (ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime;
    return true;
}

// <exe> "<title>" [<class>]<after>...  A title can hold quotes and brackets too, so its end is looked for from <after> back
static bool Window(const std::wstring& s, size_t from, size_t after, LogEvent& e, std::wstring& cls)
{
    if (after == std::wstring::npos) return false;
    const size_t name = s.find(L" \"", from), end = s.rfind(L"\" [", after);
    if (name == std::wstring::npos || end == std::wstring::npos || end < name + 2) return false;
    e.exe = s.substr(from, name - from);
    e.title = s.substr(name + 2, end - name - 2);
    cls = s.substr(end + 3, after - end - 3);
    return true;
}

bool ParseEvent(const std::wstring& line, LogEvent& e)
{
    if (line.size() <= kStampLen) return false;
    const std::wstring s = line.substr(kStampLen);
    e = {};
    std::wstring cls;
    static const wchar_t accept[] = L"ACCEPT ", why[] = L"] (", hwnd[] = L") hwnd=";
    static const wchar_t prevented[] = L"PREVENTED #", behind[] = L"]: opened behind \"", flashing[] = L"\", flashing";
    static const wchar_t intrusion[] = L"INTRUSION #", back[] = L"] -> focus back to \"";
    static const struct { const wchar_t* text; LogEvent::Kind kind; } plain[] = {
        { L"=== agent started", LogEvent::On }, { L"=== agent stopping", LogEvent::Off },
        { L"config (PAUSE):", LogEvent::Paused }, { L"config (RESUME):", LogEvent::Resumed },
        { L"always let through: + ", LogEvent::LetOn }, { L"always let through: - ", LogEvent::LetOff } };
    if (Starts(s, accept)) {
        const size_t end = s.rfind(hwnd), open = end == std::wstring::npos ? end : s.rfind(why, end);
        if (!Window(s, wcslen(accept), open, e, cls)) return false;
        e.why = s.substr(open + wcslen(why), end - open - wcslen(why));
        if (e.why == L"Windows shell") return false;   // taskbar, Start: a step on the way, not a program
    }
    else if (Starts(s, prevented) || Starts(s, intrusion)) {
        const bool kept = s[0] == L'P';
        const wchar_t* mid = kept ? behind : back;
        const size_t from = s.find(L' ', wcslen(kept ? prevented : intrusion)), after = s.find(mid);
        if (from == std::wstring::npos || !Window(s, from + 1, after, e, cls)) return false;
        e.why = s.substr(after + wcslen(mid));
        const size_t end = kept ? e.why.rfind(flashing) : e.why.rfind(L'"');
        if (end != std::wstring::npos) e.why.resize(end);
        e.kind = kept ? LogEvent::Behind : cls == kConsentClass || Lower(e.exe) == L"consent.exe" ? LogEvent::Prompt : LogEvent::SentBack;
    }
    else {
        auto it = std::find_if(std::begin(plain), std::end(plain), [&](auto& p) { return Starts(s, p.text); });
        if (it == std::end(plain)) return false;
        e.kind = it->kind;
        if (e.kind == LogEvent::LetOn || e.kind == LogEvent::LetOff) e.exe = FileOf(s);
    }
    if (!Stamp(line, e.first)) return false;
    e.last = e.first;
    return true;
}

void EventLog::Add(const std::wstring& path, ULONGLONG from)
{
    // shares everything: the agent must be able to write and rename it meanwhile
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    std::string bytes;
    LARGE_INTEGER size{}, at{}; at.QuadPart = (LONGLONG)from;
    if (GetFileSizeEx(f, &size) && size.QuadPart > at.QuadPart && SetFilePointerEx(f, at, nullptr, FILE_BEGIN)) {
        bytes.resize((size_t)(size.QuadPart - at.QuadPart));
        DWORD n = 0;
        if (!ReadFile(f, bytes.data(), (DWORD)bytes.size(), &n, nullptr)) n = 0;   // a log is 2 MB, see kLogMax
        bytes.resize(n);
    }
    CloseHandle(f);
    bytes.resize(bytes.rfind('\n') + 1);   // a line still being written waits for the next call (npos + 1 = 0)
    read_ = from + bytes.size();
    std::wstring text((size_t)MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), (int)bytes.size(), text.data(), (int)text.size());
    for (size_t a = !text.empty() && text[0] == 0xFEFF, b; (b = text.find(L'\n', a)) != std::wstring::npos; a = b + 1) {
        LogEvent e;
        if (!ParseEvent(text.substr(a, b - a - (b > a && text[b - 1] == L'\r')), e)) continue;
        bool same = false;
        for (auto it = events.rbegin(); it != events.rend() && it->last <= e.last && e.last - it->last <= kSameTryMs * kTicks; ++it)
            if (e.Try() && it->kind == e.kind && it->exe == e.exe) {
                it->last = e.last; ++it->count; it->title = e.title; it->why = e.why;
                same = true;
                break;
            }
        if (!same) events.push_back(std::move(e));
    }
}

void EventLog::Update()
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    const ULONGLONG size = GetFileAttributesExW(file_.c_str(), GetFileExInfoStandard, &a) ? (ULONGLONG)a.nFileSizeHigh << 32 | a.nFileSizeLow : 0;
    if (!read_ || size < read_) {   // first time, or a new file was started
        events.clear();
        for (int i = kLogKeep; i > 0; --i) Add(file_ + L"." + std::to_wstring(i), 0);
        read_ = 0;
    }
    Add(file_, read_);
}

}  // namespace fg
