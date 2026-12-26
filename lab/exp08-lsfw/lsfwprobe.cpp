// exp08: does the native foreground lock (LockSetForegroundWindow) make Windows itself open thieves BEHIND,
// with its own taskbar flash and no visible flash on top? No DLL, no hooks in other processes.
// Mode A = no lock (baseline), mode B = lock held by this probe (the foreground process, as documented).
// Lab timings are fixed on purpose (lab only). FocusGuard is paused via its pipe during the run, resumed at the end.
// Usage: lsfwprobe <focussim.exe>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

static HWND g_victim;
static UINT g_shellMsg;
static bool g_stole, g_above;
static int g_flash;
static HWND g_thiefWnd;

static void Pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    while ((int)(end - GetTickCount()) > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, end - GetTickCount(), QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
}

static bool AboveVictim(HWND h)
{
    for (HWND w = GetWindow(g_victim, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV))
        if (w == h) return true;
    return false;
}

static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG, DWORD, DWORD)
{
    if (!h || obj != OBJID_WINDOW || GetAncestor(h, GA_ROOT) != h || h == g_victim) return;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return;
    if (ev == EVENT_SYSTEM_FOREGROUND) { g_stole = true; g_thiefWnd = h; }
    if (IsWindowVisible(h) && GetWindowTextLengthW(h) > 0 && AboveVictim(h)) { g_above = true; g_thiefWnd = h; }
}

static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == g_shellMsg && (w & 0x7FFF) == HSHELL_FLASH) ++g_flash;
    return DefWindowProcW(h, m, w, l);
}

static std::wstring Pipe(const wchar_t* cmd)
{
    wchar_t r[128] = L""; DWORD n = 0;
    if (!CallNamedPipeW(L"\\\\.\\pipe\\FocusGuard", (void*)cmd, (DWORD)(wcslen(cmd) * 2), r, sizeof(r) - 2, &n, 2000))
        return L"(FocusGuard not reachable)";
    r[n / 2] = 0; return r;
}

static void TakeBack()
{
    if (GetForegroundWindow() == g_victim) return;
    INPUT a[4]{}; const WORD vk[4] = { VK_MENU, 0xE8, 0xE8, VK_MENU };
    for (int i = 0; i < 4; ++i) { a[i].type = INPUT_KEYBOARD; a[i].ki.wVk = vk[i]; a[i].ki.dwFlags = i >= 2 ? KEYEVENTF_KEYUP : 0; }
    SendInput(4, a, sizeof(INPUT));
    SetForegroundWindow(g_victim);
    Pump(300);
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) { wprintf(L"usage: lsfwprobe <focussim.exe>\n"); return 2; }
    std::wstring sim = argv[1];
    wprintf(L"FocusGuard: %s\n", Pipe(L"PAUSE").c_str());

    WNDCLASSW wc{}; wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"LSFWPROBE";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); RegisterClassW(&wc);
    g_victim = CreateWindowExW(0, wc.lpszClassName, L"exp08 VICTIM - do not touch anything (about 90 s)", WS_OVERLAPPEDWINDOW,
                               100, 100, 900, 600, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(g_victim, SW_SHOW);
    SetForegroundWindow(g_victim);
    g_shellMsg = RegisterWindowMessageW(L"SHELLHOOK");
    RegisterShellHookWindow(g_victim);
    HWINEVENTHOOK hk = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_OBJECT_SHOW, nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    Pump(500);
    wprintf(L"victim in front: %s\n\n", GetForegroundWindow() == g_victim ? L"yes" : L"NO");

    struct T { const wchar_t* name; std::wstring cmd; };
    std::vector<T> tests;
    const wchar_t* names[] = { L"0 ShowWindow", L"1 SetForegroundWindow", L"2 AttachThreadInput", L"3 fake Alt",
                               L"4 SwitchToThisWindow", L"5 TOPMOST", L"", L"7 minimize/restore" };
    for (int n : { 0, 1, 2, 3, 4, 5, 7 }) tests.push_back({ names[n], L"\"" + sim + L"\" thief " + std::to_wstring(n) });
    tests.push_back({ L"real app (charmap)", L"charmap.exe" });

    wprintf(L"%-6s | %-24s | %-6s | %-12s | %-6s | %s\n", L"mode", L"thief", L"stole", L"drawn above", L"flash", L"victim in front at end");
    for (int lock = 0; lock < 2; ++lock) {
        for (auto& t : tests) {
            TakeBack();
            if (lock) {
                BOOL ok = LockSetForegroundWindow(LSFW_LOCK);
                if (!ok) wprintf(L"  LockSetForegroundWindow FAILED (%lu)\n", GetLastError());
            }
            g_stole = g_above = false; g_flash = 0; g_thiefWnd = nullptr;
            STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
            std::wstring cmd = t.cmd;
            if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                wprintf(L"  cannot start %s (%lu)\n", t.cmd.c_str(), GetLastError()); continue;
            }
            Pump(5000);   // focussim thieves act after 1.5 s and close themselves after 2.5 s more
            bool front = GetForegroundWindow() == g_victim;
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 0);   // only our own child
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            wprintf(L"%-6s | %-24s | %-6s | %-12s | %-6d | %s\n", lock ? L"LOCK" : L"none", t.name, g_stole ? L"YES" : L"no",
                    g_above ? L"YES" : L"no", g_flash, front ? L"yes" : L"NO");
        }
    }
    LockSetForegroundWindow(LSFW_UNLOCK);
    UnhookWinEvent(hk);
    DeregisterShellHookWindow(g_victim);
    DestroyWindow(g_victim);
    wprintf(L"\nFocusGuard: %s\n", Pipe(L"RESUME").c_str());
    return 0;
}
