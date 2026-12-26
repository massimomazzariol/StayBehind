// StayBehindAgent: runs as SYSTEM in the user's session (started by StayBehindSvc). See ARCHITECTURE.md.
//   thread INPUT  - low-level keyboard/mouse hooks only; never blocks (F24/F27); holds keys while the
//                   foreground is not the user's window and asks the worker to decide
//   thread WORKER - foreground events, rules (Allowed), focus give-back, replay of held keys, taskbar flash
//   thread PIPE   - commands from the tray (STATUS / PAUSE / RESUME / POLICY normal|strict / DEBUG on|off)
//   thread CONFIG - reloads config.ini when it changes on disk (event-driven)
// No fixed delays in the logic; the only numbers are safety caps against hung apps.
// While a game or anti-cheat runs the agent does not run at all (the service stops it).
#include "../common/common.h"
#include <algorithm>
#include <atomic>
#include <tlhelp32.h>
#include <sddl.h>
#include <appmodel.h>
#include <shlobj.h>
#include <unordered_map>
#include <unordered_set>
#include <dwmapi.h>
#include <wtsapi32.h>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "wtsapi32.lib")

using namespace fg;

static const ULONG_PTR kReplayTag = 0x46474B52;   // marks keys injected by StayBehind itself (passed through)
// high 32 bits of dwExtraInfo; the low 32 carry the Flush batch number, so a late batch never mixes with the next
static const ULONG_PTR kHeldTag = 0x46474B48;     // held keys sent back by Flush: judged again at delivery
static const ULONG_PTR kMarkTag = 0x46474B4D;     // end of a Flush batch: tells Flush every key was judged
static std::atomic<DWORD> g_flushSeq{ 0 };
static std::atomic<bool> g_flushStalled{ false };   // the running batch missed ASK's wait: ASK stops waiting for it
static const UINT WM_FG_CHECK = WM_APP + 1;
static const UINT WM_FG_ASKED = WM_APP + 3;   // ASK -> worker: wParam window, lParam 0 = prevented, 1 = shortcut
static const WORD kNoKey = 0xE8;               // a virtual key no keyboard has: apps ignore it
static const int kMaxParents = 4;             // how far up a process's parents are followed (app, stub, stub, launcher)
static const int kGiveBackTries = 3;
static const size_t kMaxHeld = 1024;          // capacity, not a timer: past it the held keys are dropped, never sent late

// ---- shared state (atomics read by the input thread; the rest is touched by the worker only) ----
static std::atomic<HWND> g_user{ nullptr };      // the window the user is working in
static std::atomic<HWND> g_beforeShell{ nullptr }; // the user's window before Start/Search/taskbar took the focus
static std::atomic<HWND> g_consentFg{ nullptr }; // UAC prompt in front per events (GetForegroundWindow hides it, F9)
static std::atomic<bool> g_holding{ false };
static std::atomic<bool> g_checkPending{ false };
static std::atomic<ULONGLONG> g_askedAt{ 0 };    // tick of the first held key the worker has not looked at yet; 0 = none
static std::atomic<bool> g_workerStuck{ false }; // it did not answer within kHoldCapMs: no key is held until it does
static std::atomic<size_t> g_givenUp{ 0 };       // held keys dropped then (the worker logs them)
static std::atomic<DWORD> g_expiredSeq{ 0 };     // the Flush batch running at that moment: what is left of it is dropped
static std::atomic<bool> g_paused{ false };
static std::atomic<bool> g_strict{ false };
static std::atomic<bool> g_tokenAny{ false };    // user navigation (taskbar/Start/Alt/Win): next switch is wanted
static std::atomic<bool> g_navHeld{ false };     // Alt/Win held down: every switch during the gesture is wanted
static std::atomic<ULONGLONG> g_grantTick{ 0 };  // GetTickCount64 of the last navigation permission
// a permission nobody used expires: Win+PrtScn opens no window, a thief appearing a minute later must not get it.
// Long enough for a cold start of the screenshot overlay (Win+Shift+S, seen at ~1.1 s in live logs)
static const ULONGLONG kNavGrantMs = 5000;
static std::atomic<HWND> g_hotkeyWnd{ nullptr }; // window the user just asked for with its shortcut (ASK -> worker)
static std::atomic<bool> g_overflow{ false };    // more than kMaxHeld keys held: drop them all
static std::atomic<HWND> g_tokenWnd{ nullptr };  // root window of the last real click
static std::atomic<ULONGLONG> g_tokenSince{ 0 }, g_lastInput{ 0 };
static std::atomic<bool> g_lastInputShell{ false };   // the last key/click went to Start, search, desktop or taskbar
static std::atomic<bool> g_lastInputConsent{ false }; // the last key/click went to a UAC prompt (consent.exe)
static std::atomic<bool> g_lastInputUserAct{ false }; // the last key/click was Enter or a click in the user's window
static std::atomic<bool> g_lastInputPrompt{ false };  // the last real key/click went to a UAC/Windows Security prompt
static std::atomic<DWORD> g_lastInputTick{ 0 };       // event time (ms tick) of the last key-down/click, as messages carry it
static DWORD g_workerThread = 0, g_inputThread = 0;
static std::vector<std::wstring> g_games, g_launchers, g_remoteApps;   // lowercase exe names (config.ini), read once at start

static CRITICAL_SECTION g_qcs;                   // held-keys queue
static std::vector<INPUT> g_queue;
static std::vector<INPUT> g_returned;            // under g_qcs: sent-back keys the hook refused (wrong window), in order
static std::atomic<HWND> g_flushDest{ nullptr }; // where the keys of the running Flush must land (nullptr = anywhere)
static std::atomic<bool> g_resetCaptured{ false };
static HANDLE g_flushDone;                       // set by the hook on the batch's marker

// worker-only
static std::atomic<ULONGLONG> g_userSince{ 0 };   // atomic: also read by the ASK thread (Allowed)
static HWND g_lastIntruder = nullptr;
static std::wstring g_trustClass;
static std::atomic<int> g_intrusions{ 0 };
static std::atomic<DWORD> g_userApp{ 0 };        // AppPid of the user window, kept after it closes
static std::atomic<DWORD> g_closedApp{ 0 };      // app whose window (the user's) just closed/hid ...
static std::atomic<ULONGLONG> g_closedAt{ 0 };   // ... and when

// load, logged at stop: how much work the agent really did on this PC (weight check on slow PCs)
static std::atomic<unsigned long long> g_nCreate{ 0 }, g_nInput{ 0 };

// ======================= diagnostics =======================
// Debug mode only (icon menu, or debug=1 in config.ini); off = one flag read per call, nothing timed or logged.
// Log only: no decision reads anything here. Written after a hold of 9 s with a UAC prompt that had stopped responding
// (live 2026-12-23 10:35:53): the log said that the keys waited, not on what. Lines start with DIAG; never key contents
static const DWORD kDiagSlowMs = 200;            // a step, or a hold, longer than this is logged (also the watcher's pace)
static std::atomic<bool> g_debug{ false };
static HANDLE g_holdStarted;                     // wakes the watcher; it sleeps while no key is held
static std::atomic<ULONGLONG> g_holdSince{ 0 };  // ticks (GetTickCount64)
static std::atomic<unsigned> g_nHeld{ 0 };       // keys held since then
static std::atomic<const wchar_t*> g_step{ L"idle" };   // what the worker is doing, and since when
static std::atomic<ULONGLONG> g_stepAt{ 0 };
static std::atomic<ULONGLONG> g_hookAt{ 0 };     // the input thread is inside a hook since then; 0 = it is not
static std::atomic<bool> g_inNext{ false };      // ... and there it waits for the hooks of other programs
static std::atomic<ULONGLONG> g_hookMaxMs{ 0 }, g_nextMaxMs{ 0 };   // longest of each during this hold

struct Step   // worker only: names a call that can wait on another program
{
    const wchar_t* name; const wchar_t* outer = g_step; ULONGLONG outerAt = g_stepAt, at = g_debug ? GetTickCount64() : 0;
    explicit Step(const wchar_t* n) : name(n) { if (at) { g_step = n; g_stepAt = at; } }
    ~Step()
    {
        if (!at) return;   // debug was off when it began
        const ULONGLONG ms = GetTickCount64() - at;
        g_step = outer; g_stepAt = outerAt;
        if (ms >= kDiagSlowMs && g_debug) Log(L"DIAG slow step: %s took %llu ms", name, ms);
    }
    Step(const Step&) = delete;
    Step& operator=(const Step&) = delete;
};

struct HookTimer   // input thread only: never logs, a file write there would slow every key of the PC
{
    ULONGLONG at = g_debug ? GetTickCount64() : 0;
    HookTimer() { if (at) g_hookAt = at; }
    ~HookTimer()
    {
        if (!at) return;
        g_hookAt = 0;
        if (ULONGLONG ms = GetTickCount64() - at; ms > g_hookMaxMs) g_hookMaxMs = ms;
    }
    HookTimer(const HookTimer&) = delete;
    HookTimer& operator=(const HookTimer&) = delete;
};

static LRESULT Next(int code, WPARAM wp, LPARAM lp)   // the keyboard / mouse hooks of other programs, timed
{
    if (!g_debug) return CallNextHookEx(nullptr, code, wp, lp);
    const ULONGLONG at = GetTickCount64();
    g_inNext = true;
    LRESULT r = CallNextHookEx(nullptr, code, wp, lp);
    g_inNext = false;
    if (ULONGLONG ms = GetTickCount64() - at; ms > g_nextMaxMs) g_nextMaxMs = ms;
    return r;
}

static void WatchHold()   // debug on: a hold starts, or debug mode is turned on during one
{
    g_holdSince = GetTickCount64(); g_nHeld = 0; g_hookMaxMs = 0; g_nextMaxMs = 0;
    SetEvent(g_holdStarted);
}

static void StartHolding()
{
    if (!g_holding.exchange(true) && g_debug) WatchHold();
}

static ULONGLONG Now() { ULONGLONG t; GetSystemTimeAsFileTime(reinterpret_cast<FILETIME*>(&t)); return t; }
static std::wstring ClassOf(HWND h) { wchar_t c[128] = L""; GetClassNameW(h, c, 128); return c; }
static std::wstring TitleOf(HWND h) { wchar_t t[128] = L""; GetWindowTextW(h, t, 128); return t; }
static DWORD PidOf(HWND h) { DWORD p = 0; GetWindowThreadProcessId(h, &p); return p; }
static bool IsConsentClass(HWND h) { return ClassOf(h) == kConsentClass; }
static bool IsConsent(HWND h) { return IsConsentClass(h) || Lower(ExeName(PidOf(h))) == L"consent.exe"; }
static bool ValidUser(HWND u) { return u && IsWindow(u); }

static void PostCheck(DWORD thread)
{
    // a failed post must not leave the flag set: every later check would be skipped (audit #5)
    if (!g_checkPending.exchange(true) && !PostThreadMessageW(thread, WM_FG_CHECK, 0, 0)) g_checkPending = false;
}

// ======================= rules (worker) =======================
static ULONGLONG Created(DWORD pid)
{
    ULONGLONG r = 0; FILETIME c, e, k, u;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        if (GetProcessTimes(p, &c, &e, &k, &u)) r = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CloseHandle(p);
    }
    return r;
}

