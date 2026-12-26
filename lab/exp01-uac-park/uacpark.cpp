// exp01: park the UAC prompt (consent.exe) as soon as it appears, give focus back to the
// user's window, restore the prompt after N seconds. Logs to uacpark.log next to the exe.
//   uacpark.exe <hide|offscreen|minimize|deactivate|deactivate-notop> <hold_seconds> [deny_after_restore_sec] [logfile] [shotdir]
// deactivate*: exp02, the FINAL behaviour: leave the prompt open, only take the focus back
// (as if the user clicked elsewhere); -notop also drops TOPMOST so it can sit behind.
// deny_after_restore_sec > 0: lab automation closes the TEST prompt by terminating consent.exe
// (= the user answered No). FocusGuard must never approve a prompt on the user's behalf.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <share.h>
#include <string>

static FILE* g_log = nullptr;
static std::wstring g_mode = L"hide";
static UINT g_holdSec = 60;
static HWND g_consent = nullptr, g_userFg = nullptr;
static RECT g_origRect{};
static DWORD g_t0 = 0;
static UINT_PTR g_timer = 0;
static UINT g_denySec = 0;
static std::wstring g_shotDir;
static int g_regrabs = 0;

static bool IsDeactivate() { return g_mode.rfind(L"deactivate", 0) == 0; }

static void Log(const wchar_t* fmt, ...)
{
    wchar_t buf[1024];
    va_list ap; va_start(ap, fmt); vswprintf_s(buf, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t line[1100];
    swprintf_s(line, L"%02d:%02d:%02d.%03d  %s", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);
    wprintf(L"%s\n", line);
    if (g_log) { fwprintf(g_log, L"%s\n", line); fflush(g_log); }
}

static std::wstring ExeOf(HWND h)
{
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    std::wstring name;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[MAX_PATH]; DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) { name = b; name = name.substr(name.find_last_of(L'\\') + 1); }
        CloseHandle(p);
    }
    return name;
}

// From High integrity OpenProcess(consent.exe) fails (exe name empty), so also match the
// window class seen in run A (17:40): "Credential Dialog Xaml Host".
static bool IsConsent(HWND h)
{
    wchar_t cls[64] = L""; GetClassNameW(h, cls, 64);
    return _wcsicmp(ExeOf(h).c_str(), L"consent.exe") == 0 || wcscmp(cls, L"Credential Dialog Xaml Host") == 0;
}

static std::wstring MyIntegrity()
{
    HANDLE tok; DWORD len = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return L"?";
    GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
    std::wstring r = L"?";
    if (auto* til = (TOKEN_MANDATORY_LABEL*)LocalAlloc(LPTR, len)) {
        if (GetTokenInformation(tok, TokenIntegrityLevel, til, len, &len)) {
            DWORD rid = *GetSidSubAuthority(til->Label.Sid, *GetSidSubAuthorityCount(til->Label.Sid) - 1);
            r = rid >= SECURITY_MANDATORY_SYSTEM_RID ? L"System" : rid >= SECURITY_MANDATORY_HIGH_RID ? L"High"
              : rid >= SECURITY_MANDATORY_MEDIUM_RID ? L"Medium" : L"Low";
        }
        LocalFree(til);
    }
    CloseHandle(tok);
    return r;
}

static void Screenshot(const wchar_t* tag)
{
    if (g_shotDir.empty()) return;
    // privacy: only the UAC card (centered on the primary monitor), never the whole screen
    // shortcut: card size measured on this PC (454x365 px at 3840x2160), measure the card via UIA if the lab moves
    int cx = GetSystemMetrics(SM_CXSCREEN) / 2, cy = GetSystemMetrics(SM_CYSCREEN) / 2;
    int x = cx - 227, y = cy - 188, w = 454, h = 365;
    HDC scr = GetDC(nullptr), mem = CreateCompatibleDC(scr);
    HBITMAP bmp = CreateCompatibleBitmap(scr, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, scr, x, y, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, old);
    CLSID png{}; UINT n = 0, sz = 0;
    Gdiplus::GetImageEncodersSize(&n, &sz);
    std::wstring file = g_shotDir + L"\\" + tag + L".png";
    if (auto* enc = (Gdiplus::ImageCodecInfo*)malloc(sz)) {
        Gdiplus::GetImageEncoders(n, sz, enc);
        for (UINT i = 0; i < n; ++i) if (!wcscmp(enc[i].MimeType, L"image/png")) png = enc[i].Clsid;
        free(enc);
        Gdiplus::Bitmap img(bmp, nullptr);
        Log(L"SCREENSHOT %s -> %s (status %d)", tag, file.c_str(), (int)img.Save(file.c_str(), &png));
    }
    DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, scr);
}

