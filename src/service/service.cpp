// StayBehindSvc: Windows service (LocalSystem). See ARCHITECTURE.md.
//  - starts StayBehindAgent.exe in the active console session with a SYSTEM token (needed for UAC, F4/F5)
//  - restarts it if it ends unexpectedly (at most kMaxRestarts per session, then waits for a session change)
//  - while a listed game / anti-cheat runs: stops it, nothing of StayBehind runs next to the game; WMI
//    process-trace events wake the loop
#include "../common/common.h"
#include <wtsapi32.h>
#include <tlhelp32.h>
#include <comdef.h>
#include <wbemidl.h>
#include <sddl.h>
#include <psapi.h>
#include <atomic>

using namespace fg;

static const int kMaxRestarts = 5;
static const DWORD kWmiRetryMs = 10000;   // pace of the retries while WMI is down
static const DWORD kWatchMs = 500;        // longest wait for a WMI event before looking whether the service must stop
static const DWORD kWatchStopCapMs = 3000;   // the watcher closes its WMI subscription; hung guard only
static const DWORD kGamePollMs = 3000;    // backup game check, in case WMI stalls without an error

static SERVICE_STATUS_HANDLE g_statusHandle;
static SERVICE_STATUS g_status{ SERVICE_WIN32_OWN_PROCESS };
static HANDLE g_stop, g_wake;   // stop the service / re-evaluate (session or game change)

static void SetState(DWORD state)
{
    g_status.dwCurrentState = state;
    g_status.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN |
                                                             SERVICE_ACCEPT_SESSIONCHANGE : 0;
    SetServiceStatus(g_statusHandle, &g_status);
}

static DWORD WINAPI Handler(DWORD ctrl, DWORD, void*, void*)
{
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) { SetState(SERVICE_STOP_PENDING); SetEvent(g_stop); }
    else if (ctrl == SERVICE_CONTROL_SESSIONCHANGE) SetEvent(g_wake);
    return NO_ERROR;
}

// ---- games ----
static std::wstring RunningGame(const std::vector<std::wstring>& games)
{
    if (games.empty()) return L"";
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok && found.empty(); ok = Process32NextW(s, &pe)) {
        std::wstring exe = Lower(pe.szExeFile);
        for (auto& g : games) if (exe == g) { found = pe.szExeFile; break; }   // exact name: "cod" must not match "codex"
    }
    CloseHandle(s);
    return found;
}

// a program the user chose to pause StayBehind runs in this session: its exe name, or empty. Matched by full path, so a
// renamed copy elsewhere does not count
static std::wstring RunningPauseApp(const std::vector<std::wstring>& paths, DWORD session)
{
    if (paths.empty() || session == 0xFFFFFFFF) return L"";
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok && found.empty(); ok = Process32NextW(s, &pe)) {
        std::wstring exe = Lower(pe.szExeFile);
        DWORD ps = 0xFFFFFFFF;
        for (auto& p : paths)   // the path is read only for a name that matches
            if (FileOf(p) == exe && ProcessIdToSessionId(pe.th32ProcessID, &ps) && ps == session &&
                Lower(ExePath(pe.th32ProcessID)) == p) { found = pe.szExeFile; break; }
    }
    CloseHandle(s);
    return found;
}

// Windows 11 24H2+: EnumDeviceDrivers returns null addresses unless SeDebugPrivilege is enabled (LocalSystem has it,
// disabled)
static void EnableDebugPrivilege()
{
    HANDLE tok = nullptr;
    TOKEN_PRIVILEGES tp{ 1 };
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &tok) &&
        LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &tp.Privileges[0].Luid)) {
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
        if (GetLastError() != ERROR_SUCCESS) Log(L"SeDebugPrivilege not enabled (%lu): anti-cheat drivers may go unseen", GetLastError());
    }
    if (tok) CloseHandle(tok);
}