// normal mode (F17, F20): launched by the user's window (directly or via a stub), after the user got there,
// and no key/click since the launch. Going on working or moving elsewhere expires it (no timer).
// child was started by ancestor, directly or via up to 3 stubs; one process snapshot for the whole walk (audit #6)
// orphanOk: a launcher that already exited breaks the chain (Win+R "cmd /c start ...", stubs); counted as a match
static bool DescendsFrom(DWORD child, DWORD ancestor, bool orphanOk = false)
{
    std::unordered_map<DWORD, DWORD> parents;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) parents[pe.th32ProcessID] = pe.th32ParentProcessID;
    CloseHandle(s);
    for (int depth = 0; depth < kMaxParents; ++depth) {
        auto it = parents.find(child);
        DWORD parent = it == parents.end() ? 0 : it->second;
        ULONGLONG pb = parent ? Created(parent) : 0;
        if (!pb || pb > Created(child)) return orphanOk;   // parent gone, or its PID reused by a newer process
        if (parent == ancestor) return true;
        child = parent;
    }
    return false;
}

static bool LaunchedFromUser(DWORD child, DWORD user)
{
    ULONGLONG born = Created(child);
    if (!born || born < g_userSince || g_lastInput.load() > born) return false;
    return DescendsFrom(child, user);
}

// normal mode, the most common launch: Enter in Start/search, double-click on the desktop, taskbar pin.
// The new app is started by Explorer, not by the user's window, so the parent rule cannot see it: allowed if it
// was born after the user's last input and that input went to the shell (any later key/click expires it)
// UWP apps (Calculator, Settings, ...) live in an ApplicationFrameHost frame shared by all of them: the app is the
// process of the frame's child window; 0 = the app is still loading into the frame
static DWORD AppPid(HWND h)
{
    DWORD frame = PidOf(h);
    if (ClassOf(h) != L"ApplicationFrameWindow") return frame;
    DWORD app = 0;
    for (HWND c = FindWindowExW(h, nullptr, nullptr, nullptr); c && !app; c = FindWindowExW(h, c, nullptr, nullptr))
        if (PidOf(c) != frame) app = PidOf(c);
    return app;
}

// when each top-level window appeared (hooker writes on EVENT_OBJECT_CREATE; worker and ASK read). A new window of a
// process already running (Windows Terminal hosting a console started from Start, single-instance apps) is as new
// as its window, not as its process (live test: powershell from Start opened behind)
static SRWLOCK g_winBornLock = SRWLOCK_INIT;
static std::unordered_map<HWND, ULONGLONG> g_winBorn;

static void NoteWindowBorn(HWND h)   // hooker only
{
    AcquireSRWLockExclusive(&g_winBornLock);
    // size cap, not a timer: closed windows are forgotten in bulk; a live one forgotten falls back to its process
    if (g_winBorn.size() >= kMaxTracked) g_winBorn.clear();
    g_winBorn[h] = Now();
    ReleaseSRWLockExclusive(&g_winBornLock);
}

static ULONGLONG Born(HWND h)
{
    DWORD p = AppPid(h);
    ULONGLONG born = p ? Created(p) : Now();   // still loading = just started
    AcquireSRWLockShared(&g_winBornLock);
    auto it = g_winBorn.find(h);
    if (it != g_winBorn.end() && it->second > born) born = it->second;
    ReleaseSRWLockShared(&g_winBornLock);
    return born;
}

// born after the user's last input, and that input went to the shell
static bool AfterShellInput(HWND fg)
{
    ULONGLONG born = Born(fg);
    return born && g_lastInputShell && born > g_lastInput.load();
}

static bool IsPackaged(DWORD pid)   // Store app: Windows starts it for the shell (calc from Start, live test)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    UINT32 n = 0;
    bool r = GetPackageFullName(p, &n, nullptr) == ERROR_INSUFFICIENT_BUFFER;
    CloseHandle(p);
    return r;
}

// a shell click alone is no proof: an updater starting later would pass (audit #11). The app must also come from
// the shell's Explorer (Start, Run box, desktop, taskbar) or be a Store app.
static bool LaunchedFromShell(HWND fg)
{
    if (!AfterShellInput(fg)) return false;
    DWORD app = AppPid(fg), shell = PidOf(GetShellWindow());
    return !app /* Store app still loading into its frame */ || IsPackaged(app) || (shell && DescendsFrom(app, shell, true));
}

// single-instance apps (Sublime Text, live test 2026-12-18): a double-click on a file in Explorer starts a second copy
// that hands the file to the one already running and exits; the old window comes forward. Allowed if, after the user's
// last input went to the shell, a new process of the same exe was started from the shell.
// shortcut: a copy that already exited is not seen (the activation is then refused as before); upgrade to
// process-start events if that shows up in the logs
static bool SiblingLaunchedFromShell(HWND fg)
{
    DWORD app = AppPid(fg), shell = PidOf(GetShellWindow());
    if (!g_lastInputShell || !app || !shell) return false;
    std::wstring exe = Lower(ExeName(app));
    ULONGLONG since = g_lastInput.load();
    std::unordered_map<DWORD, DWORD> copies;   // pid -> parent pid, the running app included
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe))
        if (Lower(pe.szExeFile) == exe) copies[pe.th32ProcessID] = pe.th32ParentProcessID;
    CloseHandle(s);
    // a copy started by another copy is the app's own helper (Chromium: one per tab), not a launch by the user
    // (live 2026-12-23: a tab opened by a script right after Alt+Tab brought Brave over WhatsApp)
    for (auto& [p, parent] : copies)
        if (p != app && !copies.count(parent) && Created(p) > since && DescendsFrom(p, shell, true)) return true;
    return false;
}

static bool IsElevated(DWORD pid)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), tok = nullptr;
    if (!p) return false;
    TOKEN_ELEVATION e{}; DWORD n = 0;
    bool r = OpenProcessToken(p, TOKEN_QUERY, &tok) && GetTokenInformation(tok, TokenElevation, &e, sizeof(e), &n) && e.TokenIsElevated;
    if (tok) CloseHandle(tok);
    CloseHandle(p);
    return r;
}

// "Yes" on a UAC prompt asks for the app it elevates (live test 2026-12-18: Start-Process -Verb RunAs from a terminal
// opened behind it). Allowed: an elevated app started after that click/key, with no input since.
// shortcut: with the prompt on the secure desktop the hooks do not see the "Yes"; the window then still opens behind
static bool ApprovedInPrompt(HWND fg)
{
    if (!g_lastInputConsent) return false;
    ULONGLONG born = Born(fg);
    DWORD app = AppPid(fg);
    return app && born > g_lastInput.load() && IsElevated(app);
}

static bool OwnedBy(HWND h, HWND owner)
{
    for (HWND o = GetWindow(h, GW_OWNER); o; o = GetWindow(o, GW_OWNER)) if (o == owner) return true;
    return false;
}

static bool Trusted(HWND h)   // lab acceptance tests only (config: lab_trusted_class)
{
    return !g_trustClass.empty() &&
           (L";" + g_trustClass + L";").find(L";" + ClassOf(h) + L";") != std::wstring::npos;
}

// ---- programs the user always lets through (icon's window) ----
static SRWLOCK g_allowLock = SRWLOCK_INIT;
static std::vector<std::wstring> g_allowApps;   // full exe paths, lowercase
static std::vector<std::wstring> AllowApps()
{
    AcquireSRWLockShared(&g_allowLock);
    auto v = g_allowApps;
    ReleaseSRWLockShared(&g_allowLock);
    return v;
}

// shortcut: a path, so a program that moves at every update (a version in its folder) must be let through again
static bool LetThrough(DWORD app)
{
    const auto list = AllowApps();
    return app && !list.empty() && std::find(list.begin(), list.end(), Lower(ExePath(app))) != list.end();
}

// ---- who tried to take the focus: shown in the icon's window. It only suggests, no rule reads it ----
static const ULONGLONG kTicksPerMs = 10000;                        // FILETIME unit
static const ULONGLONG kSameTry = kSameTryMs * kTicksPerMs;        // going there within it = wanted
static const ULONGLONG kTryKeep = 7 * 24 * 3600 * 1000ull * kTicksPerMs;   // forgotten after a week, like the logs
static const size_t kMaxTries = 50;
static SRWLOCK g_triesLock = SRWLOCK_INIT;
static std::vector<Try> g_tries;
static std::wstring g_tryOpen;    // under g_triesLock: the program whose last try the user has not answered yet
static HANDLE g_triesWake;        // a thread of its own writes the file: the worker never waits for the disk

static void NoteTry(const std::wstring& path, ULONGLONG now)
{
    if (path.empty()) return;
    AcquireSRWLockExclusive(&g_triesLock);
    std::erase_if(g_tries, [&](const Try& t) { return t.last < now && now - t.last > kTryKeep; });
    auto it = std::find_if(g_tries.begin(), g_tries.end(), [&](const Try& t) { return t.path == path; });
    if (it == g_tries.end()) {
        if (g_tries.size() >= kMaxTries)
            g_tries.erase(std::min_element(g_tries.begin(), g_tries.end(), [](const Try& a, const Try& b) { return a.last < b.last; }));
        static unsigned s_lastId = 0;   // never used twice, so a menu left open cannot name another program
        for (auto& t : g_tries) s_lastId = std::max(s_lastId, t.id);
        Try t; t.id = ++s_lastId; t.path = path;
        g_tries.push_back(t);
        it = g_tries.end() - 1;
    }
    const bool isNew = now - it->last > kSameTry;
    if (isNew) { ++it->tries; it->last = now; g_tryOpen = path; }
    ReleaseSRWLockExclusive(&g_triesLock);
    if (isNew && g_triesWake) SetEvent(g_triesWake);
}

static void NoteReached(const std::wstring& path, ULONGLONG now)   // the user went to this program by hand
{
    AcquireSRWLockExclusive(&g_triesLock);
    bool counted = false;
    if (!path.empty() && path == g_tryOpen)
        for (auto& t : g_tries) if (t.path == path && now - t.last <= kSameTry) { ++t.reached; counted = true; }
    g_tryOpen.clear();   // going anywhere else first is an answer too
    ReleaseSRWLockExclusive(&g_triesLock);
    if (counted && g_triesWake) SetEvent(g_triesWake);
}

static DWORD WINAPI TriesWriter(void*)
{
    while (WaitForSingleObject(g_triesWake, INFINITE) == WAIT_OBJECT_0) {
        AcquireSRWLockShared(&g_triesLock);
        const auto copy = g_tries;
        ReleaseSRWLockShared(&g_triesLock);
        SaveTries(TriesPath(), copy);
    }
    return 0;
}

static bool NavigationAllows(HWND fg)
{
    // strict mode (F22): navigation may switch to apps already running, never to a process started after the click
    // Alt/Win still physically down (a lost key-up, e.g. Win+L, must not leave the gesture open forever)
    bool held = g_navHeld && (GetAsyncKeyState(VK_MENU) < 0 || GetAsyncKeyState(VK_LWIN) < 0 || GetAsyncKeyState(VK_RWIN) < 0);
    bool fresh = g_tokenAny && GetTickCount64() - g_grantTick.load() <= kNavGrantMs;
    return (fresh || held) && !(g_strict && Born(fg) > g_tokenSince.load());
}

