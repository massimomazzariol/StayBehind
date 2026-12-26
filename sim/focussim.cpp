// FocusGuard simulator: measures which focus-stealing techniques beat Windows' foreground lock.
//   focussim.exe            -> runs every technique (except UAC) and prints a result table
//   focussim.exe uac        -> UAC case only (opt-in: a real UAC prompt appears, answer No)
//   focussim.exe thief <n>  -> internal: the background "thief" process for technique n
//   focussim.exe exp04      -> "slow double-click": app launched from LAUNCHER opens late, (a) user waited,
//                              (b) user moved to VICTIM and typed; internal modes: spawn, launcher, slowapp
// Safety: synthetic typing ('x' only) stops as soon as the foreground is neither the victim
// nor the thief, so keystrokes can never land in the user's own apps.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>

static const wchar_t* kNames[] = {
    L"plain ShowWindow",
    L"SetForegroundWindow",
    L"AttachThreadInput + SetForegroundWindow",
    L"fake Alt key + SetForegroundWindow",
    L"SwitchToThisWindow",
    L"TOPMOST + SetForegroundWindow",
    L"MessageBox MB_SETFOREGROUND|MB_TOPMOST",
    L"minimize + restore",
    L"UAC prompt (ShellExecute runas)",
    L"REAL: Explorer window from background",
};
static const int kCount = 8;   // techniques run by default (UAC = index 8, opt-in)
static const wchar_t* kThiefClass = L"FocusSimThief";
static const wchar_t* kVictimClass = L"FocusSimVictim";
static const wchar_t* kRealFolder = L"C:\\temp\\StayBehind\\lab\\runs\\exp05-folder";   // unique title: only our window is closed

static LRESULT CALLBACK DefProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_DESTROY && GetPropW(h, L"quit")) PostQuitMessage(0);
    // like real apps: on reactivation the caret returns to the text field (otherwise keys hit the frame and count as lost)
    if (m == WM_SETFOCUS) if (HWND child = GetWindow(h, GW_CHILD)) { SetFocus(child); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void Pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    while (GetTickCount() < end) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        Sleep(10);
    }
}

static void ForceForeground(HWND h)   // used only to set up the victim; the test itself measures thieves
{
    DWORD fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    DWORD me = GetCurrentThreadId();
    if (fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    SetForegroundWindow(h);
    BringWindowToTop(h);
    if (fgThread != me) AttachThreadInput(me, fgThread, FALSE);
}

static int Thief(int n)
{
    Sleep(1500);   // be "in the background" while the victim is typing
    WNDCLASSW wc{}; wc.lpfnWndProc = DefProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = kThiefClass;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); RegisterClassW(&wc);
    std::wstring title = L"THIEF #" + std::to_wstring(n) + L" - " + kNames[n];
    HWND h = CreateWindowExW(0, kThiefClass, title.c_str(), WS_OVERLAPPEDWINDOW, 200, 200, 520, 160,
                             nullptr, nullptr, wc.hInstance, nullptr);
    switch (n) {
    case 0: ShowWindow(h, SW_SHOW); break;
    case 1: ShowWindow(h, SW_SHOW); SetForegroundWindow(h); break;
    case 2: ShowWindow(h, SW_SHOW); ForceForeground(h); break;
    case 3: {
        ShowWindow(h, SW_SHOW);
        INPUT in[2]{}; in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_MENU; in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        SetForegroundWindow(h);
        break;
    }
    case 4: ShowWindow(h, SW_SHOW); SwitchToThisWindow(h, TRUE); break;
    case 5: SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW); SetForegroundWindow(h); break;
    case 6: MessageBoxW(nullptr, L"THIEF #6 MessageBox (closes itself)", L"THIEF #6", MB_SETFOREGROUND | MB_TOPMOST); return 0;
    case 7: ShowWindow(h, SW_SHOWMINIMIZED); Pump(200); ShowWindow(h, SW_RESTORE); break;
    case 8: {
        SHELLEXECUTEINFOW sei{ sizeof(sei) }; sei.lpVerb = L"runas"; sei.lpFile = L"cmd.exe"; sei.lpParameters = L"/c exit";
        sei.nShow = SW_HIDE;
        sei.fMask = SEE_MASK_FLAG_NO_UI;   // no "operation cancelled" error box left open after a No
        ShellExecuteExW(&sei);   // blocks until the UAC prompt is answered
        return 0;
    }
    case 9: {   // a real app: a background process asks the shell to open a folder window
        DestroyWindow(h);
        ShellExecuteW(nullptr, L"open", kRealFolder, nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }
    }
    Pump(2500);
    DestroyWindow(h);
    return 0;
}

