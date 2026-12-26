// FocusGuard prototype v0 (lab exp02b/exp03). Runs as System in the user's session.
// Event-driven, no fixed delays in the guard logic:
//  - every foreground change (EVENT_SYSTEM_FOREGROUND) is checked against the user's intent
//  - intent = a REAL click on that window, or user navigation (taskbar/shell click, Alt/Win),
//    or a window of the same app / owned by the user's window; a real non-navigation key
//    invalidates a pending navigation permission
//  - unwanted change -> focus goes back to the user's window (like a click elsewhere), the
//    intruder stays open behind and gets the native taskbar flash (consent.exe has its own)
//  - keys typed while the focus is not the user's are held in the LL keyboard hook and
//    replayed when the foreground event confirms the user's window is back
//   fgproto.exe <logfile> <shotdir|-> <lab_deny_consent_sec> <lab_trusted_class|-> [full|observe|events]
// observe/events = lab ablation: only log intrusions (events also skips the LL hooks)
// Lab-only knobs: lab_deny (closes TEST UAC prompts with No, never Yes) and trusted_class
// (the simulator's VICTIM window counts as "the user clicked it").
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <tlhelp32.h>
#include <cstdio>
#include <share.h>
#include <string>
#include <vector>

static const ULONG_PTR kReplayTag = 0x46474B52;   // marks our own replayed keys
static const UINT WM_FG_CHECK = WM_APP + 1;

static FILE* g_log = nullptr;
static DWORD g_mainThread = 0;
static HWND g_user = nullptr;      // window the user is working in
static HWND g_tokenWnd = nullptr;  // window the last real click pointed at
static bool g_tokenAny = false;    // user navigation: the next foreground change is wanted
static bool g_navHeld = false;     // real Alt or Win held
static bool g_buffering = false;
static std::vector<INPUT> g_queue;
static std::wstring g_shotDir, g_trustClass;
static UINT g_denySec = 0;
static std::wstring g_mode = L"full";
static HWND g_lastIntruder = nullptr;
static ULONGLONG g_userSince = 0;   // FILETIME when g_user became the user's window
static ULONGLONG g_lastInput = 0;   // FILETIME of the last key/click not injected by us
static void MarkInput() { GetSystemTimeAsFileTime(reinterpret_cast<FILETIME*>(&g_lastInput)); }
// setting "launch policy": normal (default) = a launched app may come to the front if the user did nothing since
// the launch (macOS 14 cooperative activation / KWin); strict = a newly started app NEVER comes to the front by
// itself, not even after a taskbar/Start click: it opens behind, flashes, the user clicks it
static bool g_strict = false;
static ULONGLONG g_tokenSince = 0;   // FILETIME when the navigation token (taskbar/Start/Alt/Win) was granted
static void GrantAny() { g_tokenAny = true; g_tokenWnd = nullptr; GetSystemTimeAsFileTime(reinterpret_cast<FILETIME*>(&g_tokenSince)); }   // intrusion being handled (cleared when the held keys are flushed or dropped)
static HWND g_consentSeen = nullptr;
static int g_intrusions = 0, g_buffered = 0, g_replayed = 0;

static void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list ap; va_start(ap, fmt); vswprintf_s(buf, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    if (g_log) {
        fwprintf(g_log, L"%02d:%02d:%02d.%03d  %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
        fflush(g_log);
    }
}

static std::wstring ClassOf(HWND h) { wchar_t c[96] = L""; GetClassNameW(h, c, 96); return c; }
static std::wstring TitleOf(HWND h) { wchar_t t[96] = L""; GetWindowTextW(h, t, 96); return t; }
static DWORD PidOf(HWND h) { DWORD p = 0; GetWindowThreadProcessId(h, &p); return p; }

static std::wstring ExeOf(HWND h)
{
    std::wstring name;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, PidOf(h))) {
        wchar_t b[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) { name = b; name = name.substr(name.find_last_of(L'\\') + 1); }
        CloseHandle(p);
    }
    return name;
}

static bool IsConsent(HWND h)
{
    return _wcsicmp(ExeOf(h).c_str(), L"consent.exe") == 0 || ClassOf(h) == L"Credential Dialog Xaml Host";
}