static bool IsShell(HWND h);

// why this foreground change is wanted, or nullptr if it is an intrusion
static const wchar_t* Allowed(HWND fg, HWND user)
{
    if (IsConsent(fg)) {   // the UAC prompt: only by the user's own action (F25)
        if (fg == g_tokenWnd.load()) return L"user clicked the prompt";
        if (NavigationAllows(fg)) return L"user navigation (prompt)";
        // live test: "run as administrator" from Start/search; the token went to the Start window, the prompt came after
        // (the prompt's parent is the UAC service, not Explorer: the shell input alone decides here)
        if (!g_strict && AfterShellInput(fg)) return L"prompt for an app you just launched from Start/Explorer";
        // live test 2026-12-18: Enter on "Start-Process -Verb RunAs" in a terminal, prompt opened behind it. Only Enter
        // or a click (what launches things), not typing: a prompt racing your typing stays behind
        if (!g_strict && g_lastInputUserAct && Born(fg) > g_lastInput.load()) return L"prompt for what you just launched in your window";
        // live log 2026-12-18 (passkey sign-in): a click in one Windows Security prompt closes it and opens the next
        // step as a new prompt, which opened behind the browser. Only a prompt born after that click, no input since
        if (!g_strict && g_lastInputPrompt && Born(fg) > g_lastInput.load()) return L"next step of the prompt you just answered";
        return nullptr;
    }
    if (!ValidUser(user)) return L"no user window yet";
    // cloaked = dismissed but still "visible": Start/Search closed with Esc; Windows then reactivates the window below
    DWORD cloaked = 0;
    if (IsIconic(user) || !IsWindowVisible(user) ||
        (SUCCEEDED(DwmGetWindowAttribute(user, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked))
        return L"user window minimized/hidden";
    // Start, Search, taskbar, desktop come forward only by the user's hand or the shell's own steps, never as a thief
    // (live test: Search closing hands the focus to the taskbar a moment before it is cloaked)
    if (IsShell(fg)) return L"Windows shell";
    // Start/Search closed (Esc, fast Win+Esc): Windows gives the focus back to where you were, possibly before
    // Search is cloaked
    if (IsShell(user) && fg == g_beforeShell.load()) return L"back from Start/Search";
    if (NavigationAllows(fg)) return L"user navigation";
    if (fg == g_tokenWnd.load()) return L"user clicked it";
    if (fg == g_hotkeyWnd.load()) return L"shortcut pressed for this app";   // decided by ASK (audit #8)
    if (Trusted(fg)) return L"lab trusted class";
    if (OwnedBy(fg, user) || OwnedBy(user, fg)) return L"owned by/owner of the user window";
    DWORD app = AppPid(fg), userApp = AppPid(user);   // once: each call walks a Store frame's children
    if (!g_strict && LaunchedFromUser(app, userApp)) return L"launched from the user window";
    if (!g_strict && LaunchedFromShell(fg)) return L"launched from Start/desktop/taskbar";
    if (!g_strict && SiblingLaunchedFromShell(fg)) return L"file opened from Explorer in an app already running";
    if (!g_strict && ApprovedInPrompt(fg)) return L"started by the UAC prompt you approved";
    if (app && app == userApp) return L"same app as the user window";
    // live test (Firefox profile dialog): you click "Start" in a dialog, it closes, the same app opens its main window
    if (g_closedApp && app == g_closedApp && g_lastInput.load() <= g_closedAt)
        return L"same app as the window you just closed";
    if (LetThrough(app)) return L"on your list of programs always let through";
    return nullptr;
}

// ======================= held keys (worker) =======================
static HWND RealFg()
{
    HWND c = g_consentFg;
    return (c && IsWindow(c)) ? c : GetForegroundWindow();
}

static std::wstring Describe(HWND h)   // for DIAG; the title is the cached one, a hung window cannot block this
{
    if (!h) return L"none";
    wchar_t b[320];
    _snwprintf_s(b, _TRUNCATE, L"%s \"%s\" [%s] hwnd=%p%s", ExeName(PidOf(h)).c_str(), TitleOf(h).c_str(), ClassOf(h).c_str(), h,
                 !IsWindow(h) ? L" CLOSED" : IsHungAppWindow(h) ? L" NOT RESPONDING" : L"");
    return b;
}

// while keys are held for long: what everything is waiting on, at 200 ms, 400, 800, ... until they are released
static DWORD WINAPI HoldWatch(void*)
{
    while (WaitForSingleObject(g_holdStarted, INFINITE) == WAIT_OBJECT_0) {
        const ULONGLONG since = g_holdSince;
        ULONGLONG next = kDiagSlowMs;
        bool logged = false;
        for (Sleep(kDiagSlowMs); g_debug && g_holding && g_holdSince == since; Sleep(kDiagSlowMs)) {
            const ULONGLONG stepAt = g_stepAt, hookAt = g_hookAt, now = GetTickCount64();   // now last: never before stepAt
            if (now - since < next) continue;
            while (next <= now - since) next *= 2;
            logged = true;
            Log(L"DIAG keys held for %llu ms (%u so far). Worker: %s for %llu ms. Key/mouse hooks: %s, longest %llu ms, of which other "
                L"programs' hooks %llu ms", now - since, g_nHeld.load(), g_step.load(), stepAt ? now - stepAt : 0,
                !hookAt ? L"free" : g_inNext ? L"waiting for another program's hook" : L"busy", g_hookMaxMs.load(), g_nextMaxMs.load());
            const HWND prompt = FindWindowW(kConsentClass, nullptr);
            Log(L"DIAG   in front: %s; user window: %s", Describe(GetForegroundWindow()).c_str(), Describe(g_user).c_str());
            Log(L"DIAG   UAC prompt on screen: %s; thought to be in front: %s", Describe(prompt).c_str(), Describe(g_consentFg).c_str());
        }
        if (logged && g_debug) Log(L"DIAG keys no longer held (after about %llu ms, %u keys)", GetTickCount64() - since, g_nHeld.load());
    }
    return 0;
}

static void Drop(const wchar_t* why)
{
    EnterCriticalSection(&g_qcs);
    size_t n = g_queue.size();
    g_queue.clear();   // keeps the capacity: the key hook never allocates
    n += g_returned.size(); g_returned.clear();
    g_holding = false; g_overflow = false;
    LeaveCriticalSection(&g_qcs);
    g_resetCaptured = true;   // their key-ups are gone too: the hook forgets which key-downs it kept
    g_lastIntruder = nullptr;
    if (n) Log(L"DROP %zu held keys (%s): never delivered to a window the user did not type in", n, why);
}

// sends the held keys in order to dest (nullptr = wherever the focus is); keys arriving meanwhile are still held and
// sent in the next pass
static void Flush(HWND dest, const wchar_t* why)
{
    size_t total = 0;
    for (;;) {
        // SendInput has no target: it types into whatever is in front. Send only while that is still dest; else the
        // keys stay held and the worker judges the new window (audit #1; check-to-send remains a tiny window)
        if (dest && RealFg() != dest) { PostCheck(g_workerThread); break; }
        std::vector<INPUT> batch;
        EnterCriticalSection(&g_qcs);
        if (g_overflow) {   // checked under the lock: a truncated batch could miss a key-up (stuck key)
            LeaveCriticalSection(&g_qcs);
            Drop(L"too many held keys");
            break;
        }
        batch.assign(g_queue.begin(), g_queue.end());
        g_queue.clear();   // keeps the capacity: the key hook never allocates
        if (batch.empty()) g_holding = false;
        LeaveCriticalSection(&g_qcs);
        if (batch.empty()) break;
        // SendInput has no target window: the key hook checks each key again when Windows delivers it, and keeps the
        // ones that would land elsewhere (audit #1). The marker at the end says the hook has seen them all.
        const size_t keys = batch.size();
        ULONG_PTR seq = ++g_flushSeq;
        for (auto& in : batch) in.ki.dwExtraInfo = (kHeldTag << 32) | seq;
        INPUT mark{}; mark.type = INPUT_KEYBOARD; mark.ki.wVk = kNoKey; mark.ki.dwExtraInfo = (kMarkTag << 32) | seq;
        batch.push_back(mark);
        ResetEvent(g_flushDone);   // before g_flushDest: ASK must never see the destination with a stale "done"
        g_flushStalled = false;
        g_flushDest = dest;
        UINT sent = 0;
        { Step s(L"SendInput of the held keys"); sent = SendInput((UINT)batch.size(), batch.data(), sizeof(INPUT)); }
        if (!sent) {   // blocked (e.g. UIPI): retrying would spin; never deliver them late either
            g_flushDest = nullptr;
            Drop(L"SendInput refused");
            break;
        }
        // sync point, not a delay: set when the hook reaches this batch's marker. Cap = stuck-hook guard only (Windows
        // skips a hook that is too slow; keys of an older batch are then passed unchecked, as before audit #1)
        // only a part taken: the marker goes on its own, so those keys are judged too before the batch is closed
        if (sent == batch.size() || SendInput(1, &batch.back(), sizeof(INPUT))) {
            Step s(L"wait for the key hook to see the held keys");
            if (WaitForSingleObject(g_flushDone, kKeyHookCapMs) != WAIT_OBJECT_0) Log(L"key hook slow: replayed keys passed unchecked");
        }
        ++g_flushSeq;   // this batch is closed: a late key of it passes unchecked, never into g_returned after us (agy #11)
        g_flushDest = nullptr;
        size_t delivered = sent < keys ? sent : keys;
        EnterCriticalSection(&g_qcs);
        if (g_expiredSeq == seq) {   // the key hook gave up on this batch: never deliver the rest late
            g_returned.clear();
            LeaveCriticalSection(&g_qcs);
            g_resetCaptured = true;
            Log(L"DROP what was left of %zu held keys: they waited too long", keys);
            break;
        }
        size_t refused = g_returned.size();
        // back in front of any key typed meanwhile, in order: the kept ones, then the ones SendInput did not take
        g_queue.insert(g_queue.begin(), batch.begin() + delivered, batch.begin() + keys);
        g_queue.insert(g_queue.begin(), g_returned.begin(), g_returned.end());
        g_returned.clear();
        bool again = refused || delivered < keys;
        if (again) g_holding = true;
        LeaveCriticalSection(&g_qcs);
        total += delivered > refused ? delivered - refused : 0;
        if (again) { PostCheck(g_workerThread); break; }   // the focus moved: the worker judges the new window
    }
    if (!g_holding) g_lastIntruder = nullptr;
    if (total) Log(L"REPLAY %zu keys to \"%s\" (%s)", total, TitleOf(GetForegroundWindow()).c_str(), why);
}

// ======================= give-back (worker) =======================
struct AttachJob { HWND target, fg; };
static std::atomic<bool> g_attachBusy{ false };

static DWORD WINAPI AttachThread(void* p)
{
    AttachJob j = *static_cast<AttachJob*>(p);
    delete static_cast<AttachJob*>(p);
    MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);   // AttachThreadInput needs a message queue on both sides
    DWORD fgThread = GetWindowThreadProcessId(j.fg, nullptr), me = GetCurrentThreadId();
    if (fgThread) AttachThreadInput(me, fgThread, TRUE);
    if (j.target == g_user.load()) {   // a hung attach that resumes later must not pull an old window forward (agy #6)
        SetForegroundWindow(j.target);
        BringWindowToTop(j.target);
    }
    if (fgThread) AttachThreadInput(me, fgThread, FALSE);
    g_attachBusy = false;
    return 0;
}

// attached to an app that hangs inside the activation, the calling thread hangs with it. On its own thread, so
// that only this helper can hang, never the worker that releases the held keys (audit #4); one at a time.
static void SetForegroundAttached(HWND target, HWND fg)
{
    if (IsHungAppWindow(fg) || g_attachBusy.exchange(true)) return;   // a hung one stays behind; the next key retries
    auto* job = new AttachJob{ target, fg };
    HANDLE t = CreateThread(nullptr, 0, AttachThread, job, 0, nullptr);
    if (!t) { delete job; g_attachBusy = false; return; }
    Step s(L"focus change attached to the app in front");
    WaitForSingleObject(t, kAttachCapMs);   // normally returns at once; cap = hung-app guard only
    CloseHandle(t);
}

static bool GiveBack(HWND intruder, HWND user, bool consent)
{
    // foreground lock: a tagged Alt unlocks it; the unassigned VK 0xE8 in between keeps Alt from opening a menu (F12)
    INPUT alt[4]{};
    const WORD vk[4] = { VK_MENU, kNoKey, kNoKey, VK_MENU };
    for (int i = 0; i < 4; ++i) {
        alt[i].type = INPUT_KEYBOARD; alt[i].ki.wVk = vk[i]; alt[i].ki.dwExtraInfo = kReplayTag;
        alt[i].ki.dwFlags = i >= 2 ? KEYEVENTF_KEYUP : 0;
    }
    // AttachThreadInput only where nothing else exists (audit #4: attached to an app that hangs, a thread hangs with
    // it): a UAC prompt that the Alt way did not move on the first try.
    // Everywhere else the masked Alt alone always worked (F12) and attach can even report false success (F10).
    static HWND lastConsent = nullptr;
    if (consent) {   // confirmed only by the next event (F9): GetForegroundWindow cannot see the prompt
        bool retry = intruder == lastConsent;
        lastConsent = intruder;
        if (retry) SetForegroundAttached(user, intruder);
        else { Step s(L"Alt + SetForegroundWindow (UAC prompt)"); SendInput(4, alt, sizeof(INPUT)); SetForegroundWindow(user); }
        return false;
    }
    bool landed = false;
    for (int round = 0; round < kGiveBackTries && !landed; ++round) {   // bounded: an app that keeps fighting is held off by the key hook
        { Step s(L"SendInput of Alt"); SendInput(4, alt, sizeof(INPUT)); }
        { Step s(L"SetForegroundWindow"); SetForegroundWindow(user); }
        // sync point, not a delay: returns once the intruder has processed what it queued, its own pending activation
        // included (F23); only this worker waits, the input thread keeps running (F27). Cap = hung-app guard only.
        DWORD_PTR r = 0;
        Step s(L"wait for the window sent back");
        SendMessageTimeoutW(intruder, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, kHungAppCapMs, &r);
        landed = GetForegroundWindow() == user;
    }
    Log(L"  give-back %s; foreground now \"%s\"", landed ? L"landed" : L"pending (retried on the next key)",
        TitleOf(GetForegroundWindow()).c_str());
    return landed;
}

// ======================= decision (worker) =======================

static void Accept(HWND fg, const wchar_t* why)
{
    HWND old = g_user;
    // window handles and the old window's state: tells "the same window, retitled" from "a new window" when reading
    // a focus change after the fact (live test 2026-12-18, admin window behind after setup)
    Log(L"ACCEPT %s \"%s\" [%s] (%s) hwnd=%p pid=%lu; previous hwnd=%p%s", ExeName(PidOf(fg)).c_str(), TitleOf(fg).c_str(),
        ClassOf(fg).c_str(), why, fg, PidOf(fg), old, !ValidUser(old) ? L" (closed)" : !IsWindowVisible(old) ? L" (hidden)" :
        IsIconic(old) ? L" (minimized)" : L"");
    // by hand, not a step on the way (taskbar, Alt+Tab): the click and the permission are still there to be read
    if (!IsShell(fg) && (fg == g_tokenWnd.load() || fg == g_hotkeyWnd.load() || NavigationAllows(fg)))
        NoteReached(Lower(ExePath(AppPid(fg))), Now());
    bool wasIntrusion = g_lastIntruder != nullptr;
    if (!ValidUser(old) || IsIconic(old) || !IsWindowVisible(old)) { g_closedApp = g_userApp.load(); g_closedAt = Now(); }
    g_userApp = AppPid(fg);
    if (IsShell(fg) && ValidUser(old) && !IsShell(old)) g_beforeShell = old;
    // the taskbar / task switcher taking the focus is a step of the click, not its goal: the app you picked comes
    // right after and must still find the permission (live test: taskbar icons needed two clicks)
    // the click that brought this window forward was a click in the user's window: a prompt it asks for comes forward
    // (live 2026-12-19: "Install" clicked in a setup in the background, its UAC prompt was pushed behind)
    if (fg == g_tokenWnd.load()) g_lastInputUserAct = true;
    // from the taskbar / task switcher to a window that was already open: that input was a switch, not a launch, so an app
    // starting on its own afterwards must not count as launched by it (live 2026-12-23, right after Alt+Tab). Not when
    // the focus only goes back to where you were: Start closes like that before the app you launched appears
    if (IsShell(old) && !IsShell(fg) && fg != g_beforeShell.load() && Born(fg) < g_lastInput.load()) g_lastInputShell = false;
    if (!IsShell(fg)) { g_tokenAny = false; g_tokenWnd = nullptr; }
    g_user = fg; g_hotkeyWnd = nullptr; g_userSince = Now();
    // keys held while waiting for this decision were typed into this window: deliver them; keys held during an
    // intrusion were meant for the previous window: drop them
    if (g_holding) { if (wasIntrusion) Drop(L"user moved to another window"); else Flush(fg, L"accepted change"); }
}

// this session is locked or not on screen (lock screen, switch user): nothing there is an app stealing the focus
static bool SessionAway()
{
    DWORD s = 0; ProcessIdToSessionId(GetCurrentProcessId(), &s);
    WTSINFOEXW* info = nullptr; DWORD bytes = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, s, WTSSessionInfoEx, reinterpret_cast<LPWSTR*>(&info), &bytes) || !info)
        return false;   // cannot tell: judge as usual
    bool away = info->Level == 1 && (info->Data.WTSInfoExLevel1.SessionState != WTSActive ||
                                     info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK);
    WTSFreeMemory(info);
    return away;
}