// true if a is above b in the global z-order
static bool IsAbove(HWND a, HWND b)
{
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == a) return true;
        if (h == b) return false;
    }
    return false;
}

static void ZReport(const wchar_t* tag)
{
    if (!IsWindow(g_consent)) return;
    wchar_t t[80] = L""; GetWindowTextW(g_userFg, t, 80);
    Log(L"Z %s: consent topmost=%d visible=%d above_user_window=%d foreground_is_user=%d user=\"%s\" regrabs=%d",
        tag, (GetWindowLongW(g_consent, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0, IsWindowVisible(g_consent),
        IsAbove(g_consent, g_userFg), GetForegroundWindow() == g_userFg, t, g_regrabs);
}

static bool ForceForeground(HWND h)
{
    DWORD fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId();
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, TRUE);
    BOOL ok = SetForegroundWindow(h);
    BringWindowToTop(h);
    if (fgThread && fgThread != me) AttachThreadInput(me, fgThread, FALSE);
    // activation is asynchronous (F6): poll briefly before reporting
    for (int i = 0; i < 20 && GetForegroundWindow() != h; ++i) Sleep(5);
    return ok && GetForegroundWindow() == h;
}

static void CALLBACK OnTimer(HWND, UINT, UINT_PTR, DWORD)
{
    KillTimer(nullptr, g_timer); g_timer = 0;
    if (!IsWindow(g_consent)) { Log(L"RESTORE: consent window no longer exists after %lu ms (timeout/closed)", GetTickCount() - g_t0); return; }
    BOOL ok = TRUE;
    if (g_mode == L"hide") ok = ShowWindow(g_consent, SW_SHOW) || IsWindowVisible(g_consent);
    else if (g_mode == L"offscreen") ok = SetWindowPos(g_consent, HWND_TOPMOST, g_origRect.left, g_origRect.top, 0, 0, SWP_NOSIZE | SWP_SHOWWINDOW);
    else if (g_mode == L"minimize") ok = ShowWindow(g_consent, SW_RESTORE) || TRUE;
    DWORD err = GetLastError();
    bool fg = ForceForeground(g_consent);   // deactivate*: same as the user clicking it in the taskbar
    Log(L"RESTORE after %lu ms: action=%d (err %lu) visible=%d foreground=%d -> answer NO now",
        GetTickCount() - g_t0, ok, ok ? 0 : err, IsWindowVisible(g_consent), fg);
    if (g_denySec)
        SetTimer(nullptr, 0, g_denySec * 1000, [](HWND, UINT, UINT_PTR id, DWORD) {
            KillTimer(nullptr, id);
            if (!IsWindow(g_consent)) return;
            DWORD pid = 0; GetWindowThreadProcessId(g_consent, &pid);
            HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            BOOL ok = p && TerminateProcess(p, 1);
            Log(L"AUTO-DENY (lab): terminated consent.exe pid=%lu ok=%d err=%lu", pid, ok, ok ? 0 : GetLastError());
            if (p) CloseHandle(p);
        });
}

static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD)
{
    if (!h || obj != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (ev == EVENT_SYSTEM_FOREGROUND) {
        std::wstring exe = ExeOf(h);
        wchar_t t[80] = L""; GetWindowTextW(h, t, 80);
        Log(L"FOREGROUND -> %s \"%s\"", exe.c_str(), t);
        if (!IsConsent(h)) g_userFg = h;
        else if (g_consent && g_timer && g_userFg) {   // consent grabbed focus back while parked
            ++g_regrabs;
            Log(L"  consent took foreground while parked -> giving it back to user: %d", ForceForeground(g_userFg));
        }
        return;
    }
    if (ev == EVENT_OBJECT_DESTROY && h == g_consent) { Log(L"consent window destroyed after %lu ms", GetTickCount() - g_t0); PostQuitMessage(0); return; }
    if (ev != EVENT_OBJECT_SHOW || g_consent || GetAncestor(h, GA_ROOT) != h) return;
    if (!IsConsent(h)) return;

    g_consent = h; g_t0 = GetTickCount();
    DWORD cpid = 0; GetWindowThreadProcessId(h, &cpid);
    Log(L"consent pid=%lu exe=\"%s\"", cpid, ExeOf(h).c_str());
    wchar_t cls[128] = L"", title[128] = L""; GetClassNameW(h, cls, 128); GetWindowTextW(h, title, 128);
    GetWindowRect(h, &g_origRect);
    Log(L"CONSENT SHOWN hwnd=%p class=%s title=\"%s\" rect=(%ld,%ld)-(%ld,%ld) style=%08lx ex=%08lx fg_is_consent=%d",
        h, cls, title, g_origRect.left, g_origRect.top, g_origRect.right, g_origRect.bottom,
        GetWindowLongW(h, GWL_STYLE), GetWindowLongW(h, GWL_EXSTYLE), GetForegroundWindow() == h);

    SetLastError(0);
    BOOL ok;
    if (g_mode == L"hide") ok = ShowWindow(h, SW_HIDE), ok = !IsWindowVisible(h);
    else if (g_mode == L"offscreen") ok = SetWindowPos(h, HWND_BOTTOM, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    else if (g_mode == L"minimize") ok = ShowWindow(h, SW_MINIMIZE), ok = IsIconic(h);
    else if (g_mode == L"deactivate-notop") ok = SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    else ok = TRUE;   // deactivate: do not touch the prompt at all
    DWORD err = GetLastError();
    bool back = g_userFg && ForceForeground(g_userFg);
    Log(L"PARK mode=%s ok=%d err=%lu visible=%d -> user window back in front=%d (after %lu ms)",
        g_mode.c_str(), ok, err, IsWindowVisible(h), back, GetTickCount() - g_t0);
    g_timer = SetTimer(nullptr, 0, g_holdSec * 1000, OnTimer);
    if (IsDeactivate()) {
        SetTimer(nullptr, 0, 300, [](HWND, UINT, UINT_PTR id, DWORD) { KillTimer(nullptr, id); ZReport(L"+300ms"); Screenshot(L"shot-300ms"); });
        SetTimer(nullptr, 0, 5000, [](HWND, UINT, UINT_PTR id, DWORD) { KillTimer(nullptr, id); ZReport(L"+5s"); Screenshot(L"shot-5s"); });
    }
}

int wmain(int argc, wchar_t** argv)
{
    if (argc >= 2) g_mode = argv[1];
    if (argc >= 3) g_holdSec = (UINT)_wtoi(argv[2]);
    if (argc >= 4) g_denySec = (UINT)_wtoi(argv[3]);
    wchar_t path[MAX_PATH]; GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring log = path; log = log.substr(0, log.find_last_of(L'\\') + 1) + L"uacpark.log";
    if (argc >= 5) log = argv[4];
    if (argc >= 6) g_shotDir = argv[5];
    ShowWindow(GetConsoleWindow(), SW_HIDE);   // exp01: a visible elevated console stole the foreground (F6)
    Gdiplus::GdiplusStartupInput gsi; ULONG_PTR gtok = 0; Gdiplus::GdiplusStartup(&gtok, &gsi, nullptr);
    g_log = _wfsopen(log.c_str(), L"a, ccs=UTF-8", _SH_DENYWR);

    DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session);
    Log(L"=== uacpark mode=%s hold=%us integrity=%s session=%lu", g_mode.c_str(), g_holdSec, MyIntegrity().c_str(), session);
    g_userFg = GetForegroundWindow();
    if (g_userFg == GetConsoleWindow()) g_userFg = nullptr;

    HWINEVENTHOOK h1 = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HWINEVENTHOOK h2 = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_SHOW, nullptr, OnEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (!h1 || !h2) { Log(L"hook failed %lu", GetLastError()); return 1; }
    Log(L"waiting for consent.exe (max 10 min)... trigger: focussim.exe uac");
    SetTimer(nullptr, 0, 10 * 60 * 1000, [](HWND, UINT, UINT_PTR, DWORD) { Log(L"10 min elapsed, exiting"); PostQuitMessage(0); });

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    UnhookWinEvent(h1); UnhookWinEvent(h2);
    Log(L"=== end");
    if (g_log) fclose(g_log);
    return 0;
}