static bool IsShell(HWND h)
{
    static const wchar_t* shell[] = { L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW",
                                      L"Windows.UI.Core.CoreWindow", L"XamlExplorerHostIslandWindow",
                                      L"TopLevelWindowForOverflowXamlIsland", L"NotifyIconOverflowWindow" };
    std::wstring c = ClassOf(h);
    for (auto s : shell) if (c == s) return true;
    return false;
}

static bool OwnedBy(HWND h, HWND owner)
{
    for (HWND o = GetWindow(h, GW_OWNER); o; o = GetWindow(o, GW_OWNER)) if (o == owner) return true;
    return false;
}

static ULONGLONG Created(DWORD pid)
{
    ULONGLONG r = 0; FILETIME c, e, k, u;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        if (GetProcessTimes(p, &c, &e, &k, &u)) r = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CloseHandle(p);
    }
    return r;
}

static DWORD ParentOf(DWORD pid)
{
    DWORD parent = 0;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) if (pe.th32ProcessID == pid) { parent = pe.th32ParentProcessID; break; }
    CloseHandle(s);
    return parent;
}

// exp04 "slow double-click": the window the user is in launched this app (directly or via a stub) AFTER the user
// got there, and the user has not typed or clicked since (KWin-style: any newer interaction wins).
// Moving elsewhere or going on working both expire the permission by themselves (no timer).
// exp05: without the "no input since" check, helpers spawned by the user's own app stole freely.
static bool LaunchedFromUser(DWORD child, DWORD user)
{
    ULONGLONG born = Created(child);
    if (!born || born < g_userSince || g_lastInput > born) return false;
    for (int depth = 0; depth < 4; ++depth) {
        DWORD parent = ParentOf(child);
        ULONGLONG pb = parent ? Created(parent) : 0;
        if (!pb || pb > Created(child)) return false;   // parent gone, or its PID was reused by a newer process
        if (parent == user) return true;
        child = parent;
    }
    return false;
}

static bool Trusted(HWND h)   // lab only: ';'-separated classes that count as "the user clicked it"
{
    return !g_trustClass.empty() && (L";" + g_trustClass + L";").find(L";" + ClassOf(h) + L";") != std::wstring::npos;
}

// why this foreground change is wanted, or nullptr if it is an intrusion
static const wchar_t* Allowed(HWND fg)
{
    // the UAC prompt gets the focus ONLY by the user's own action: never by default (exp06: with no user window
    // yet it was accepted as "the user's window" and sat in front of everything for 10 minutes)
    if (IsConsent(fg)) {
        if (fg == g_tokenWnd) return L"user clicked the prompt";
        if (g_tokenAny && !(g_strict && Created(PidOf(fg)) > g_tokenSince)) return L"user navigation (prompt)";
        return nullptr;
    }
    if (!g_user || !IsWindow(g_user)) return L"no user window yet";
    if (fg == g_user) return L"user window";
    if (IsIconic(g_user) || !IsWindowVisible(g_user)) return L"user window minimized/hidden";
    // strict: navigation may switch to apps that were already running, never to one started after the click
    if (g_tokenAny && !(g_strict && Created(PidOf(fg)) > g_tokenSince)) return L"user navigation";
    if (fg == g_tokenWnd) return L"user clicked it";
    if (Trusted(fg)) return L"lab trusted class";
    if (OwnedBy(fg, g_user) || OwnedBy(g_user, fg)) return L"owned by/owner of user window";
    if (!g_strict && LaunchedFromUser(PidOf(fg), PidOf(g_user))) return L"launched from the user's window";
    if (!IsConsent(fg) && PidOf(fg) == PidOf(g_user)) return L"same app as user window";
    return nullptr;
}

static void Flush(const wchar_t* why)
{
    g_buffering = false; g_lastIntruder = nullptr;
    if (g_queue.empty()) return;
    UINT sent = SendInput((UINT)g_queue.size(), g_queue.data(), sizeof(INPUT));
    g_replayed += (int)sent;
    Log(L"REPLAY %u/%zu held keys to \"%s\" (%s)", sent, g_queue.size(), TitleOf(GetForegroundWindow()).c_str(), why);
    g_queue.clear();
}