static void Check(HWND fg)
{
    Step s(L"judging the window in front");
    if (g_paused) { if (g_holding) Drop(L"paused"); return; }
    if (!fg) return;
    HWND user = g_user;
    if (fg == user) { if (g_holding) Flush(user, L"user window confirmed"); return; }
    if (const wchar_t* why = Allowed(fg, user)) { Accept(fg, why); return; }
    if (!ValidUser(user)) { if (g_holding) Flush(nullptr, L"no user window"); return; }   // never hold without a destination
    // never fight the lock screen (live 2026-12-18 18:08:18: Alt + focus pulled against LockApp during switch user)
    if (SessionAway()) { if (g_holding) Flush(nullptr, L"session locked"); return; }
    bool consent = IsConsent(fg);
    if (g_holding && fg == g_lastIntruder) {   // retry, driven by the user's next key
        if (GiveBack(fg, user, consent)) Flush(user, L"give-back landed");
        return;
    }
    g_lastIntruder = fg;
    StartHolding();
    Log(L"INTRUSION #%d %s \"%s\" [%s] -> focus back to \"%s\"", ++g_intrusions, ExeName(PidOf(fg)).c_str(),
        TitleOf(fg).c_str(), ClassOf(fg).c_str(), TitleOf(user).c_str());
    // a UAC prompt stays on screen (it is topmost): only the keyboard goes back to the user's window, so typing never
    // answers it. Moved behind, it had no taskbar button to find it again and the app waiting for it looked frozen
    // (live 2026-12-19 01:25, an installer started from a launcher). Never answered by StayBehind!
    if (consent) Log(L"  UAC prompt stays visible; keyboard back to \"%s\"", TitleOf(user).c_str());
    else NoteTry(Lower(ExePath(AppPid(fg))), Now());   // never offered for a UAC prompt
    FLASHWINFO fi{ sizeof(fi), fg, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
    FlashWindowEx(&fi);
    if (GiveBack(fg, user, consent)) Flush(user, L"give-back landed");   // Windows may raise no event for it (F10)
}

static void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD)
{
    if (!h || obj != OBJID_WINDOW) return;
    g_consentFg = IsConsentClass(h) ? h : nullptr;
    HWND real = RealFg();
    Check(real);
    // event and GetForegroundWindow can each be stale in a race (F11, F23): judge both
    if (h != real && h != g_user.load() && IsWindowVisible(h)) Check(h);
}

// ======================= prevention: hook DLL in desktop apps (F29-F31) =======================
// Windows asks the DLL before activating a window; the DLL asks the ASK thread here. Intrusions never come forward
// or on top (0 frames visible in exp09). 64-bit apps get StayBehindHook.dll from the HOOKER thread here, 32-bit apps
// StayBehindHook32.dll from StayBehindHook32.exe. Everything above stays as the fallback (excluded processes, and a
// just-started app whose window activates before its thread can be hooked).
static HMODULE g_dll;
static HOOKPROC g_cbt;
static volatile LONG* g_slot = nullptr;   // the decision window as the DLLs read it (kAgentSlot)
static std::atomic<int> g_prevented{ 0 };
struct ThreadHooks { HHOOK cbt, msg; ULONGLONG born; };
static std::unordered_map<DWORD, ThreadHooks> g_hooks;   // hooker only: thread -> its hooks, thread birth
static HOOKPROC g_getMsg;
static std::atomic<HWND> g_askWnd{ nullptr };   // the decision window the DLLs talk to
static std::atomic<HWND> g_host32{ nullptr };   // StayBehindHook32.exe's window, once it said hello
static HANDLE g_workerReady;
static bool g_secureDir = false;                // set once at start: binaries in a folder users cannot write
static std::unordered_set<DWORD> g_hookedLogged;                          // hooker only: pids already logged

// both DLLs ask this window; nullptr while paused, so they pass everything through, creation included (audit #12)
// Serialized: read and publish as one step, so a stale "paused" read can never be published after a newer one.
static void PublishAgent()
{
    static SRWLOCK lock = SRWLOCK_INIT;
    AcquireSRWLockExclusive(&lock);
    HWND w = g_paused ? nullptr : g_askWnd.load();
    if (g_slot) InterlockedExchange(g_slot, HandleToLong(w));   // both DLLs, 64 and 32-bit, read the same slot
    ReleaseSRWLockExclusive(&lock);
}

