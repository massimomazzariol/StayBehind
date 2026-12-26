#include "common.h"
#include <shlobj.h>
#include <cstdarg>
#include <cstdio>
#include <cwctype>
#include <share.h>

namespace fg {

static const wchar_t* kDefaultGames =
    L"BlackOpsColdWar.exe;cod.exe;EasyAntiCheat.exe;EasyAntiCheat_EOS.exe;BEService.exe;FACEIT.exe";
// kernel anti-cheat drivers: loaded when a protected game starts, before its window (randgrid.sys = Ricochet,
// to be confirmed on this PC with CoD open)
static const wchar_t* kDefaultAnticheat =
    L"randgrid.sys;EasyAntiCheat.sys;EasyAntiCheat_EOS.sys;BEDaisy.sys;vgk.sys;FACEIT.sys;EAAntiCheat.sys";
static const wchar_t* kDefaultLaunchers =
    L"steam.exe;steamwebhelper.exe;steamservice.exe;Battle.net.exe;Agent.exe;EpicGamesLauncher.exe;EADesktop.exe;"
    L"EALauncher.exe;upc.exe;UbisoftConnect.exe";
static const wchar_t* kDefaultRemoteApps =
    L"WindowsSandboxRemoteSession.exe;WindowsSandboxClient.exe;mstsc.exe;msrdc.exe;vmconnect.exe;vmware.exe;vmplayer.exe;"
    L"VirtualBoxVM.exe";

static std::vector<std::wstring> SplitLower(const std::wstring& list)   // "a; B;c" -> {"a","b","c"}
{
    std::vector<std::wstring> out;
    for (size_t a = 0; a <= list.size();) {
        size_t b = list.find(L';', a);
        if (b == std::wstring::npos) b = list.size();
        std::wstring g = list.substr(a, b - a);
        while (!g.empty() && iswspace(g.front())) g.erase(g.begin());
        while (!g.empty() && iswspace(g.back())) g.pop_back();
        if (!g.empty()) out.push_back(Lower(g));
        a = b + 1;
    }
    return out;
}

static std::wstring Join(const std::vector<std::wstring>& v)
{
    std::wstring s;
    for (auto& x : v) s += (s.empty() ? L"" : L";") + x;
    return s;
}

std::wstring DataDir()
{
    std::wstring dir = L"C:\\ProgramData";
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &p))) dir = p;
    CoTaskMemFree(p);
    return dir + L"\\StayBehind";
}
std::wstring ConfigPath() { return DataDir() + L"\\config.ini"; }
std::wstring StatePath() { return DataDir() + L"\\state.ini"; }
std::wstring LogDir() { return DataDir() + L"\\logs"; }

std::wstring Lower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring Read(const wchar_t* key, const wchar_t* def)
{
    std::wstring buf(2048, 0);
    DWORD n;   // size - 1 = cut: a shortened list would then be saved for good
    while ((n = GetPrivateProfileStringW(L"StayBehind", key, def, buf.data(), (DWORD)buf.size(), ConfigPath().c_str())) == buf.size() - 1)
        buf.resize(buf.size() * 2);
    buf.resize(n);
    return buf;
}

Config LoadConfig()
{
    Config c;
    c.strict = Lower(Read(L"policy", L"normal")) == L"strict";
    c.paused = Read(L"paused", L"0") == L"1";
    c.games = SplitLower(Read(L"games", kDefaultGames));
    c.anticheat = SplitLower(Read(L"anticheat_drivers", kDefaultAnticheat));
    c.launchers = SplitLower(Read(L"launchers", kDefaultLaunchers));
    c.remoteApps = SplitLower(Read(L"remote_apps", kDefaultRemoteApps));
    c.pauseApps = SplitLower(Read(L"pause_apps", L""));
    c.allowApps = SplitLower(Read(L"allow_apps", L""));
    c.debug = Read(L"debug", L"0") == L"1";
    c.prevent = Lower(Read(L"prevent", L"on")) != L"off";
    c.labTrustedClass = Read(L"lab_trusted_class", L"");
    return c;
}