// a kernel anti-cheat driver is loaded (it comes with the game, before its window): name, or empty
static std::wstring AnticheatDriver(const std::vector<std::wstring>& drivers)
{
    LPVOID base[1024]; DWORD bytes = 0;
    if (drivers.empty() || !EnumDeviceDrivers(base, sizeof(base), &bytes)) return L"";
    for (DWORD i = 0; i < bytes / sizeof(LPVOID) && i < 1024; ++i) {
        wchar_t name[MAX_PATH];
        if (!GetDeviceDriverBaseNameW(base[i], name, MAX_PATH)) continue;
        std::wstring n = Lower(name);
        for (auto& d : drivers) if (n == d) return name;
    }
    return L"";
}

// game detection is live; while it is not, the service assumes a game may be running (audit #7: never the full
// agent next to a game we cannot see)
static std::atomic<bool> g_watchOk{ false };

// wakes the main loop when a listed exe starts or stops (Win32_ProcessTrace = start + stop traces)
static DWORD WINAPI GameWatcher(void*)
{
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) { Log(L"COM unavailable: game detection OFF, StayBehind stays off"); return 1; }
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE,
                         nullptr, EOAC_NONE, nullptr);
    for (bool warned = false;;) {
        IWbemLocator* loc = nullptr; IWbemServices* svc = nullptr; IEnumWbemClassObject* events = nullptr;
        HRESULT hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc);
        if (SUCCEEDED(hr)) hr = loc->ConnectServer(_bstr_t(L"ROOT\\CIMV2"), nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
        if (SUCCEEDED(hr)) hr = CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                                                  RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        if (SUCCEEDED(hr)) hr = svc->ExecNotificationQuery(_bstr_t(L"WQL"), _bstr_t(L"SELECT * FROM Win32_ProcessTrace"),
                                                           WBEM_FLAG_RETURN_IMMEDIATELY | WBEM_FLAG_FORWARD_ONLY, nullptr, &events);
        if (SUCCEEDED(hr)) {
            Log(L"game watcher on (WMI process trace)");
            warned = false;
            g_watchOk = true; SetEvent(g_wake);
            for (;;) {
                IWbemClassObject* obj = nullptr; ULONG n = 0;
                const HRESULT next = events->Next(kWatchMs, 1, &obj, &n);
                if (WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0) { if (obj) obj->Release(); break; }
                if (next == WBEM_S_TIMEDOUT) continue;
                if (FAILED(next) || !n) break;
                // any process start/stop re-checks: an anti-cheat driver has no load event of its own, and a protected
                // game not in the list is only seen through its driver (the main loop acts only when the state changes)
                SetEvent(g_wake);
                obj->Release();
            }
            g_watchOk = false; SetEvent(g_wake);
            if (WaitForSingleObject(g_stop, 0) != WAIT_OBJECT_0) Log(L"game watcher stopped: StayBehind off until it is back");
        } else if (!warned) {
            Log(L"WMI process trace unavailable (0x%08lx): StayBehind off until it works", hr);
            warned = true;
        }
        if (events) events->Release();
        if (svc) svc->Release();
        if (loc) loc->Release();
        // shortcut: fixed retry pace while WMI is down (nothing signals its return); a safety retry, not a decision
        if (WaitForSingleObject(g_stop, kWmiRetryMs) == WAIT_OBJECT_0) break;
    }
    CoUninitialize();
    return 0;
}

// ---- agent ----
// the agent runs only while the user's icon runs (icon closed in any way = StayBehind off)
static bool TrayRunning(DWORD session)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return true;   // cannot tell: fail-open, the agent still follows the icon itself
    bool found = false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok && !found; ok = Process32NextW(s, &pe)) {
        DWORD ps = 0xFFFFFFFF;
        found = !_wcsicmp(pe.szExeFile, kTrayExe) && ProcessIdToSessionId(pe.th32ProcessID, &ps) && ps == session;
    }
    CloseHandle(s);
    return found;
}

static bool HasUser(DWORD s)
{
    LPWSTR user = nullptr; DWORD bytes = 0;
    bool loggedOn = WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, s, WTSUserName, &user, &bytes) && user && *user;
    if (user) WTSFreeMemory(user);
    return loggedOn;
}