static void Shot(const wchar_t* tag, RECT r)
{
    if (g_shotDir.empty() || g_shotDir == L"-") return;
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
    HBITMAP bmp = CreateCompatibleBitmap(scr, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, scr, r.left, r.top, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    UINT n = 0, sz = 0; CLSID png{};
    Gdiplus::GetImageEncodersSize(&n, &sz);
    if (auto* enc = (Gdiplus::ImageCodecInfo*)malloc(sz)) {
        Gdiplus::GetImageEncoders(n, sz, enc);
        for (UINT i = 0; i < n; ++i) if (!wcscmp(enc[i].MimeType, L"image/png")) png = enc[i].Clsid;
        free(enc);
        std::wstring file = g_shotDir + L"\\" + tag + L".png";
        Gdiplus::Bitmap img(bmp, nullptr);
        Log(L"SCREENSHOT %s (status %d)", file.c_str(), (int)img.Save(file.c_str(), &png));
    }
    DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, scr);
}

// only the prompt area (center of its monitor) and the taskbar: never the whole screen
static void ShotConsent(const wchar_t* tag)
{
    if (!IsWindow(g_consentSeen)) return;
    MONITORINFO mi{ sizeof(mi) }; GetMonitorInfoW(MonitorFromWindow(g_consentSeen, MONITOR_DEFAULTTONEAREST), &mi);
    RECT m = mi.rcMonitor; LONG w = m.right - m.left, h = m.bottom - m.top;
    // privacy: exactly the card, nothing behind it
    // shortcut: card size measured on this PC (454x365 px at 3840x2160), measure the card via UIA if the lab moves
    LONG cx = m.left + w / 2, cy = m.top + h / 2;
    Shot((std::wstring(tag) + L"-prompt").c_str(), RECT{ cx - 227, cy - 188, cx + 227, cy + 177 });
    RECT tb{}; if (HWND t = FindWindowW(L"Shell_TrayWnd", nullptr)) { GetWindowRect(t, &tb); Shot((std::wstring(tag) + L"-taskbar").c_str(), tb); }
}

static BOOL TrySetForeground(HWND target, HWND fg)
{
    DWORD fgThread = GetWindowThreadProcessId(fg, nullptr), me = GetCurrentThreadId();
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    BOOL ok = SetForegroundWindow(target);
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, FALSE);
    return ok;
}

static void Drop(const wchar_t* why)
{
    g_buffering = false; g_lastIntruder = nullptr;
    if (!g_queue.empty()) Log(L"DROP %zu held keys (%s): never delivered to a window the user did not type in", g_queue.size(), why);
    g_queue.clear();
}

static HWND g_evFg = nullptr;   // last foreground window reported by the event hook
// GetForegroundWindow() keeps returning the window BEHIND an open UAC prompt (exp03): for consent trust the event
static HWND RealFg()
{
    return (g_evFg && IsWindow(g_evFg) && ClassOf(g_evFg) == L"Credential Dialog Xaml Host") ? g_evFg : GetForegroundWindow();
}

static void GiveBack(bool consent)
{
    HWND fg = RealFg();
    if (consent) { TrySetForeground(g_user, fg); return; }   // exp02/exp03-C path; confirmed only by the next event
    // foreground lock: a (tagged) Alt press unlocks it; the unassigned VK 0xE8 in between keeps Alt from opening a menu
    INPUT in[4]{};
    const WORD vk[4] = { VK_MENU, 0xE8, 0xE8, VK_MENU };
    for (int i = 0; i < 4; ++i) {
        in[i].type = INPUT_KEYBOARD; in[i].ki.wVk = vk[i]; in[i].ki.dwExtraInfo = kReplayTag;
        in[i].ki.dwFlags = i >= 2 ? KEYEVENTF_KEYUP : 0;
    }
    bool landed = false;
    for (int round = 0; round < 3 && !landed; ++round) {   // bounded: an app that keeps fighting is left to the key hook
        SendInput(4, in, sizeof(INPUT));
        SetForegroundWindow(g_user);   // without AttachThreadInput: with it, success can be reported while nothing switches (exp03)
        if (GetForegroundWindow() != g_user) { TrySetForeground(g_user, fg); BringWindowToTop(g_user); }
        // sync point, not a delay: returns once the intruder's thread has processed what it queued, its own pending
        // activation included (exp04c: it landed after ours with no event). The cap only guards against hung apps.
        // shortcut: blocks the hook thread for that round-trip; move GiveBack to a worker thread in the real service
        DWORD_PTR r = 0;
        SendMessageTimeoutW(fg, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &r);
        landed = GetForegroundWindow() == g_user;
    }
    Log(L"  give-back %s; fg now \"%s\"", landed ? L"landed" : L"pending (retried on the next held key)", TitleOf(GetForegroundWindow()).c_str());
    if (landed) Flush(L"give-back landed");   // Windows may raise no event for this switch (exp03)
}

