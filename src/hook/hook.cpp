// StayBehindHook.dll: loaded ONLY into the GUI threads the agent targets with thread-specific hooks
// (never a global hook, never into games / anti-cheats / UAC / the shell; see agent.cpp HookThread). Uses only
// documented hooks (F29-F31, lab exp09): Windows asks before activating a window; the agent answers.
// Fail-open: if the agent does not answer, nothing is blocked. No CRT state, no allocations.
#include "../common/common.h"

// the agent's decision window, in a memory block only the agent (SYSTEM) can write; apps map it read-only. Not a
// shared DLL section: any program could load the DLL and point every hooked app, elevated ones too, elsewhere (agy #1)
static volatile LONG* g_slot = nullptr;

static HWND Agent()
{
    if (!g_slot) {   // once per process; a second thread racing here maps a second view, harmless
        DWORD s = 0; ProcessIdToSessionId(GetCurrentProcessId(), &s);
        wchar_t name[64]; wsprintfW(name, fg::kAgentSlot, s);
        if (HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, name)) {
            g_slot = static_cast<volatile LONG*>(MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(LONG)));
            CloseHandle(m);   // the view keeps it alive
        }
    }
    return g_slot ? static_cast<HWND>(LongToHandle(*g_slot)) : nullptr;
}

// time of the last WM_HOTKEY this thread received (a shortcut the user pressed for this app, e.g. PrtSc for a
// screenshot tool); 0 = none since the last activation question
static thread_local DWORD t_hotkeyTime = 0;
static thread_local bool t_hotkey = false;

#ifndef _WIN64   // 32-bit build: plain export names, as the host looks them up
#pragma comment(linker, "/EXPORT:CbtProc=_CbtProc@12")
#pragma comment(linker, "/EXPORT:GetMsgProc=_GetMsgProc@12")
#endif

static bool InThisProcess(HWND h)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}


// marks a window this DLL created at the bottom, until its first answered activation
static const wchar_t kNewProp[] = L"StayBehindNew";

static bool Above(HWND h, HWND below)   // h is higher than below in the z-order
{
    for (HWND w = GetWindow(h, GW_HWNDNEXT); w; w = GetWindow(w, GW_HWNDNEXT)) if (w == below) return true;
    return false;
}

extern "C" __declspec(dllexport) LRESULT CALLBACK GetMsgProc(int code, WPARAM wp, LPARAM lp)
{
    auto* m = reinterpret_cast<MSG*>(lp);
    if (code == HC_ACTION && wp == PM_REMOVE && m->message == WM_HOTKEY) { t_hotkey = true; t_hotkeyTime = m->time; }
    return CallNextHookEx(nullptr, code, wp, lp);
}

extern "C" __declspec(dllexport) LRESULT CALLBACK CbtProc(int code, WPARAM wp, LPARAM lp)
{
    if (code != HCBT_CREATEWND && code != HCBT_ACTIVATE) return CallNextHookEx(nullptr, code, wp, lp);
    HWND agent = Agent();   // nullptr while paused or stopped: both paths pass through (audit #12)
    if (code == HCBT_CREATEWND && agent) {
        // a new app window from a background app is created below every other window, never on top: not even
        // visible beside the window in use (user's choice). If the agent then allows its activation, Windows brings
        // it forward as usual
        auto* c = reinterpret_cast<CBT_CREATEWNDW*>(lp);
        const LONG style = c->lpcs->style, ex = c->lpcs->dwExStyle;
        HWND fg = GetForegroundWindow();
        if (!(style & WS_CHILD) && (style & WS_CAPTION) == WS_CAPTION && !(ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW)) &&
            fg && !InThisProcess(fg)) {
            // an owned window (dialog) goes right above its owner, never below it: the window above the owner,
            // or the top of the normal band when only topmost windows are above it (after one it would turn topmost)
            HWND after = HWND_BOTTOM;
            if (HWND owner = c->lpcs->hwndParent) {
                after = GetWindow(owner, GW_HWNDPREV);
                if (!after || (GetWindowLongW(after, GWL_EXSTYLE) & WS_EX_TOPMOST)) after = HWND_TOP;
            }
            c->hwndInsertAfter = after;
            if (after == HWND_BOTTOM) SetPropW(reinterpret_cast<HWND>(wp), kNewProp, reinterpret_cast<HANDLE>(1));
        }
    } else if (code == HCBT_ACTIVATE && agent) {
        HWND h = reinterpret_cast<HWND>(wp);
        if (GetAncestor(h, GA_ROOT) != h) return CallNextHookEx(nullptr, code, wp, lp);   // a child: keeps the shortcut (agy #10)
        // the agent's question: which window, and the time of a shortcut pressed for this app, if any
        const UINT ask = t_hotkey ? fg::WM_FG_ASKHOT : fg::WM_FG_ASK;
        const LPARAM hotkey = t_hotkey ? (LPARAM)t_hotkeyTime : 0;
        t_hotkey = false;
        DWORD_PTR user = 0;
        // cap = hung-agent guard only (fail-open: the activation goes ahead). SMTO_BLOCK: no other message is served
        // inside this callback, so the agent's sync message lands only after the refusal is complete (audit #2)
        const bool answered = SendMessageTimeoutW(agent, ask, wp, hotkey, SMTO_ABORTIFHUNG | SMTO_BLOCK, fg::kAskCapMs, &user);
        // new only until its first answered activation: a window you have used must not go to the bottom later
        const bool isNew = answered && RemovePropW(h, kNewProp);
        if (answered && user) {
            // a window born in the background goes below every other window (user's choice, see HCBT_CREATEWND). One
            // already on screen only goes right behind the user's window, if above it: a page that reloads must not
            // send the browser to the bottom (live test 2026-12-18). Topmost status is lost on the way (documented)
            const UINT f = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
            HWND u = reinterpret_cast<HWND>(user);
            if (isNew) SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, f);
            else if (Above(h, u))
                SetWindowPos(h, (GetWindowLongW(u, GWL_EXSTYLE) & WS_EX_TOPMOST) ? HWND_NOTOPMOST : u, 0, 0, 0, 0, f);
            FLASHWINFO fi{ sizeof(fi), h, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
            FlashWindowEx(&fi);
            return 1;   // activation refused: the window stays behind and flashes in the taskbar
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved)
{
    // unhooked: the app unloads the DLL, the view goes with it (not at process exit: the process frees all anyway)
    if (reason == DLL_PROCESS_DETACH && !reserved && g_slot) UnmapViewOfFile(const_cast<LONG*>(g_slot));
    return TRUE;
}