// the slot the DLLs read: writable by SYSTEM only (agy #1), readable by every user app it hooks. Kept for the
// agent's life; an earlier agent's slot still mapped by apps is the same object and is reused.
static bool CreateSlot(DWORD session)
{
    SECURITY_ATTRIBUTES sa{ sizeof(sa) };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GR;;;AU)", SDDL_REVISION_1,
                                                              &sa.lpSecurityDescriptor, nullptr)) return false;
    wchar_t name[64]; swprintf_s(name, kAgentSlot, session);
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(LONG), name);
    LocalFree(sa.lpSecurityDescriptor);
    if (m) g_slot = static_cast<volatile LONG*>(MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, sizeof(LONG)));
    return g_slot != nullptr;
}

static std::wstring FinalPath(const wchar_t* path, DWORD flags)   // junctions and links resolved
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    wchar_t b[2 * MAX_PATH];
    DWORD n = GetFinalPathNameByHandleW(h, b, ARRAYSIZE(b), VOLUME_NAME_DOS);
    CloseHandle(h);
    return n && n < ARRAYSIZE(b) ? Lower(b) : L"";
}

// the DLL goes into elevated (administrator) apps only from a folder users cannot write: a DLL that a user could
// replace would otherwise run with administrator rights. Program Files is admin-only.
static bool InProtectedFolder()
{
    // real locations, not the text: a junction under Program Files pointing to a writable folder must not pass
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    PWSTR pf = nullptr;
    std::wstring me = FinalPath(self, 0), dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &pf))) dir = FinalPath(pf, FILE_FLAG_BACKUP_SEMANTICS);
    CoTaskMemFree(pf);
    return !me.empty() && !dir.empty() && me.rfind(dir + L"\\", 0) == 0;
}

// started by a game launcher or a listed game, directly or up to 3 levels down: a game nobody listed whose anti-cheat
// loads only after its first window must never get the DLL (agy #3)
static bool FromLauncher(DWORD pid)
{
    std::unordered_map<DWORD, PROCESSENTRY32W> procs;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return true;   // unknown = kept out
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) procs[pe.th32ProcessID] = pe;
    CloseHandle(s);
    for (int depth = 0; depth < kMaxParents; ++depth) {
        auto it = procs.find(pid);
        if (it == procs.end()) return false;
        DWORD parent = it->second.th32ParentProcessID;
        auto p = procs.find(parent);
        ULONGLONG pb = parent ? Created(parent) : 0;
        if (p == procs.end() || !pb || pb > Created(pid)) return false;   // parent gone, or its PID reused
        std::wstring exe = Lower(p->second.szExeFile);
        for (auto& l : g_launchers) if (exe == l) return true;
        for (auto& g : g_games) if (exe == g) return true;
        pid = parent;
    }
    return false;
}

static int EligibleNow(DWORD pid);

// once per process, not per thread: the launcher walk takes a process snapshot, and the hooker must meet a new
// app's first window fast (hooker only)
static int Eligible(DWORD pid)
{
    static std::unordered_map<DWORD, std::pair<ULONGLONG, int>> known;
    ULONGLONG born = Created(pid);
    auto it = known.find(pid);
    if (born && it != known.end() && it->second.first == born) return it->second.second;
    if (known.size() >= kMaxTracked) known.clear();   // size cap, not a timer
    int bits = EligibleNow(pid);
    if (born) known[pid] = { born, bits };
    return bits;
}

// which DLL this process may get: 64, 32, or 0 = none.
// never: games/anti-cheats (the user's account), UAC, the shell, system and StayBehind itself
static int EligibleNow(DWORD pid)
{
    static const wchar_t* never[] = { L"consent.exe", L"explorer.exe", L"searchhost.exe", L"startmenuexperiencehost.exe",
                                      L"shellexperiencehost.exe", L"textinputhost.exe", L"applicationframehost.exe",
                                      L"lockapp.exe", L"logonui.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe",
                                      L"sihost.exe", L"shellhost.exe", L"ctfmon.exe",
                                      // background hosts (live test: a user svchost got hooked)
                                      L"svchost.exe", L"dllhost.exe", L"rundll32.exe", L"runtimebroker.exe",
                                      L"taskhostw.exe", L"backgroundtaskhost.exe", L"conhost.exe", L"openconsole.exe" };
    if (pid == GetCurrentProcessId()) return 0;
    std::wstring exe = Lower(ExeName(pid));
    if (exe.empty()) return 0;
    for (auto n : never) if (exe == n) return 0;
    for (auto& g : g_games) if (exe == g) return 0;
    for (auto& l : g_launchers) if (exe == l) return 0;   // game launchers: next to the games, kept out for the accounts
    // windows onto another machine (VM / remote desktop): they capture the keyboard for the guest; refusing their
    // activation preceded a host-wide hang (Windows Sandbox, 2026-12-18: explorer.exe hung, keyboard dead)
    for (auto& r : g_remoteApps) if (exe == r) return 0;
    for (auto own : { kAgentExe, kTrayExe, kHookHost32 }) if (!_wcsicmp(exe.c_str(), own)) return 0;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return 0;
    int bits = 0;
    USHORT machine = 0, native = 0;
    HANDLE tok = nullptr;
    // no AppContainer; medium or lower, or up to high (elevated) from a protected folder; never SYSTEM processes
    if (IsWow64Process2(p, &machine, &native) && OpenProcessToken(p, TOKEN_QUERY, &tok)) {
        BYTE buf[64]; DWORD n = 0, appc = 0;
        if (GetTokenInformation(tok, TokenIntegrityLevel, buf, sizeof(buf), &n) &&
            GetTokenInformation(tok, TokenIsAppContainer, &appc, sizeof(appc), &n) && !appc) {
            auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf);
            DWORD rid = *GetSidSubAuthority(til->Label.Sid, *GetSidSubAuthorityCount(til->Label.Sid) - 1);
            if (rid <= (DWORD)(g_secureDir ? SECURITY_MANDATORY_HIGH_RID : SECURITY_MANDATORY_MEDIUM_RID))
                bits = machine == IMAGE_FILE_MACHINE_UNKNOWN ? 64 : machine == IMAGE_FILE_MACHINE_I386 ? 32 : 0;
        }
        CloseHandle(tok);
    }
    CloseHandle(p);
    return bits && FromLauncher(pid) ? 0 : bits;   // last: the snapshot only for apps that would get the DLL
}

static ULONGLONG ThreadBorn(DWORD tid)
{
    ULONGLONG r = 0; FILETIME c, e, k, u;
    if (HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
        if (GetThreadTimes(t, &c, &e, &k, &u)) r = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CloseHandle(t);
    }
    return r;
}

static void HookThread(HWND w)   // hooker only
{
    DWORD pid = 0, tid = GetWindowThreadProcessId(w, &pid);
    if (!tid) return;
    ULONGLONG born = ThreadBorn(tid);
    auto it = g_hooks.find(tid);
    if (it != g_hooks.end()) {
        if (it->second.born == born) return;               // known thread (hooked, or not eligible)
        if (it->second.cbt) UnhookWindowsHookEx(it->second.cbt);   // the thread id was reused
        if (it->second.msg) UnhookWindowsHookEx(it->second.msg);
        g_hooks.erase(it);
    }
    if (g_hooks.size() >= kMaxTracked)   // size cap, not a timer: forget threads that ended (their hooks went with them)
        for (auto i = g_hooks.begin(); i != g_hooks.end();) i = ThreadBorn(i->first) == i->second.born ? std::next(i) : g_hooks.erase(i);
    int bits = Eligible(pid);
    HHOOK h = nullptr, msg = nullptr;
    if (bits == 64) {
        h = SetWindowsHookExW(WH_CBT, g_cbt, g_dll, tid);
        // sees WM_HOTKEY: a shortcut the user pressed for this app may bring its window forward (audit #4)
        msg = h ? SetWindowsHookExW(WH_GETMESSAGE, g_getMsg, g_dll, tid) : nullptr;
        if (!h) return;   // not remembered: the thread's next window retries
    } else if (bits == 32) {
        HWND host = g_host32;
        // not known yet (the host's hello re-enumerates every window) or not delivered: the next window retries.
        // The birth time goes along: the host skips a thread id that was reused meanwhile.
        if (!host || !PostMessageW(host, WM_FG_HOOK32, tid, (LPARAM)(DWORD)born)) return;
    }
    g_hooks[tid] = { h, msg, born };
    if ((h || bits == 32) && g_hookedLogged.insert(pid).second)
        Log(L"protected app: %s (pid %lu%s)", ExeName(pid).c_str(), pid, bits == 32 ? L", 32-bit" : L"");
}


// any top-level window, hidden ones included (IME, COM, splash): a just-started app usually creates one of those
// before its main window, so its thread is hooked before the main window can activate
static void CALLBACK OnCreate(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG child, DWORD, DWORD)
{
    g_nCreate.fetch_add(1, std::memory_order_relaxed);
    if (h && obj == OBJID_WINDOW && child == CHILDID_SELF && GetAncestor(h, GA_ROOT) == h) { NoteWindowBorn(h); HookThread(h); }
}

static BOOL CALLBACK OnEnum(HWND h, LPARAM);

// where the hook files are loaded from: apps keep a hook DLL mapped long after the unhook, so they never load the
// installed copy (an update or uninstall would find it in use and ask for a reboot). One copy per build in run\<date>\
// next to the agent (Program Files: admins only); copies of older builds go once no app holds them any more
static std::wstring g_hookDir;

