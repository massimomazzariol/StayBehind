// StayBehindHook32.exe: 32-bit helper of the agent. A 64-bit process cannot load a 32-bit DLL into 32-bit apps, so
// this process installs StayBehindHook32.dll in the 32-bit threads the agent picks (the agent decides; this only
// obeys). Started by the agent as SYSTEM, it accepts messages only from SYSTEM processes (UIPI) and exits with it.
// Same rules as the 64-bit side: thread-specific hooks only, never a global hook.
#include "../common/common.h"
#include <unordered_map>

using namespace fg;

struct ThreadHooks { HHOOK cbt, msg; ULONGLONG born; };
static std::unordered_map<DWORD, ThreadHooks> g_hooks;   // window thread only
static HOOKPROC g_cbt, g_getMsg;
static HMODULE g_dll;

static ULONGLONG ThreadBorn(DWORD tid)
{
    ULONGLONG r = 0; FILETIME c, e, k, u;
    if (HANDLE t = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
        if (GetThreadTimes(t, &c, &e, &k, &u)) r = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
        CloseHandle(t);
    }
    return r;
}

static void Unhook(ThreadHooks& h)
{
    if (h.cbt) UnhookWindowsHookEx(h.cbt);
    if (h.msg) UnhookWindowsHookEx(h.msg);
}

// expected = low 32 bits of the birth time the agent saw: a thread id reused since then is not the thread the agent
// judged eligible, so it is skipped
static void HookThread(DWORD tid, DWORD expected)
{
    ULONGLONG born = ThreadBorn(tid);
    if (!born || (DWORD)born != expected) return;
    auto it = g_hooks.find(tid);
    if (it != g_hooks.end()) {
        if (it->second.born == born) return;   // already hooked
        Unhook(it->second);                    // the thread id was reused
        g_hooks.erase(it);
    }
    if (g_hooks.size() >= kMaxTracked)   // size cap, not a timer: forget threads that ended
        for (auto i = g_hooks.begin(); i != g_hooks.end();) i = ThreadBorn(i->first) == i->second.born ? std::next(i) : g_hooks.erase(i);
    HHOOK cbt = SetWindowsHookExW(WH_CBT, g_cbt, g_dll, tid);
    HHOOK msg = cbt ? SetWindowsHookExW(WH_GETMESSAGE, g_getMsg, g_dll, tid) : nullptr;
    if (cbt) g_hooks[tid] = { cbt, msg, born };
}

static LRESULT CALLBACK WndProc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_FG_HOOK32) { HookThread((DWORD)wp, (DWORD)lp); return 0; }
    if (m == WM_DESTROY) {
        // the decision window is the agent's to clear: an old host closing late never touches a new agent's (agy #4)
        for (auto& [tid, h] : g_hooks) Unhook(h);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static DWORD WINAPI WatchAgent(void* p)   // the agent gone (any way) = this process goes too, hooks included
{
    auto* a = static_cast<HANDLE*>(p);
    WaitForSingleObject(a[0], INFINITE);
    PostMessageW(static_cast<HWND>(a[1]), WM_CLOSE, 0, 0);
    return 0;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int)
{
    // command line: <agent pid> <agent thread id to report to>
    DWORD agentPid = 0, agentThread = 0;
    if (swscanf_s(cmdLine, L"%lu %lu", &agentPid, &agentThread) != 2) return 1;
    HANDLE agent = OpenProcess(SYNCHRONIZE, FALSE, agentPid);
    if (!agent) return 2;
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dll = self; dll = dll.substr(0, dll.find_last_of(L'\\') + 1) + kHookDll32;
    g_dll = LoadLibraryW(dll.c_str());
    g_cbt = g_dll ? (HOOKPROC)GetProcAddress(g_dll, "CbtProc") : nullptr;
    g_getMsg = g_dll ? (HOOKPROC)GetProcAddress(g_dll, "GetMsgProc") : nullptr;
    if (!g_cbt || !g_getMsg) return 3;
    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = L"StayBehindHost32";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (!w) return 4;
    static HANDLE watch[2];   // static: the thread may outlive this frame on an early return (agy #5)
    watch[0] = agent; watch[1] = w;
    CloseHandle(CreateThread(nullptr, 0, WatchAgent, watch, 0, nullptr));
    if (!PostThreadMessageW(agentThread, WM_FG_HOSTREADY, reinterpret_cast<WPARAM>(w), 0)) return 5;
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    return 0;
}
