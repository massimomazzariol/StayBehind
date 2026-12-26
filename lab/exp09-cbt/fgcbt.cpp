// exp09 hook DLL: loaded ONLY into the threads the probe targets (thread-specific WH_CBT, never global).
// Lab rule: every top-level window is created right below the victim and any activation of a window
// other than the victim is refused (the window stays behind and flashes in the taskbar).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#pragma data_seg(".fgshared")
HWND g_victim = nullptr;   // shared by every process that loads this DLL
LONG g_vetoed = 0, g_born = 0;
#pragma data_seg()
#pragma comment(linker, "/SECTION:.fgshared,RWS")

extern "C" __declspec(dllexport) void SetVictim(HWND h) { g_victim = h; g_vetoed = g_born = 0; }
extern "C" __declspec(dllexport) LONG Vetoed() { return g_vetoed; }
extern "C" __declspec(dllexport) LONG BornBehind() { return g_born; }

extern "C" __declspec(dllexport) LRESULT CALLBACK CbtProc(int code, WPARAM wp, LPARAM lp)
{
    HWND victim = g_victim;
    if (victim && IsWindow(victim)) {
        if (code == HCBT_CREATEWND) {
            auto* c = reinterpret_cast<CBT_CREATEWNDW*>(lp);
            if (!(c->lpcs->style & WS_CHILD)) { c->hwndInsertAfter = victim; InterlockedIncrement(&g_born); }
        } else if (code == HCBT_ACTIVATE && reinterpret_cast<HWND>(wp) != victim) {
            HWND h = reinterpret_cast<HWND>(wp);
            InterlockedIncrement(&g_vetoed);
            SetWindowPos(h, victim, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            FLASHWINFO fi{ sizeof(fi), h, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0 };
            FlashWindowEx(&fi);
            return 1;   // activation refused
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// v3: run 2 showed thieves drawn above the victim for an instant (shown on top, then sent back on HCBT_ACTIVATE).
// Fix the z-order BEFORE Windows applies it: in WM_WINDOWPOSCHANGING the WINDOWPOS the thread is about to apply is
// redirected to "right below the victim". shortcut: writing through CWPSTRUCT.lParam is undocumented, measured here.
#pragma data_seg(".fgshared2")
LONG g_zfixShared = 0;
#pragma data_seg()
#pragma comment(linker, "/SECTION:.fgshared2,RWS")
extern "C" __declspec(dllexport) LONG ZFixed() { return g_zfixShared; }
extern "C" __declspec(dllexport) void ResetZ() { g_zfixShared = 0; }

extern "C" __declspec(dllexport) LRESULT CALLBACK CwpProc(int code, WPARAM wp, LPARAM lp)
{
    HWND victim = g_victim;
    if (code == HC_ACTION && victim && IsWindow(victim)) {
        auto* c = reinterpret_cast<CWPSTRUCT*>(lp);
        if (c->message == WM_WINDOWPOSCHANGING && c->hwnd != victim && GetAncestor(c->hwnd, GA_ROOT) == c->hwnd) {
            auto* pos = reinterpret_cast<WINDOWPOS*>(c->lParam);
            if (!(pos->flags & SWP_NOZORDER) && pos->hwndInsertAfter != victim) {
                pos->hwndInsertAfter = victim;
                InterlockedIncrement(&g_zfixShared);
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