static std::wstring HookDir()
{
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring bin = std::wstring(self).substr(0, std::wstring(self).find_last_of(L'\\') + 1);
    ULONGLONG id = 0;   // from all three files: any new one gets a new folder, as the old copy may be in use
    for (const wchar_t* f : { kHookDll, kHookDll32, kHookHost32 }) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW((bin + f).c_str(), GetFileExInfoStandard, &fa)) return bin;
        id = id * 31 + (((ULONGLONG)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime);
    }
    wchar_t stamp[32]; swprintf_s(stamp, L"%016llx", id);
    const std::wstring run = bin + L"run\\", dir = run + stamp + L"\\";
    CreateDirectoryW(run.c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    for (const wchar_t* f : { kHookDll, kHookDll32, kHookHost32 })   // already there and in use: same build, fine
        if (!CopyFileW((bin + f).c_str(), (dir + f).c_str(), FALSE) && GetFileAttributesW((dir + f).c_str()) == INVALID_FILE_ATTRIBUTES)
            return bin;
    WIN32_FIND_DATAW fd;
    if (HANDLE h = FindFirstFileW((run + L"*").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.' || !wcscmp(fd.cFileName, stamp)) continue;
            const std::wstring old = run + fd.cFileName + L"\\";
            for (const wchar_t* f : { kHookDll, kHookDll32, kHookHost32 }) DeleteFileW((old + f).c_str());
            RemoveDirectoryW(old.c_str());   // fails while an app still holds a file: tried again next start
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return dir;
}

static HANDLE StartHost32()   // hooker thread: the host reports back to it; returns its process, or nullptr
{
    std::wstring exe = g_hookDir + kHookHost32;
    std::wstring cmd = L"\"" + exe + L"\" " + std::to_wstring(GetCurrentProcessId()) + L" " + std::to_wstring(GetCurrentThreadId());
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        Log(L"32-bit apps NOT protected: %s did not start (%lu)", kHookHost32, GetLastError());
        return nullptr;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// HOOKER thread: only puts hooks in. Nothing else runs here, so a new app's first window is met at once even while
// the worker waits on a slow app (first window of a just-started app)
static DWORD WINAPI Hooker(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG m;
    PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);   // queue for the host's hello
    HWINEVENTHOOK create = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, nullptr, OnCreate, 0, 0,
                                           WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!create) Log(L"window-creation events unavailable (%lu): only windows open at start are protected", GetLastError());
    EnumWindows(OnEnum, 0);
    HANDLE host = StartHost32();
    for (bool run = true; run;) {
        if (MsgWaitForMultipleObjects(host ? 1 : 0, &host, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 && host) {
            DWORD code = 0; GetExitCodeProcess(host, &code);   // its hooks went with it: 32-bit apps pass through
            Log(L"32-bit apps NOT protected any more: %s ended (code %lu)", kHookHost32, code);
            g_host32 = nullptr;
            CloseHandle(host); host = nullptr;
            continue;
        }
        while (run && PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) run = false;
            else if (!m.hwnd && m.message == WM_FG_HOSTREADY) {
                g_host32 = reinterpret_cast<HWND>(m.wParam);
                Log(L"32-bit apps protected too (%s)", kHookHost32);
                PublishAgent();
                EnumWindows(OnEnum, 0);   // 32-bit apps already open, hidden windows included
            } else DispatchMessageW(&m);
        }
    }
    if (create) UnhookWinEvent(create);
    for (auto& [tid, h] : g_hooks) {   // hooks belong to this thread: they all go away with it too (crash, kill)
        if (h.cbt) UnhookWindowsHookEx(h.cbt);
        if (h.msg) UnhookWindowsHookEx(h.msg);
    }
    if (HWND w = g_host32.exchange(nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);   // it unhooks the 32-bit apps
    if (host) {
        // gone before the next agent starts, so two hosts never hook the same apps. Cap = hung-process guard only,
        // inside the 4 s shutdown budget.
        WaitForSingleObject(host, kHost32StopCapMs);
        CloseHandle(host);
    }
    return 0;
}

// every top-level window, hidden ones too: same rule as OnCreate (a hidden window shown later raises no new event)
static BOOL CALLBACK OnEnum(HWND h, LPARAM) { HookThread(h); return TRUE; }

// ASK thread: answers the DLL. The asking app waits (SMTO_BLOCK) and serves no messages meanwhile: never send it
// any (no GetWindowText, no logging, no disk I/O here: the worker logs, audit #3)
static LRESULT Decide(HWND h, bool hot, DWORD hotTime)
{
    // held keys are being sent back: decide only once all of them are in their window's queue (the hook has seen
    // the batch's marker), so no protected app can take the focus in between (audit #1, exact for these apps).
    // Cap below the DLL's own 1 s; a replay that misses it is marked stalled, so the next caller does not wait
    // again and hit its own timeout (fail-open).
    if (g_flushDest && !g_flushStalled && WaitForSingleObject(g_flushDone, kAskFlushCapMs) != WAIT_OBJECT_0) g_flushStalled = true;
    if (g_paused) return 0;   // after the wait: a pause that came meanwhile counts
    HWND user = g_user;
    if (!ValidUser(user) || h == user || !IsWindow(h)) return 0;
    // a shortcut for this app (WM_HOTKEY) is the user asking for it, if no key/click came after it: same event
    // clock as the low-level hooks, so the shortcut's own key-down counts and any later input expires it
    if (hot && (LONG)(hotTime - g_lastInputTick.load()) >= 0) {
        g_hotkeyWnd = h;   // the worker accepts it too when the foreground event comes (audit #8)
        PostThreadMessageW(g_workerThread, WM_FG_ASKED, reinterpret_cast<WPARAM>(h), 1);
        return 0;
    }
    if (Allowed(h, user)) return 0;   // the worker logs the ACCEPT when the foreground event arrives
    PostThreadMessageW(g_workerThread, WM_FG_ASKED, reinterpret_cast<WPARAM>(h), 0);   // audit #2
    return reinterpret_cast<LRESULT>(user);
}

// worker: Windows can leave NO active window after a refused activation (exp09: charmap) and then keys go nowhere
static void RestoreAfterPrevented(HWND h)
{
    DWORD_PTR r = 0;
    // sync point, not a delay: the app waited for ASK with SMTO_BLOCK, so this returns only after its refused
    // activation is over (F23, audit #2). Cap = hung-app guard only.
    { Step s(L"wait for a window kept behind"); SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, kHungAppCapMs, &r); }
    HWND user = g_user;
    Log(L"PREVENTED #%d %s \"%s\" [%s]: opened behind \"%s\", flashing", ++g_prevented, ExeName(PidOf(h)).c_str(),
        TitleOf(h).c_str(), ClassOf(h).c_str(), TitleOf(user).c_str());
    if (!IsConsent(h)) NoteTry(Lower(ExePath(AppPid(h))), Now());
    if (g_paused || GetForegroundWindow() || !ValidUser(user) || IsIconic(user) || !IsWindowVisible(user)) return;
    Log(L"no active window after a prevention: focus back to \"%s\"", TitleOf(user).c_str());
    GiveBack(h, user, false);
}

static LRESULT CALLBACK AskProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_FG_ASK) return Decide(reinterpret_cast<HWND>(wp), false, 0);
    if (m == WM_FG_ASKHOT) return Decide(reinterpret_cast<HWND>(wp), true, (DWORD)lp);
    return DefWindowProcW(w, m, wp, lp);
}

static DWORD WINAPI Ask(void*)
{
    WNDCLASSW wc{}; wc.lpfnWndProc = AskProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"StayBehindAsk";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    // apps run at medium/high integrity, the agent as SYSTEM: let these two messages through (UIPI)
    if (!w || !ChangeWindowMessageFilterEx(w, WM_FG_ASK, MSGFLT_ALLOW, nullptr) ||
        !ChangeWindowMessageFilterEx(w, WM_FG_ASKHOT, MSGFLT_ALLOW, nullptr)) {
        Log(L"prevention OFF: decision window failed (%lu)", GetLastError());
        return 1;
    }
    g_askWnd = w;
    PublishAgent();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    g_askWnd = nullptr;
    PublishAgent();
    return 0;
}

static DWORD WINAPI Worker(void*)
{
    MSG m;
    PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);   // create the queue before anyone posts to it ...
    SetEvent(g_workerReady);                        // ... the input and ASK threads start only after this (audit #5)
    HWINEVENTHOOK ev = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!ev) { Log(L"FATAL: foreground event hook failed (%lu)", GetLastError()); return 1; }
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!m.hwnd && m.message == WM_FG_CHECK) {
            g_checkPending = false; g_askedAt = 0;
            if (g_workerStuck.exchange(false))
                Log(L"KEYBOARD FREED: the worker did not answer for %lu ms; %zu held keys dropped", kHoldCapMs, g_givenUp.load());
            Check(RealFg());
            continue;
        }
        if (!m.hwnd && m.message == WM_FG_ASKED) {
            HWND h = reinterpret_cast<HWND>(m.wParam);
            if (m.lParam) Log(L"ALLOW %s \"%s\" (shortcut pressed for this app)", ExeName(PidOf(h)).c_str(), TitleOf(h).c_str());
            else RestoreAfterPrevented(h);
            continue;
        }
        DispatchMessageW(&m);
    }
    UnhookWinEvent(ev);
    return 0;
}

// ======================= input (never blocks) =======================
static bool IsShell(HWND h)
{
    static const wchar_t* shell[] = { L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW",
                                      L"Windows.UI.Core.CoreWindow", L"XamlExplorerHostIslandWindow",
                                      L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow",
                                      // taskbar previews, Alt+Tab, Task View: picking a window there is navigation (agy #14)
                                      L"TaskListThumbnailWnd", L"MultitaskingViewFrame", L"TaskSwitcherWnd",
                                      L"ForegroundStaging",     // Explorer's stop-over while switching (live test)
                                      L"ApplicationManager_DesktopShellWindow" };   // Start launching an app (live test)
    wchar_t c[128] = L""; GetClassNameW(h, c, 128);
    for (auto s : shell) if (!wcscmp(c, s)) {
        if (wcscmp(c, L"Windows.UI.Core.CoreWindow")) return true;
        // Store apps use this class too: only Windows' own Start/Search/shell hosts count
        std::wstring exe = Lower(ExeName(PidOf(h)));
        return exe == L"searchhost.exe" || exe == L"startmenuexperiencehost.exe" || exe == L"shellexperiencehost.exe" ||
               exe == L"shellhost.exe" || exe == L"searchapp.exe";
    }
    return false;
}

// where an app launch can start: the shell, plus any window of the shell's Explorer (Run box Win+R, folders).
// Only for the launch rule; a click in a folder window must not grant navigation like the taskbar does.
static bool IsLauncher(HWND h)
{
    DWORD shell = PidOf(GetShellWindow());
    return IsShell(h) || (shell && PidOf(h) == shell);
}

static void GrantAny() { g_tokenAny = true; g_tokenWnd = nullptr; g_tokenSince = Now(); g_grantTick = GetTickCount64(); }