// the console session if someone is logged on there, else the active Remote Desktop session (Windows Sandbox is
// one too); no agent on the logon screen
static DWORD ActiveUserSession()
{
    DWORD s = WTSGetActiveConsoleSessionId();
    if (s != 0xFFFFFFFF && HasUser(s)) return s;
    WTS_SESSION_INFOW* list = nullptr; DWORD n = 0, found = 0xFFFFFFFF;
    if (WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &n)) {
        for (DWORD i = 0; i < n && found == 0xFFFFFFFF; ++i)
            if (list[i].State == WTSActive && HasUser(list[i].SessionId)) found = list[i].SessionId;
        WTSFreeMemory(list);
    }
    return found;
}

static HANDLE LaunchAgent(DWORD session)
{
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring exe = self; exe = exe.substr(0, exe.find_last_of(L'\\') + 1) + kAgentExe;
    HANDLE mine = nullptr, token = nullptr;
    HANDLE proc = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &mine) &&
        DuplicateTokenEx(mine, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &token) &&
        SetTokenInformation(token, TokenSessionId, &session, sizeof(session))) {
        STARTUPINFOW si{ sizeof(si) }; si.lpDesktop = const_cast<LPWSTR>(L"winsta0\\default");
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + exe + L"\"";
        if (CreateProcessAsUserW(token, exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                                 nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            proc = pi.hProcess;
            Log(L"agent started in session %lu (pid %lu)", session, pi.dwProcessId);
        }
    }
    if (!proc) Log(L"agent start FAILED in session %lu (error %lu)", session, GetLastError());
    if (token) CloseHandle(token);
    if (mine) CloseHandle(mine);
    return proc;
}

static void StopAgent(HANDLE& agent, HANDLE agentStop, const wchar_t* why)
{
    if (!agent) return;
    SetEvent(agentStop);
    if (WaitForSingleObject(agent, kAgentStopCapMs) != WAIT_OBJECT_0) {   // cap: a stuck agent must not keep its hooks
        TerminateProcess(agent, 1);
        WaitForSingleObject(agent, kAgentStopCapMs);   // TerminateProcess is asynchronous: its hooks go only when it is gone
        Log(L"agent did not stop in time: terminated");
    }
    ResetEvent(agentStop);
    CloseHandle(agent); agent = nullptr;
    Log(L"agent stopped (%s)", why);
}