static void ArmLabDeny(HWND consent)
{
    if (g_consentSeen == consent) return;
    g_consentSeen = consent;
    if (g_denySec)   // LAB ONLY: answer No to the test prompt, never Yes; armed for EVERY prompt seen, whatever the decision
        SetTimer(nullptr, 0, g_denySec * 1000, [](HWND, UINT, UINT_PTR id, DWORD) {
            KillTimer(nullptr, id);
            ShotConsent(L"parked");
            HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, PidOf(g_consentSeen));
            BOOL ok = p && TerminateProcess(p, 1);
            Log(L"LAB AUTO-NO: consent.exe terminated ok=%d", ok);
            if (p) CloseHandle(p);
        });
}

static void Check(HWND fg)
{
    if (!fg) return;
    if (IsConsent(fg)) ArmLabDeny(fg);
    if (fg == g_user) { if (g_buffering) Flush(L"user window confirmed"); return; }
    if (const wchar_t* why = Allowed(fg)) {
        if (fg != g_user) Log(L"ACCEPT %s \"%s\" [%s] (%s)", ExeOf(fg).c_str(), TitleOf(fg).c_str(), ClassOf(fg).c_str(), why);
        g_user = fg; g_tokenAny = false; g_tokenWnd = nullptr;
        GetSystemTimeAsFileTime(reinterpret_cast<FILETIME*>(&g_userSince));
        if (g_buffering) Drop(L"user moved to another window");
        return;
    }
    if (g_buffering && fg == g_lastIntruder) { GiveBack(IsConsent(fg)); return; }   // retry, driven by the user's next key
    g_lastIntruder = fg;
    ++g_intrusions;
    if (g_mode != L"full") { Log(L"SEEN #%d %s \"%s\" [%s] (mode %s: no action)", g_intrusions, ExeOf(fg).c_str(), TitleOf(fg).c_str(), ClassOf(fg).c_str(), g_mode.c_str()); return; }
    bool consent = IsConsent(fg);
    Log(L"INTRUSION #%d %s \"%s\" [%s] -> focus back to \"%s\"", g_intrusions, ExeOf(fg).c_str(), TitleOf(fg).c_str(),
        ClassOf(fg).c_str(), TitleOf(g_user).c_str());
    if (!consent) { FLASHWINFO fi{ sizeof(fi), fg, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 }; FlashWindowEx(&fi); }
    if (g_user && IsWindow(g_user)) { g_buffering = true; GiveBack(consent); }
    else Log(L"  no user window to give the focus back to: left as is (keys are NOT held, the keyboard keeps working)");
}