void SaveConfig(const Config& c)
{
    const std::wstring games = Join(c.games);
    const std::wstring path = ConfigPath();
    WritePrivateProfileStringW(L"StayBehind", L"policy", c.strict ? L"strict" : L"normal", path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"paused", c.paused ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"debug", c.debug ? L"1" : L"0", path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"games", games.c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"anticheat_drivers", Join(c.anticheat).c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"launchers", Join(c.launchers).c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"remote_apps", Join(c.remoteApps).c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"pause_apps", Join(c.pauseApps).c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"allow_apps", Join(c.allowApps).c_str(), path.c_str());
    WritePrivateProfileStringW(L"StayBehind", L"game_mode", nullptr, path.c_str());   // gone: always fully off while gaming
    WritePrivateProfileStringW(L"StayBehind", L"prevent", c.prevent ? L"on" : L"off", path.c_str());
    if (!c.labTrustedClass.empty())
        WritePrivateProfileStringW(L"StayBehind", L"lab_trusted_class", c.labTrustedClass.c_str(), path.c_str());
}

std::wstring TriesPath() { return LogDir() + L"\\tries.txt"; }

std::vector<Try> LoadTries(const std::wstring& file)   // one per line: id tries reached time path
{
    std::vector<Try> out;
    if (FILE* f = _wfsopen(file.c_str(), L"r, ccs=UTF-8", _SH_DENYNO)) {
        wchar_t line[1024];
        while (fgetws(line, ARRAYSIZE(line), f)) {
            Try t; int at = 0;
            if (swscanf_s(line, L"%u %u %u %llu %n", &t.id, &t.tries, &t.reached, &t.last, &at) != 4 || !at) continue;
            t.path = line + at;
            while (!t.path.empty() && iswspace(t.path.back())) t.path.pop_back();
            if (!t.path.empty()) out.push_back(std::move(t));
        }
        fclose(f);
    }
    return out;
}

void SaveTries(const std::wstring& file, const std::vector<Try>& tries)
{
    const std::wstring tmp = file + L".new";   // the icon never reads half a file
    if (FILE* f = _wfsopen(tmp.c_str(), L"w, ccs=UTF-8", _SH_DENYWR)) {
        for (auto& t : tries) fwprintf(f, L"%u %u %u %llu %s\n", t.id, t.tries, t.reached, t.last, t.path.c_str());
        if (!fclose(f)) MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
}

static const unsigned kSuggestTries = 3, kSuggestPercent = 70;   // fewer tries prove nothing; "nearly always"
bool Suggested(const Try& t) { return t.tries >= kSuggestTries && t.reached * 100 >= t.tries * kSuggestPercent; }

// the caller only queues its line. Twice (live 2026-12-23) the agent stopped for 9 and 21 s with a UAC prompt open, right
// after logging a line: a write that waits must hold up the log alone, never the keyboard
struct LogLine { SYSTEMTIME at; std::wstring text; };
static std::vector<LogLine> g_logQueue;   // under g_logCs
static HANDLE g_logWake, g_logIdle;       // lines to write / all written
static const size_t kLogQueueMax = 4096;  // a disk that never answers: later lines are lost, memory is not
static const ULONGLONG kLogSlowMs = 200;  // a slower write is noted in the log itself
static CRITICAL_SECTION g_logCs;
static std::wstring g_logPath;
// one file per day (or per 2 MB), the last kLogKeep kept as name.log.1 .. name.log.N: at most a week of window titles
// on disk, and at most (kLogKeep + 1) * kLogMax bytes
static const ULONGLONG kLogMax = 2 * 1024 * 1024;

static void LogRotate()   // writer thread only
{
    // the current file first: if another program holds it, nothing moves and the log only grows. Moving the old ones
    // anyway would push them all out, one per logged line
    if (!MoveFileExW(g_logPath.c_str(), (g_logPath + L".0").c_str(), MOVEFILE_REPLACE_EXISTING)) return;
    for (int i = kLogKeep - 1; i >= 0; --i)
        MoveFileExW((g_logPath + L"." + std::to_wstring(i)).c_str(), (g_logPath + L"." + std::to_wstring(i + 1)).c_str(),
                    MOVEFILE_REPLACE_EXISTING);
}

static void LogWrite(const std::vector<LogLine>& lines)
{
    const SYSTEMTIME& st = lines.front().at;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &fa)) {
        ULONGLONG size = ((ULONGLONG)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
        FILETIME local; SYSTEMTIME last{};
        bool day = FileTimeToLocalFileTime(&fa.ftLastWriteTime, &local) && FileTimeToSystemTime(&local, &last) &&
                   (last.wYear != st.wYear || last.wMonth != st.wMonth || last.wDay != st.wDay);
        if (size > kLogMax || (day && size)) LogRotate();
    }
    if (FILE* f = _wfsopen(g_logPath.c_str(), L"a, ccs=UTF-8", _SH_DENYWR)) {
        for (auto& l : lines)
            fwprintf(f, L"%04d-%02d-%02d %02d:%02d:%02d.%03d  %s\n", l.at.wYear, l.at.wMonth, l.at.wDay, l.at.wHour, l.at.wMinute,
                     l.at.wSecond, l.at.wMilliseconds, l.text.c_str());
        fclose(f);
    }
}