static void TypeX()
{
    INPUT in[2]{}; in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wScan = in[1].ki.wScan = L'x';
    in[0].ki.dwFlags = KEYEVENTF_UNICODE; in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

static bool IsThiefWindow(HWND h)
{
    wchar_t cls[64] = L"", title[64] = L"";
    GetClassNameW(h, cls, 64); GetWindowTextW(h, title, 64);
    return wcscmp(cls, kThiefClass) == 0 || wcsncmp(title, L"THIEF", 5) == 0 || wcsncmp(title, L"SLOWAPP", 7) == 0 ||
           (wcscmp(cls, L"CabinetWClass") == 0 && wcsstr(title, L"exp05-folder"));   // typing 'x' there only selects files
}

static std::vector<HWND> CabinetWindows()
{
    std::vector<HWND> v;
    for (HWND h = FindWindowW(L"CabinetWClass", nullptr); h; h = FindWindowExW(nullptr, h, L"CabinetWClass", nullptr)) v.push_back(h);
    return v;
}

// only a NEW folder window this test opened: if Explorer put our folder as a tab in one of the user's
// windows (pre-existing), that window is never closed (it would close the user's other tabs too)
static void CloseRealWindows(const std::vector<HWND>& before)
{
    for (HWND h : CabinetWindows()) {
        wchar_t t[128] = L""; GetWindowTextW(h, t, 128);
        bool isNew = std::find(before.begin(), before.end(), h) == before.end();
        if (wcsstr(t, L"exp05-folder")) {
            if (isNew) PostMessageW(h, WM_CLOSE, 0, 0);
            else wprintf(L"   NOTE: our folder opened as a tab in an existing Explorer window: left open, close the tab by hand\n");
        }
    }
}

static HANDLE Start(const std::wstring& args)   // no console window: it would be a focus change of its own
{
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" " + args;
    STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return nullptr;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static HWND SimpleWindow(const wchar_t* cls, const wchar_t* title, int x)
{
    WNDCLASSW wc{}; wc.lpfnWndProc = DefProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = cls;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); RegisterClassW(&wc);
    return CreateWindowExW(0, cls, title, WS_OVERLAPPEDWINDOW, x, 250, 520, 160, nullptr, nullptr, wc.hInstance, nullptr);
}

// a normal app that starts slowly: shows itself and asks for the foreground, like most apps do at startup
static int SlowApp(int delay, bool aggressive)
{
    Sleep(delay);
    HWND h = SimpleWindow(L"FocusSimSlowApp", L"SLOWAPP - a slow program, just opened", 260);
    ShowWindow(h, SW_SHOWNORMAL);
    if (aggressive) ForceForeground(h); else SetForegroundWindow(h);   // aggressive = AttachThreadInput trick
    Pump(4000);
    return 0;
}

// the user's "Explorer": in front, launches the slow app (its child) like a double-click would
static int Launcher(int delay, int aggressive)
{
    HWND h = SimpleWindow(L"FocusSimLauncher", L"LAUNCHER - double-click here", 40);
    ShowWindow(h, SW_SHOWNORMAL);
    ForceForeground(h);   // setup only
    for (int i = 0; i < 20 && GetForegroundWindow() != h; ++i) Pump(100);
    if (HANDLE s = Start(L"slowapp " + std::to_wstring(delay) + L" " + std::to_wstring(aggressive))) CloseHandle(s);
    Pump(delay + 5000);
    return 0;
}

static void Exp04(HWND victim)
{
    HWND edit = GetWindow(victim, GW_CHILD);
    wprintf(L"%-32s | %-6s | %-7s | %-9s | %s\n", L"case", L"stole?", L"lost", L"slowapp", L"foreground at end");
    for (int run = 0; run < 4; ++run) {
        int c = run % 2, aggr = run / 2;
        static const wchar_t* names[] = { L"(a) waits, polite app", L"(b) moved on, polite app",
                                          L"(a) waits, aggressive app", L"(b) moved on, aggressive app" };
        const wchar_t* name = names[run];
        SetWindowTextW(edit, L"");
        // via a short-lived "spawn" process: LAUNCHER must not descend from VICTIM's process (as in real life)
        if (HANDLE s = Start(L"spawn launcher 2500 " + std::to_wstring(aggr))) { WaitForSingleObject(s, 5000); CloseHandle(s); }
        HWND launcher = nullptr;
        for (int i = 0; i < 30 && !(launcher = FindWindowW(L"FocusSimLauncher", nullptr)); ++i) Pump(100);
        for (int i = 0; i < 20 && GetForegroundWindow() != launcher; ++i) Pump(100);
        if (!launcher || GetForegroundWindow() != launcher) { wprintf(L"%-32s | LAUNCHER not in front, skipped\n", name); continue; }
        int sent = 0; bool stole = false;
        if (c == 1) {
            Pump(300);
            ForceForeground(victim);
            for (int i = 0; i < 20 && GetForegroundWindow() != victim; ++i) Pump(100);
            if (GetForegroundWindow() != victim) { wprintf(L"%-32s | VICTIM not in front, skipped\n", name); continue; }
        }
        HWND slow = nullptr; DWORD seen = 0, end = GetTickCount() + 8000;
        while (GetTickCount() < end && !(seen && GetTickCount() > seen + 1500)) {
            if (!slow && (slow = FindWindowW(L"FocusSimSlowApp", nullptr))) seen = GetTickCount();
            HWND fg = GetForegroundWindow();
            if (c == 1) {
                if (fg != victim) { stole = true; if (!IsThiefWindow(fg)) break; }   // never type into other apps
                TypeX(); ++sent;
            }
            Pump(40);
        }
        Pump(300);   // lab: let keys held by a guard be replayed before counting
        HWND fg = GetForegroundWindow();
        wchar_t t[80] = L""; GetWindowTextW(fg, t, 80);
        int lost = c == 1 ? sent - GetWindowTextLengthW(edit) : 0;
        wprintf(L"%-32s | %-6s | %3d/%-3d | %-9s | %s\n", name, c == 1 ? (stole ? L"YES" : L"no") : L"-", lost, sent,
                slow ? (fg == slow ? L"in front" : L"behind") : L"not seen", t);
        for (int i = 0; i < 100 && (FindWindowW(L"FocusSimLauncher", nullptr) || FindWindowW(L"FocusSimSlowApp", nullptr)); ++i) Pump(100);
    }
    wprintf(L"expected with guard: (a) slowapp in front, (b) no steal, 0 lost, slowapp behind (flashing)\n");
}

static void CloseThiefMessageBoxes()
{
    for (HWND h = FindWindowW(L"#32770", L"THIEF #6"); h; h = FindWindowW(L"#32770", L"THIEF #6"))
        PostMessageW(h, WM_CLOSE, 0, 0), Sleep(50);
}

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 3 && wcscmp(argv[1], L"thief") == 0) return Thief(_wtoi(argv[2]));
    if (argc >= 4 && wcscmp(argv[1], L"slowapp") == 0) return SlowApp(_wtoi(argv[2]), _wtoi(argv[3]) != 0);
    if (argc >= 4 && wcscmp(argv[1], L"launcher") == 0) return Launcher(_wtoi(argv[2]), _wtoi(argv[3]));
    if (argc >= 5 && wcscmp(argv[1], L"spawn") == 0) {
        if (HANDLE s = Start(std::wstring(argv[2]) + L" " + argv[3] + L" " + argv[4])) CloseHandle(s);
        return 0;
    }
    bool exp04 = argc >= 2 && wcscmp(argv[1], L"exp04") == 0;
    bool uacOnly = argc >= 2 && wcscmp(argv[1], L"uac") == 0;
    int realReps = argc >= 3 && wcscmp(argv[1], L"real") == 0 ? _wtoi(argv[2]) : 0;   // real <reps>
    if (realReps) CreateDirectoryW(kRealFolder, nullptr);

    WNDCLASSW wc{}; wc.lpfnWndProc = DefProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = kVictimClass;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); RegisterClassW(&wc);
    HWND victim = CreateWindowExW(0, kVictimClass, L"VICTIM - typing here", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                  100, 100, 700, 300, nullptr, nullptr, wc.hInstance, nullptr);
    HWND edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL,
                                10, 10, 660, 240, victim, nullptr, wc.hInstance, nullptr);
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (exp04) { Exp04(victim); DestroyWindow(victim); return 0; }

    wprintf(L"%-42s | %-6s | %-7s | %s\n", L"technique", L"stole?", L"to_thief", L"foreground at end");
    std::vector<int> plan;
    if (uacOnly) plan = { 8 };
    else if (realReps) plan.assign(realReps, 9);
    else for (int n = 0; n < kCount; ++n) plan.push_back(n);
    for (int n : plan) {
        SetWindowTextW(edit, L"");
        ForceForeground(victim); SetFocus(edit);
        // activation is asynchronous (seen in exp01: arrives later than 400 ms when an elevated window was in front)
        for (int i = 0; i < 20 && GetForegroundWindow() != victim; ++i) Pump(100);
        Pump(200);
        if (GetForegroundWindow() != victim) {
            HWND f = GetForegroundWindow(); wchar_t ft[80] = L"", fc[64] = L""; GetWindowTextW(f, ft, 80); GetClassNameW(f, fc, 64);
            wprintf(L"%-42s | could not put the victim in front (victim=%p fg=%p \"%s\" [%s]), skipped\n", kNames[n], victim, f, ft, fc);
            continue;
        }

        std::vector<HWND> cabBefore = CabinetWindows();
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" thief " + std::to_wstring(n);
        STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
        CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);

        int sent = 0; bool stole = false; HWND fg = victim;
        DWORD end = GetTickCount() + (n == 8 ? 6000 : n == 9 ? 5000 : 3500);
        while (GetTickCount() < end) {
            fg = GetForegroundWindow();
            if (fg != victim) {
                stole = true;
                if (!IsThiefWindow(fg) && n != 8) break;    // foreground is someone else: stop typing (safety)
                if (n == 8) break;                          // never type into a real UAC prompt
            }
            TypeX(); ++sent; Pump(40);
        }
        Pump(300);   // lab: let keys held by a guard be replayed before counting
        int got = GetWindowTextLengthW(edit);
        wchar_t fgTitle[80] = L""; GetWindowTextW(fg, fgTitle, 80);
        wchar_t fgCls[40] = L""; GetClassNameW(fg, fgCls, 40);
        wprintf(L"%-42s | %-6s | %3d/%-3d | %s [%s]\n", kNames[n], stole ? L"YES" : L"no", sent - got, sent, fgTitle, fgCls);

        if (n == 8) wprintf(L"   -> answer NO to the UAC prompt\n");
        WaitForSingleObject(pi.hProcess, n == 8 ? 60000 : 8000);
        CloseThiefMessageBoxes();
        if (n == 9) { CloseRealWindows(cabBefore); Pump(1500); }
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    DestroyWindow(victim);
    return 0;
}
