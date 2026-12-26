// StayBehind shared helpers: paths, config.ini, log, pipe protocol. See ARCHITECTURE.md.
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <vector>

namespace fg {

inline constexpr wchar_t kVersion[] = L"0.0.1";   // keep equal to Version in installer/Package.wxs
inline constexpr wchar_t kProjectUrl[] = L"https://github.com/massimomazzariol/StayBehind";
inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\StayBehind";
inline constexpr wchar_t kAgentStopEvent[] = L"Global\\StayBehindAgentStop";   // set by the service to stop the agent
inline constexpr wchar_t kServiceName[] = L"StayBehind";
inline constexpr wchar_t kStartEvent[] = L"Global\\StayBehindStart";        // set by the tray at start: agent wanted again
inline constexpr DWORD kExitUserQuit = 42;
inline constexpr UINT WM_FG_ASK = WM_APP + 0x46;   // hook DLL -> agent: "may this window activate?" (0 = yes, else the
                                                   // user window to stay below)
inline constexpr UINT WM_FG_ASKHOT = WM_APP + 0x47;   // same, after a WM_HOTKEY for this app: lParam = its event time
                                                      // (a separate message: a 32-bit LPARAM has no room for a flag)
inline constexpr UINT WM_FG_HOOK32 = WM_APP + 0x48;   // agent -> 32-bit host: hook thread wParam
// agent's decision window for the hook DLLs (32-bit value, 0 = pass all), per session (%lu). Global\: users cannot
// create objects there, so no program can make it first; only SYSTEM writes it, users read it
inline constexpr wchar_t kAgentSlot[] = L"Global\\StayBehindAgentWnd%lu";
inline constexpr UINT WM_FG_HOSTREADY = WM_APP + 0x4A;    // 32-bit host -> agent thread: its window is wParam
inline constexpr wchar_t kHookDll[] = L"StayBehindHook.dll";       // next to the agent exe
inline constexpr wchar_t kHookDll32[] = L"StayBehindHook32.dll";   // the same DLL built for 32-bit apps
inline constexpr wchar_t kHookHost32[] = L"StayBehindHook32.exe";  // 32-bit process that installs the 32-bit hooks
inline constexpr wchar_t kAgentExe[] = L"StayBehindAgent.exe";
inline constexpr wchar_t kTrayExe[] = L"StayBehindTray.exe";

// safety caps against hung apps and threads, never delays: every wait ends as soon as its event comes
inline constexpr DWORD kAskCapMs = 1000;          // hook DLL waits for the agent's answer, then lets the window through
inline constexpr DWORD kAskFlushCapMs = 500;      // of which: the agent waits for held keys being sent back
inline constexpr DWORD kKeyHookCapMs = 1000;      // the key hook sees a batch of keys sent back
inline constexpr DWORD kAttachCapMs = 1000;       // focus change attached to another app's input
inline constexpr DWORD kHoldCapMs = 1000;         // held keys wait for a worker that does not answer, then the keyboard is freed
inline constexpr DWORD kHungAppCapMs = 2000;      // an app processes what it has queued
inline constexpr DWORD kHost32StopCapMs = 2000;   // the 32-bit host exits
inline constexpr DWORD kThreadsStopCapMs = 4000;  // the agent's threads end
inline constexpr DWORD kAgentStopCapMs = 5000;    // the agent exits, then the service terminates it
inline constexpr DWORD kLogFlushCapMs = 500;      // last log lines reach the disk before a process ends
static_assert(kThreadsStopCapMs + kLogFlushCapMs < kAgentStopCapMs);
static_assert(kAskFlushCapMs < kAskCapMs && kHost32StopCapMs < kThreadsStopCapMs && kThreadsStopCapMs < kAgentStopCapMs);

inline constexpr DWORD kSameTryMs = 30000;        // a program insisting within this time is one try, for the counts and in the window
inline constexpr int kLogKeep = 7;                // old logs kept: name.log.1 .. name.log.N
inline constexpr wchar_t kConsentClass[] = L"Credential Dialog Xaml Host";   // window class of the UAC prompt

inline constexpr size_t kMaxTracked = 4096;       // entries in each table of windows / threads / processes, then cleaned

std::wstring DataDir();      // C:\ProgramData\StayBehind
std::wstring ConfigPath();   // ...\config.ini
std::wstring StatePath();    // ...\state.ini: written by the service (game=<what was detected>), read by the tray
std::wstring LogDir();       // ...\logs

struct Config {
    bool strict = false;               // what the user starts: false = may come forward (normal, default), true = opens behind too (F22)
    bool paused = false;
    std::vector<std::wstring> games;   // exact exe names (case-insensitive) of games / anti-cheats
    std::vector<std::wstring> anticheat;   // kernel driver names (lowercase): loaded = a protected game is running
    std::vector<std::wstring> launchers;   // exe names of game launchers: never get the DLL, nor anything they start
    std::vector<std::wstring> remoteApps;  // exe names of VM / remote desktop windows: never get the DLL
    std::vector<std::wstring> pauseApps;   // full exe paths (lowercase): while one runs, StayBehind is paused (not off)
    std::vector<std::wstring> allowApps;   // full exe paths (lowercase): their windows always come forward (user's choice)
    bool debug = false;                // log what the agent waits on (DIAG lines); no rule reads it
    bool prevent = true;               // hook DLL in desktop apps: windows never come forward/on top (F29-F31); off = fallback
    std::wstring labTrustedClass;      // lab acceptance tests only: ';'-separated window classes treated as user-clicked
};
Config LoadConfig();                   // missing file/keys -> defaults (written back so the user can see them)
void SaveConfig(const Config& c);      // agent/service only (SYSTEM): the folder is read-only for users

// programs that tried to take the focus: written by the agent, read by the icon (its window shows them)
struct Try {
    unsigned id = 0;                   // what the icon sends back, instead of a path
    unsigned tries = 0, reached = 0;   // reached: how often the user then went to that program by hand, soon after
    ULONGLONG last = 0;                // FILETIME (UTC) of the last one
    std::wstring path;                 // full exe path, lowercase
};
std::wstring TriesPath();              // ...\logs\tries.txt
std::vector<Try> LoadTries(const std::wstring& file);
void SaveTries(const std::wstring& file, const std::vector<Try>& tries);
bool Suggested(const Try& t);          // the user nearly always goes there: worth offering to let it through

// one log file per component, a new one each day or at kLogMax
void LogOpen(const wchar_t* name);
void Log(const wchar_t* fmt, ...);     // never waits for the disk: a thread of its own writes the lines
void LogFlush();                       // before the process ends

std::wstring Lower(std::wstring s);
std::wstring ExeName(DWORD pid);       // "chrome.exe", empty if not accessible
std::wstring ExePath(DWORD pid);       // "C:\...\chrome.exe", empty if not accessible
std::wstring FileOf(const std::wstring& path);   // "C:\a\b.exe" -> "b.exe"

}  // namespace fg