static INPUT ToInput(const KBDLLHOOKSTRUCT* k)   // the same key again, tagged as a held key
{
    INPUT in{}; in.type = INPUT_KEYBOARD;   // tag + batch number: set by Flush
    in.ki.dwFlags = ((k->flags & LLKHF_UP) ? KEYEVENTF_KEYUP : 0) | ((k->flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0);
    if (k->vkCode == VK_PACKET) { in.ki.wScan = (WORD)k->scanCode; in.ki.dwFlags |= KEYEVENTF_UNICODE; }
    else { in.ki.wVk = (WORD)k->vkCode; in.ki.wScan = (WORD)k->scanCode; }
    return in;
}

// a key sent back by Flush, now being delivered: it goes on only if the window in front is still Flush's target.
// After the first kept key the rest of the batch is kept too (order: never "BCA"); a kept key-down keeps its
// key-up, while a key-up whose key-down went through goes through too: no window is left with a key stuck down.
static LRESULT JudgeSentBack(const KBDLLHOOKSTRUCT* k, DWORD seq, int code, WPARAM wp, LPARAM lp)
{
    static bool keptDown[256], refusing = false;   // input thread only
    static DWORD lastSeq = 0;
    const bool expired = seq == g_expiredSeq;   // given up: swallowed, not kept for later
    if (!expired && seq != g_flushSeq) return Next(code, wp, lp);   // an old batch Flush stopped waiting for
    if (seq != lastSeq) { lastSeq = seq; refusing = false; }
    if (g_resetCaptured.exchange(false)) memset(keptDown, 0, sizeof(keptDown));
    bool up = k->flags & LLKHF_UP, packet = k->vkCode == VK_PACKET;
    BYTE vk = (BYTE)k->vkCode;
    HWND dest = g_flushDest, c = g_consentFg;
    bool wrong = dest && ((c && IsWindow(c)) ? c : GetForegroundWindow()) != dest;
    bool keep = (up && !packet) ? keptDown[vk] : expired || refusing || wrong;
    if (!up && keep) refusing = true;
    if (!packet) keptDown[vk] = !up && keep;   // a kept key-down delivered later clears it again
    if (!keep) return Next(code, wp, lp);
    if (expired) return 1;
    EnterCriticalSection(&g_qcs);
    g_returned.push_back(ToInput(k));   // at most one batch: reserved, no allocation
    LeaveCriticalSection(&g_qcs);
    return 1;
}

// the worker is stuck in a call to Windows or to another app (live 2026-12-23: 9.3 s): the keyboard must not wait for it.
// Never with a UAC prompt in front, typing must not answer it; g_consentFg is the worker's and may be old, so a click
// on the window now in front proves that the user left the prompt. A worker that answers holds the keys as long as needed
static bool WorkerTooLate()
{
    const ULONGLONG asked = g_askedAt;
    if (!asked || GetTickCount64() - asked < kHoldCapMs) return false;
    HWND c = g_consentFg;
    return !(c && IsWindow(c)) || g_tokenWnd.load() == GetForegroundWindow();
}

static void GiveUpHolding()
{
    EnterCriticalSection(&g_qcs);
    g_givenUp = g_queue.size();
    g_queue.clear();   // delivered late they would mix with what is typed now
    g_expiredSeq = g_flushSeq.load();
    g_holding = false; g_overflow = false;
    LeaveCriticalSection(&g_qcs);
    g_askedAt = 0; g_resetCaptured = true; g_workerStuck = true;
    PostCheck(g_workerThread);   // its next look ends this state
}

static LRESULT CALLBACK KeyProc(int code, WPARAM wp, LPARAM lp)
{
    HookTimer timer;
    g_nInput.fetch_add(1, std::memory_order_relaxed);
    if (code != HC_ACTION) return Next(code, wp, lp);
    auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
    if ((k->dwExtraInfo >> 32) == kMarkTag) { if ((DWORD)k->dwExtraInfo == g_flushSeq) SetEvent(g_flushDone); return 1; }
    if ((k->dwExtraInfo >> 32) == kHeldTag) return JudgeSentBack(k, (DWORD)k->dwExtraInfo, code, wp, lp);
    if (k->dwExtraInfo == kReplayTag || g_paused) return Next(code, wp, lp);
    static bool navUsed = false;   // input thread only: a key was pressed during the Alt/Win gesture
    static bool navWin = false;    // input thread only: Win was part of the gesture
    bool injected = k->flags & LLKHF_INJECTED, up = k->flags & LLKHF_UP;
    if (!up) {   // key-down only: the Enter that launched an app is released after the app started (live test 3)
        HWND kfg = GetForegroundWindow();
        g_lastInputShell = IsLauncher(kfg);
        g_lastInputUserAct = k->vkCode == VK_RETURN && kfg == g_user.load();
        HWND c = g_consentFg;
        g_lastInputConsent = c && IsWindow(c);   // GetForegroundWindow cannot see the prompt (F9)
        g_lastInputPrompt = !injected && g_lastInputConsent;
        g_lastInput = Now();
        g_lastInputTick = k->time;
    }
    bool nav = k->vkCode == VK_LMENU || k->vkCode == VK_RMENU || k->vkCode == VK_MENU || k->vkCode == VK_LWIN ||
               k->vkCode == VK_RWIN;
    if (!injected && nav) {
        // while held, every switch is the user's (Win+R opens the Run box with Win still down, Alt+Tab may switch
        // more than once: audit #10). On release one more switch is allowed only after a real gesture: Win alone
        // opens Start, Alt+Tab/Win+X used a key; a lone Alt tap (menu bar) grants nothing (audit #9)
        // The first release ends the gesture, in any order: Win+Alt+R with Alt released after Win must not cancel
        // the permission, nor Alt released first deny it
        const bool win = k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
        if (!up) { if (!g_navHeld) { navUsed = false; navWin = false; g_tokenSince = Now(); } navWin |= win; g_navHeld = true; }
        else if (g_navHeld) {
            g_navHeld = false;
            if (navUsed || navWin) GrantAny(); else g_tokenAny = false;
        }
        return Next(code, wp, lp);
    }
    // only Alt+Tab / Alt+Esc switch windows: Alt+F (menu) and the like grant nothing on release
    if (!injected && g_navHeld) { if (!up && (k->vkCode == VK_TAB || k->vkCode == VK_ESCAPE)) navUsed = true; return Next(code, wp, lp); }   // Alt+Tab, Win+X, ...

    // a key-up whose key-down already went through goes through too, wherever the focus is now: holding it and then
    // dropping it would leave the key stuck down (agy #12). Held as well, so a replay of held repeats ends released.
    static bool passedDown[256];   // input thread only
    const BYTE vk = (BYTE)k->vkCode;
    const bool release = up && k->vkCode != VK_PACKET && passedDown[vk];
    if (release) passedDown[vk] = false;
    HWND user = g_user;
    if (!ValidUser(user)) return Next(code, wp, lp);       // nowhere to return keys: never hold (F25)
    if (g_holding && WorkerTooLate()) GiveUpHolding();
    if (!g_holding && !g_workerStuck) {
        HWND c = g_consentFg;
        HWND fg = (c && IsWindow(c)) ? c : GetForegroundWindow();
        if (fg != user) StartHolding();   // the worker decides: allowed change -> delivered there, intrusion -> back here
    }
    if (g_holding) {
        if (injected && nav && !release) return 1;   // a thief's fake Alt would put the user's window in menu mode (F26)
        INPUT in = ToInput(k);
        EnterCriticalSection(&g_qcs);
        if (g_holding) {
            if (g_queue.size() < kMaxHeld) g_queue.push_back(in); else g_overflow = true;   // bounded (audit #6)
            if (g_debug) g_nHeld.fetch_add(1, std::memory_order_relaxed);
            LeaveCriticalSection(&g_qcs);
            if (!g_askedAt) g_askedAt = GetTickCount64();
            PostCheck(g_workerThread);
            return release ? Next(code, wp, lp) : 1;
        }
        LeaveCriticalSection(&g_qcs);   // the worker flushed meanwhile: this key passes, in order
    }
    if (!up && k->vkCode != VK_PACKET) passedDown[vk] = true;
    // the user is typing here: a pending navigation permission is used up. Key-downs only: releasing Shift/S after Win
    // in Win+Shift+S is not typing, and used to cancel the permission before the screenshot overlay opened
    if (!injected && !up) g_tokenAny = false;
    return Next(code, wp, lp);
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp)
{
    HookTimer timer;
    g_nInput.fetch_add(1, std::memory_order_relaxed);
    if (code == HC_ACTION && !g_paused && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN)) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        HWND root = GetAncestor(WindowFromPoint(m->pt), GA_ROOT);
        g_lastInputShell = IsLauncher(root);
        g_lastInputUserAct = root == g_user.load();
        // class first: the process name is read only for a click on a prompt-like window
        g_lastInputConsent = IsConsentClass(root) && Lower(ExeName(PidOf(root))) == L"consent.exe";
        g_lastInputPrompt = !(m->flags & LLMHF_INJECTED) && IsConsentClass(root);
        g_lastInput = Now();
        g_lastInputTick = m->time;
        if (!(m->flags & LLMHF_INJECTED)) {
            if (IsShell(root)) GrantAny(); else { g_tokenWnd = root; g_tokenAny = false; }
            if (g_holding) PostCheck(g_workerThread);   // the user takes over
        }
    }
    return Next(code, wp, lp);
}

static DWORD WINAPI Input(void*)
{
    // every key and mouse move of the whole PC waits for this thread: it must never wait for a CPU itself
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HHOOK kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyProc, GetModuleHandleW(nullptr), 0);
    HHOOK ms = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
    if (!kb || !ms) { Log(L"FATAL: input hooks failed (%lu)", GetLastError()); return 1; }
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    UnhookWindowsHookEx(kb); UnhookWindowsHookEx(ms);
    return 0;
}

// ======================= settings =======================
// a program from the user's pause list is open (written by the service): exe name, or empty
static std::wstring PausedBy()
{
    wchar_t b[MAX_PATH] = L"";
    GetPrivateProfileStringW(L"StayBehind", L"paused_by", L"", b, MAX_PATH, StatePath().c_str());
    return b;
}

static void LogEnvironment(const Config& c)   // what a reader of the log needs to know about this PC
{
    static const wchar_t kWindows[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    static const wchar_t kPolicies[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
    wchar_t build[32] = L"?"; DWORD n = sizeof(build), revision = 0, secure = 1;   // 1 = Windows' default
    RegGetValueW(HKEY_LOCAL_MACHINE, kWindows, L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build, &n);
    n = sizeof(revision); RegGetValueW(HKEY_LOCAL_MACHINE, kWindows, L"UBR", RRF_RT_REG_DWORD, nullptr, &revision, &n);
    n = sizeof(secure); RegGetValueW(HKEY_LOCAL_MACHINE, kPolicies, L"PromptOnSecureDesktop", RRF_RT_REG_DWORD, nullptr, &secure, &n);
    Log(L"DIAG debug mode on: StayBehind %s, Windows build %s.%lu, UAC on the secure desktop=%lu, prevention=%s, lists: %zu games, "
        L"%zu launchers, %zu remote apps, %zu pause apps", kVersion, build, revision, secure, c.prevent ? L"on" : L"off", c.games.size(),
        c.launchers.size(), c.remoteApps.size(), c.pauseApps.size());
}

static void ApplyConfig(const Config& c, const wchar_t* why)
{
    if (g_debug.exchange(c.debug) != c.debug) {
        if (c.debug) { LogEnvironment(c); if (g_holding) WatchHold(); }   // turned on while the keyboard is stuck
        else Log(L"DIAG debug mode off");
    }
    const std::wstring by = PausedBy();
    const bool pause = c.paused || !by.empty();
    if (g_paused && !pause) {   // resume: start from where the user is now, not from before the pause
        g_navHeld = false;         // a key-up missed while paused must not leave a gesture open
        if (HWND fg = RealFg()) { g_user = fg; g_userSince = Now(); }
    }
    AcquireSRWLockExclusive(&g_allowLock);
    g_allowApps = c.allowApps;
    ReleaseSRWLockExclusive(&g_allowLock);
    const bool rules = g_strict != c.strict || g_paused != pause;   // debug mode alone must not judge the focus again
    g_strict = c.strict; g_paused = pause;
    if (g_askWnd) PublishAgent();   // paused: the DLLs pass everything through (audit #12)
    if (rules && g_workerThread) PostCheck(g_workerThread);   // the worker drops held keys on pause (it owns that state)
    Log(L"config (%s): policy=%s paused=%d%s%s", why, c.strict ? L"strict" : L"normal", c.paused, by.empty() ? L"" : L" paused by ",
        by.c_str());
}

static DWORD WINAPI ConfigWatch(void*)
{
    // config.ini, and state.ini (paused_by, from the service)
    HANDLE h = FindFirstChangeNotificationW(DataDir().c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE);
    if (h == INVALID_HANDLE_VALUE) return 1;
    while (WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0) {
        Config c = LoadConfig();
        if (c.strict != g_strict || c.debug != g_debug || c.allowApps != AllowApps() || (c.paused || !PausedBy().empty()) != g_paused) ApplyConfig(c, L"file changed");
        FindNextChangeNotification(h);
    }
    return 0;
}

// fixed vocabulary only: nothing from the pipe is ever used as a path or a command line
static HANDLE g_quit;   // "Quit" from the tray: unhook everything and exit

// the icon and StayBehind live and die together: when the tray process ends (Quit, crash, killed) the agent quits
// too, exactly like Quit (the service then waits for the tray to start again)
static std::atomic<bool> g_trayWatched{ false };

static DWORD WINAPI TrayWatch(void* h)
{
    WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    Log(L"icon closed: StayBehind stops with it");
    SetEvent(g_quit);
    return 0;
}

static void WatchTray(DWORD pid)
{
    DWORD mine = 0, its = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mine);
    if (!ProcessIdToSessionId(pid, &its) || its != mine || _wcsicmp(ExeName(pid).c_str(), kTrayExe)) return;
    if (g_trayWatched.exchange(true)) return;   // one icon at a time (the tray is single-instance)
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) { g_trayWatched = false; return; }
    CloseHandle(CreateThread(nullptr, 0, TrayWatch, h, 0, nullptr));
    Log(L"icon found (pid %lu): StayBehind follows it", pid);
}