static LRESULT CALLBACK KeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wp, lp);
    auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
    if (k->dwExtraInfo == kReplayTag) return CallNextHookEx(nullptr, code, wp, lp);
    MarkInput();   // lab: the simulator's typing counts as the user's (it is injected, but not by us)
    bool injected = k->flags & LLKHF_INJECTED, up = k->flags & LLKHF_UP;
    bool nav = k->vkCode == VK_LMENU || k->vkCode == VK_RMENU || k->vkCode == VK_MENU || k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
    if (!injected && nav) { g_navHeld = !up; if (up) GrantAny(); return CallNextHookEx(nullptr, code, wp, lp); }
    if (!injected && g_navHeld) return CallNextHookEx(nullptr, code, wp, lp);   // Alt+Tab, Win+X ...

    if (g_mode != L"full") return CallNextHookEx(nullptr, code, wp, lp);
    HWND fg = RealFg();
    if (!g_buffering && g_user && IsWindow(g_user) && fg != g_user && !Allowed(fg)) {   // nowhere to return keys: never hold   // focus already stolen, event not processed yet
        g_buffering = true;
        PostThreadMessageW(g_mainThread, WM_FG_CHECK, 0, (LPARAM)fg);
    }
    if (g_buffering) PostThreadMessageW(g_mainThread, WM_FG_CHECK, 0, 0);   // re-check: flush if back, else retry give-back
    // exp06: a thief's injected Alt, held and replayed, put the user's window in menu mode (42/75 keys lost): drop it
    if (g_buffering && injected && nav) return 1;
    if (g_buffering) {
        INPUT in{}; in.type = INPUT_KEYBOARD;
        in.ki.dwExtraInfo = kReplayTag;
        in.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | ((k->flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0);
        if (k->vkCode == VK_PACKET) { in.ki.wScan = (WORD)k->scanCode; in.ki.dwFlags |= KEYEVENTF_UNICODE; }
        else { in.ki.wVk = (WORD)k->vkCode; in.ki.wScan = (WORD)k->scanCode; }
        g_queue.push_back(in); ++g_buffered;
        return 1;   // held: delivered later to the user's window
    }
    if (!injected) g_tokenAny = false;   // the user is typing here: a pending navigation permission is used up
    return CallNextHookEx(nullptr, code, wp, lp);
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN)) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        MarkInput();
        if (!(m->flags & LLMHF_INJECTED)) {
            HWND root = GetAncestor(WindowFromPoint(m->pt), GA_ROOT);
            if (IsShell(root)) GrantAny();
            else { g_tokenWnd = root; g_tokenAny = false; }
            if (g_buffering) PostThreadMessageW(g_mainThread, WM_FG_CHECK, 0, 0);   // user takes over
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static void CALLBACK OnFg(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD)
{
    if (g_mode == L"full") Log(L"  ev fg obj=%ld \"%s\" [%s] real_fg=\"%s\" buffering=%d queued=%zu", obj, TitleOf(h).c_str(), ClassOf(h).c_str(),
                              TitleOf(GetForegroundWindow()).c_str(), g_buffering, g_queue.size());   // lab diagnostics
    // events arrive late (the intruder may already be gone): judge the REAL foreground, not the event's window
    if (h && obj == OBJID_WINDOW) {
        g_evFg = h;
        HWND real = RealFg();
        Check(real);
        // event and GetForegroundWindow can each be stale in a race (F11: event late; exp04c: GetForegroundWindow late):
        // judge both; giving the focus back to the user's window is harmless if it already has it
        if (h != real && h != g_user && IsWindowVisible(h)) Check(h);
    }
}

// F22/F23: an app's own pending activation can complete after a give-back with no event at all: handled by
// judging both the event and GetForegroundWindow (OnFg) and by the WM_NULL sync point in GiveBack


int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) { fwprintf(stderr, L"usage: fgproto <log> [shotdir|-] [lab_deny_sec] [lab_trusted_class|-]\n"); return 2; }
    g_log = _wfsopen(argv[1], L"a, ccs=UTF-8", _SH_DENYWR);
    if (argc >= 3) g_shotDir = argv[2];
    if (argc >= 4) g_denySec = (UINT)_wtoi(argv[3]);
    if (argc >= 5 && wcscmp(argv[4], L"-")) g_trustClass = argv[4];
    if (argc >= 6) g_mode = argv[5];
    if (argc >= 7) g_strict = !wcscmp(argv[6], L"strict");   // launch policy: normal (default) | strict
    ShowWindow(GetConsoleWindow(), SW_HIDE);
    Gdiplus::GdiplusStartupInput gsi; ULONG_PTR gtok = 0; Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);
    g_mainThread = GetCurrentThreadId();
    g_user = GetForegroundWindow();
    if (g_user == GetConsoleWindow()) g_user = nullptr;

    bool hooks = g_mode != L"events";
    HHOOK kb = hooks ? SetWindowsHookExW(WH_KEYBOARD_LL, KeyProc, GetModuleHandleW(nullptr), 0) : nullptr;
    HHOOK ms = hooks ? SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0) : nullptr;
    HWINEVENTHOOK ev = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnFg, 0, 0,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session);
    Log(L"=== fgproto ready session=%lu policy=%s mode=%s user=\"%s\" trusted=%s hooks kb=%d ms=%d ev=%d", session,
        g_strict ? L"strict" : L"normal", g_mode.c_str(), TitleOf(g_user).c_str(), g_trustClass.empty() ? L"-" : g_trustClass.c_str(),
        kb != nullptr, ms != nullptr, ev != nullptr);
    if ((hooks && (!kb || !ms)) || !ev) return 1;

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (!m.hwnd && m.message == WM_FG_CHECK) { Check(RealFg()); continue; }
        DispatchMessageW(&m);
    }
    Log(L"=== end intrusions=%d buffered=%d replayed=%d", g_intrusions, g_buffered, g_replayed);
    return 0;
}