static DWORD WINAPI LogWriter(void*)
{
    while (WaitForSingleObject(g_logWake, INFINITE) == WAIT_OBJECT_0) {
        std::vector<LogLine> lines;
        EnterCriticalSection(&g_logCs);
        lines.swap(g_logQueue);
        LeaveCriticalSection(&g_logCs);
        const ULONGLONG at = GetTickCount64();
        if (!lines.empty()) LogWrite(lines);
        if (ULONGLONG ms = GetTickCount64() - at; ms >= kLogSlowMs) Log(L"DIAG log write took %llu ms (%zu lines)", ms, lines.size());
        EnterCriticalSection(&g_logCs);
        if (g_logQueue.empty()) SetEvent(g_logIdle);
        LeaveCriticalSection(&g_logCs);
    }
    return 0;
}

static void LogStart()
{
    InitializeCriticalSection(&g_logCs);
    g_logWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_logIdle = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, LogWriter, nullptr, 0, nullptr));
}

void LogFlush() { if (g_logIdle) WaitForSingleObject(g_logIdle, kLogFlushCapMs); }

void LogOpen(const wchar_t* name)
{
    CreateDirectoryW(DataDir().c_str(), nullptr);
    CreateDirectoryW(LogDir().c_str(), nullptr);
    g_logPath = LogDir() + L"\\" + name + L".log";
    LogStart();
}

void Log(const wchar_t* fmt, ...)
{
    if (g_logPath.empty()) return;
    wchar_t msg[1024];
    // truncates a long line (vswprintf_s would end the process on it)
    va_list ap; va_start(ap, fmt); _vsnwprintf_s(msg, _TRUNCATE, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    LogLine line{ st, msg };
    EnterCriticalSection(&g_logCs);
    if (g_logQueue.size() < kLogQueueMax) g_logQueue.push_back(std::move(line));
    ResetEvent(g_logIdle);
    LeaveCriticalSection(&g_logCs);
    SetEvent(g_logWake);
}

std::wstring ExePath(DWORD pid)
{
    std::wstring path;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) path = b;
        CloseHandle(p);
    }
    return path;
}

std::wstring FileOf(const std::wstring& path) { return path.substr(path.find_last_of(L'\\') + 1); }

std::wstring ExeName(DWORD pid) { return FileOf(ExePath(pid)); }

}  // namespace fg