static void WINAPI ServiceMain(DWORD, LPWSTR*)
{
    g_statusHandle = RegisterServiceCtrlHandlerExW(kServiceName, Handler, nullptr);
    if (!g_statusHandle) return;
    SetState(SERVICE_START_PENDING);
    LogOpen(L"service");
    if (GetFileAttributesW(ConfigPath().c_str()) == INVALID_FILE_ATTRIBUTES) SaveConfig(LoadConfig());   // visible defaults
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE agentStop = CreateEventW(nullptr, TRUE, FALSE, kAgentStopEvent);   // default DACL: SYSTEM (the agent) only
    // the tray (normal user) may only signal it: SYSTEM full, interactive users modify-state + synchronize
    SECURITY_ATTRIBUTES sa{ sizeof(sa) };
    ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;0x00100002;;;IU)", SDDL_REVISION_1,
                                                         &sa.lpSecurityDescriptor, nullptr);
    HANDLE startEv = CreateEventW(sa.lpSecurityDescriptor ? &sa : nullptr, FALSE, FALSE, kStartEvent);
    if (!startEv) {   // never wait on a null handle; the tray just cannot undo Quit until the next session
        Log(L"start event unavailable (%lu)", GetLastError());
        startEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    EnableDebugPrivilege();
    HANDLE watcher = CreateThread(nullptr, 0, GameWatcher, nullptr, 0, nullptr);
    SetState(SERVICE_RUNNING);
    Log(L"=== service started");

    HANDLE agent = nullptr;
    DWORD agentSession = 0xFFFFFFFF;
    bool userQuit = false;
    std::wstring lastGame, lastPausedBy = L"?";   // "?": state.ini is written on the first pass
    bool stateWritten = false, lastRunning = false;   // "Quit" in the tray: nothing runs until the tray starts again or the session changes
    int restarts = 0;
    for (;;) {
        DWORD session = ActiveUserSession();
        Config cfg = LoadConfig();
        std::wstring game = RunningGame(cfg.games);
        if (game.empty()) game = AnticheatDriver(cfg.anticheat);
        if (game.empty() && !g_watchOk) game = L"game detection not running yet";
        if (session != agentSession) { restarts = 0; userQuit = false; }
        // the tray's start event and any process start/stop (WMI) wake this loop, so a closed icon is seen here too
        bool want = session != 0xFFFFFFFF && game.empty() && !userQuit && TrayRunning(session);
        if (agent && (!want || session != agentSession))
            StopAgent(agent, agentStop, !game.empty() ? (L"game running: " + game).c_str() : L"session/icon changed");
        if (!agent && want && restarts <= kMaxRestarts) {
            agent = LaunchAgent(session); agentSession = session;
            if (!agent) ++restarts;   // a failed start counts too: the safety poll below must not retry it forever
        }
        // published after the transition: the tray turns red only once the agent is really gone (audit #13)
        if (game != lastGame || !stateWritten || (agent != nullptr) != lastRunning) {   // the tray watches the folder
            WritePrivateProfileStringW(L"StayBehind", L"game", game.c_str(), StatePath().c_str());
            // agent=0 with no game: it failed to start or ran out of restarts; the tray must not stay blue
            WritePrivateProfileStringW(L"StayBehind", L"agent", agent ? L"1" : L"0", StatePath().c_str());
            lastRunning = agent != nullptr;
            if (game != lastGame) Log(game.empty() ? L"no game / anti-cheat running" : L"game / anti-cheat detected: %s", game.c_str());
            lastGame = game; stateWritten = true;
        }
        // the agent stays on and only pauses (it reads this line): the icon can still take the program off the list
        std::wstring pausedBy = RunningPauseApp(cfg.pauseApps, session);
        if (pausedBy != lastPausedBy) {
            WritePrivateProfileStringW(L"StayBehind", L"paused_by", pausedBy.c_str(), StatePath().c_str());
            if (lastPausedBy != L"?" || !pausedBy.empty())
                Log(pausedBy.empty() ? L"no pausing program open" : L"paused while open: %s", pausedBy.c_str());
            lastPausedBy = pausedBy;
        }

        HANDLE waits[4] = { g_stop, g_wake, startEv, agent };
        // WMI is the fast path; it can also stall without any error (Next never returns), so the game check also runs
        // on its own. shortcut: fixed 3 s safety poll (a snapshot + driver list, ~ms); an ETW process session would
        // replace both WMI and the poll
        DWORD r = WaitForMultipleObjects(agent ? 4 : 3, waits, FALSE, kGamePollMs);
        if (r == WAIT_OBJECT_0) break;
        if (r == WAIT_OBJECT_0 + 2) {   // tray started: the user wants StayBehind again
            if (userQuit) Log(L"tray started: agent wanted again");
            userQuit = false; restarts = 0;
        }
        if (r == WAIT_OBJECT_0 + 3) {   // the agent ended by itself
            DWORD code = 0; GetExitCodeProcess(agent, &code);
            CloseHandle(agent); agent = nullptr;
            // the agent quits because its icon closed; an icon already reopened (fast restart) wants it back at once
            if (code == kExitUserQuit && !TrayRunning(agentSession)) { userQuit = true; Log(L"agent closed by the user (Quit): not restarted"); }
            else if (code == kExitUserQuit) Log(L"agent quit, but the icon is open again: restarting it");
            else if (++restarts > kMaxRestarts) Log(L"agent ended (code %lu) %d times: not restarted until the next session change", code, restarts);
            else Log(L"agent ended unexpectedly (code %lu): restart %d/%d", code, restarts, kMaxRestarts);
        }
    }
    StopAgent(agent, agentStop, L"service stopping");
    // a subscription left open stays in WMI for minutes and can make the next service's one fail (seen after an update: icon red)
    if (watcher && WaitForSingleObject(watcher, kWatchStopCapMs) != WAIT_OBJECT_0) Log(L"game watcher did not stop in time");
    Log(L"=== service stopped");
    LogFlush();   // the process may end as soon as it reports "stopped"
    SetState(SERVICE_STOPPED);
}

int wmain()
{
    SERVICE_TABLE_ENTRYW table[] = { { const_cast<LPWSTR>(kServiceName), ServiceMain }, { nullptr, nullptr } };
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
