// FocusGuard step 0: log every foreground change with the user input that preceded it.
// Output: console + focuslog.csv next to the exe. Run elevated to also see input while
// elevated windows (UAC, admin apps) are in front (UIPI blocks LL hooks otherwise).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <share.h>
#include <string>

static FILE* g_csv = nullptr;
static DWORD g_lastKeyTick = 0, g_lastKeyVk = 0;
static DWORD g_lastClickTick = 0;
static HWND g_lastClickRoot = nullptr;
static HWND g_prevFg = nullptr;

static std::wstring ExeOf(HWND h)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    std::wstring name = L"?";
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, buf, &n)) {
            name = buf;
            name = name.substr(name.find_last_of(L'\\') + 1);
        }
        CloseHandle(p);
    }
    return name + L":" + std::to_wstring(pid);
}

static std::wstring Csv(std::wstring s)
{
    for (auto& c : s) if (c == L'"' || c == L'\r' || c == L'\n') c = L' ';
    return L"\"" + s + L"\"";
}

static LRESULT CALLBACK KeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        if (!(k->flags & LLKHF_INJECTED)) { g_lastKeyTick = k->time; g_lastKeyVk = k->vkCode; }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN)) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        if (!(m->flags & LLMHF_INJECTED)) {
            g_lastClickTick = m->time;
            g_lastClickRoot = GetAncestor(WindowFromPoint(m->pt), GA_ROOT);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObj, LONG, DWORD, DWORD evTime)
{
    if (!hwnd || idObj != OBJID_WINDOW) return;
    wchar_t title[256] = L"", cls[128] = L"";
    GetWindowTextW(hwnd, title, 256);
    GetClassNameW(hwnd, cls, 128);
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t ts[32];
    swprintf_s(ts, L"%02d:%02d:%02d.%03d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    long msKey = g_lastKeyTick ? (long)(evTime - g_lastKeyTick) : -1;
    long msClick = g_lastClickTick ? (long)(evTime - g_lastClickTick) : -1;
    bool clickedIt = g_lastClickRoot == GetAncestor(hwnd, GA_ROOT) && msClick >= 0 && msClick < 1500;

    std::wstring line = std::wstring(ts) + L"," + Csv(ExeOf(hwnd)) + L"," + Csv(title) + L"," + Csv(cls) + L","
        + Csv(g_prevFg ? ExeOf(g_prevFg) : L"") + L"," + std::to_wstring(msKey) + L"," + std::to_wstring(g_lastKeyVk)
        + L"," + std::to_wstring(msClick) + L"," + (clickedIt ? L"1" : L"0");
    fwprintf(g_csv, L"%s\n", line.c_str());
    fflush(g_csv);
    wprintf(L"%s\n", line.c_str());
    g_prevFg = hwnd;
}

int wmain()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring csv = path;
    csv = csv.substr(0, csv.find_last_of(L'\\') + 1) + L"focuslog.csv";
    bool fresh = GetFileAttributesW(csv.c_str()) == INVALID_FILE_ATTRIBUTES;
    // shared read so the CSV can be inspected while the logger runs
    g_csv = _wfsopen(csv.c_str(), L"a, ccs=UTF-8", _SH_DENYWR);
    if (!g_csv) { fwprintf(stderr, L"cannot open %s\n", csv.c_str()); return 1; }
    if (fresh) fwprintf(g_csv, L"time,new_exe,title,class,prev_exe,ms_since_key,last_vk,ms_since_click,clicked_new_window\n");

    HHOOK kb = SetWindowsHookExW(WH_KEYBOARD_LL, KeyProc, GetModuleHandleW(nullptr), 0);
    HHOOK ms = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(nullptr), 0);
    HWINEVENTHOOK ev = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0,
                                       WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!kb || !ms || !ev) { fwprintf(stderr, L"hook install failed: %lu\n", GetLastError()); return 1; }
    wprintf(L"FocusGuard logger running -> %s (Ctrl+C to stop)\n", csv.c_str());

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    UnhookWinEvent(ev); UnhookWindowsHookEx(ms); UnhookWindowsHookEx(kb);
    fclose(g_csv);
    return 0;
}