static std::wstring Command(const std::wstring& cmd)
{
    if (cmd == L"QUIT") { SetEvent(g_quit); return L"OK quitting"; }
    Config c = LoadConfig();
    if (cmd == L"PAUSE") c.paused = true;
    else if (cmd == L"RESUME") c.paused = false;
    else if (cmd == L"POLICY normal") c.strict = false;
    else if (cmd == L"POLICY strict") c.strict = true;
    else if (cmd == L"DEBUG on") c.debug = true;
    else if (cmd == L"DEBUG off") c.debug = false;
    // pause list: the pipe gives a number only. ADD: a process id, whose path the agent reads itself (same session
    // only); DEL: a position in the list
    else if (!cmd.compare(0, 9, L"PAUSEAPP ") || !cmd.compare(0, 11, L"UNPAUSEAPP ")) {
        const bool add = cmd[0] == L'P';
        const DWORD n = wcstoul(cmd.c_str() + (add ? 9 : 11), nullptr, 10);
        if (add) {
            DWORD mine = 0, its = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &mine);
            std::wstring path = Lower(ExePath(n));
            if (!ProcessIdToSessionId(n, &its) || its != mine || path.empty() || path.find(L';') != std::wstring::npos)
                return L"ERR no such program";
            if (std::find(c.pauseApps.begin(), c.pauseApps.end(), path) == c.pauseApps.end()) c.pauseApps.push_back(path);
            Log(L"pause list: + %s", path.c_str());
        } else {
            if (n >= c.pauseApps.size()) return L"ERR no such entry";
            Log(L"pause list: - %s", c.pauseApps[n].c_str());
            c.pauseApps.erase(c.pauseApps.begin() + n);
        }
    }
    // always let through: ADD by the id of a try (its path is the agent's own record), DEL by position in the list
    else if (!cmd.compare(0, 9, L"ALLOWTRY ")) {
        const unsigned id = wcstoul(cmd.c_str() + 9, nullptr, 10);
        std::wstring path;
        AcquireSRWLockShared(&g_triesLock);
        for (auto& t : g_tries) if (t.id == id) path = t.path;
        ReleaseSRWLockShared(&g_triesLock);
        if (path.empty() || path.find(L';') != std::wstring::npos) return L"ERR no such program";
        if (std::find(c.allowApps.begin(), c.allowApps.end(), path) == c.allowApps.end()) c.allowApps.push_back(path);
        Log(L"always let through: + %s", path.c_str());
    }
    else if (!cmd.compare(0, 11, L"UNALLOWAPP ")) {
        const DWORD n = wcstoul(cmd.c_str() + 11, nullptr, 10);
        if (n >= c.allowApps.size()) return L"ERR no such entry";
        Log(L"always let through: - %s", c.allowApps[n].c_str());
        c.allowApps.erase(c.allowApps.begin() + n);
    }
    else if (cmd != L"STATUS") return L"ERR unknown command";
    if (cmd != L"STATUS") { SaveConfig(c); ApplyConfig(c, cmd.c_str()); }
    // paused = the user's own pause (Pause/Resume item); a pause list program shows in state.ini
    return std::wstring(L"OK policy=") + (g_strict ? L"strict" : L"normal") + L" paused=" + (c.paused ? L"1" : L"0") +
           L" debug=" + (c.debug ? L"1" : L"0");
}

static DWORD WINAPI PipeServer(void*)
{
    // SYSTEM full control, interactive users read/write; no network access
    SECURITY_ATTRIBUTES sa{ sizeof(sa) };
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;SY)(A;;GRGW;;;IU)(D;;GA;;;NU)", SDDL_REVISION_1,
                                                              &sa.lpSecurityDescriptor, nullptr)) return 1;
    for (;;) {
        HANDLE p = CreateNamedPipeW(kPipeName, PIPE_ACCESS_DUPLEX, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE |
                                    PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 256, 256, 0, &sa);
        if (p == INVALID_HANDLE_VALUE) { Log(L"pipe: create failed (%lu)", GetLastError()); return 1; }
        if (ConnectNamedPipe(p, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            wchar_t buf[64] = L""; DWORD n = 0;
            if (ReadFile(p, buf, sizeof(buf) - sizeof(wchar_t), &n, nullptr)) {
                buf[n / sizeof(wchar_t)] = 0;
                ULONG client = 0;   // HELLO: the tray announces itself; its pid comes from Windows, not from the message
                std::wstring reply = wcscmp(buf, L"HELLO") ? Command(buf)
                                   : (GetNamedPipeClientProcessId(p, &client) ? (WatchTray(client), L"OK") : L"ERR");
                WriteFile(p, reply.c_str(), (DWORD)(reply.size() * sizeof(wchar_t)), &n, nullptr);
                FlushFileBuffers(p);
            }
            DisconnectNamedPipe(p);
        }
        CloseHandle(p);
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    LogOpen(L"agent");
    InitializeCriticalSection(&g_qcs);
    g_queue.reserve(kMaxHeld);   // the key hook never allocates (audit #6)
    g_returned.reserve(kMaxHeld + 1);
    g_flushDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_workerReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session);
    Config cfg = LoadConfig();
    g_games = cfg.games; g_launchers = cfg.launchers; g_remoteApps = cfg.remoteApps;
    g_trustClass = cfg.labTrustedClass;   // read once, before the worker starts (lab only; restart the agent to change)
    ApplyConfig(cfg, L"start");
    HWND fg = GetForegroundWindow();
    if (fg) { g_user = fg; g_userSince = Now(); }

    g_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_secureDir = InProtectedFolder();
    DWORD askThread = 0, hookerThread = 0;
    if (cfg.prevent) {
        g_hookDir = HookDir();
        std::wstring dll = g_hookDir + kHookDll;
        g_dll = LoadLibraryW(dll.c_str());
        g_cbt = g_dll ? (HOOKPROC)GetProcAddress(g_dll, "CbtProc") : nullptr;
        g_getMsg = g_dll ? (HOOKPROC)GetProcAddress(g_dll, "GetMsgProc") : nullptr;
        if (!g_cbt || !g_getMsg || !CreateSlot(session)) { Log(L"prevention OFF: %s not usable (%lu)", dll.c_str(), GetLastError()); g_dll = nullptr; }
        else CloseHandle(CreateThread(nullptr, 0, Ask, nullptr, 0, &askThread));
    }
    g_tries = LoadTries(TriesPath());
    g_triesWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, TriesWriter, nullptr, 0, nullptr));
    g_holdStarted = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, HoldWatch, nullptr, 0, nullptr));
    HANDLE worker = CreateThread(nullptr, 0, Worker, nullptr, 0, &g_workerThread);
    HANDLE ready[2] = { g_workerReady, worker };   // its queue exists before anyone posts to it (audit #5)
    WaitForMultipleObjects(2, ready, FALSE, INFINITE);
    HANDLE input = CreateThread(nullptr, 0, Input, nullptr, 0, &g_inputThread);
    HANDLE hooker = g_dll ? CreateThread(nullptr, 0, Hooker, nullptr, 0, &hookerThread) : nullptr;
    CloseHandle(CreateThread(nullptr, 0, PipeServer, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, ConfigWatch, nullptr, 0, nullptr));
    if (HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); s != INVALID_HANDLE_VALUE) {   // icon already open
        PROCESSENTRY32W pe{ sizeof(pe) };
        for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe))
            if (!_wcsicmp(pe.szExeFile, kTrayExe)) WatchTray(pe.th32ProcessID);
        CloseHandle(s);
    }
    Log(L"=== agent started session=%lu prevention=%s elevated apps=%s user window=\"%s\"", session,
        g_dll ? L"on" : L"off", g_secureDir ? L"protected too" : L"no (not in Program Files)",
        TitleOf(fg).c_str());

    // runs until the user quits from the tray, the service asks it to stop, or a core thread dies (then the service
    // restarts it)
    HANDLE stop = OpenEventW(SYNCHRONIZE, FALSE, kAgentStopEvent);
    HANDLE waits[4] = { worker, input, g_quit, stop };
    DWORD r = WaitForMultipleObjects(stop ? 4 : 3, waits, FALSE, INFINITE);
    bool quit = r == WAIT_OBJECT_0 + 2;
    Log(L"=== agent stopping (%s) intrusions=%d prevented=%d", quit ? L"user quit from the tray"
        : r == WAIT_OBJECT_0 + 3 ? L"service request" : L"core thread ended", g_intrusions.load(), g_prevented.load());
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
        auto t = [](FILETIME f) { return (((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000; };   // ms
        ULONGLONG up = (Now() / 10000 - t(c)) | 1, cpu = t(k) + t(u);
        Log(L"=== load: cpu %llu ms in %llu min (%.3f%% of one core), window events %llu, keys+mouse %llu", cpu,
            up / 60000, 100.0 * cpu / up, g_nCreate.load(), g_nInput.load());
    }
    g_askWnd = nullptr; PublishAgent();   // the DLLs (64 and 32-bit) stop asking at once (fail-open)
    if (askThread) PostThreadMessageW(askThread, WM_QUIT, 0, 0);
    if (hooker) PostThreadMessageW(hookerThread, WM_QUIT, 0, 0);   // removes every DLL hook, closes the 32-bit host
    PostThreadMessageW(g_inputThread, WM_QUIT, 0, 0);   // unhooks before exit
    PostThreadMessageW(g_workerThread, WM_QUIT, 0, 0);
    // one shared ceiling, inside the service's own (it terminates the agent after 5 s): hung-app guard only
    HANDLE core[3] = { input, worker, hooker };
    // the held keys are the worker's: touch them only once it is gone (else they die with the process anyway)
    if (WaitForMultipleObjects(hooker ? 3 : 2, core, TRUE, kThreadsStopCapMs) == WAIT_OBJECT_0) Drop(L"agent stopping");
    LogFlush();
    return quit ? kExitUserQuit : 0;
}
