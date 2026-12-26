// StayBehindTray: notification-area icon for the logged-on user (normal privileges). See ARCHITECTURE.md.
// It never writes the config: every change is a fixed command sent to the agent over \\.\pipe\StayBehind.
#include "../common/common.h"
#include <shellapi.h>
#include "tray.h"
#include "audio.h"
#include <commctrl.h>
#include <tlhelp32.h>
#include <algorithm>
#pragma comment(lib, "comctl32.lib")
// TaskDialog needs the version 6 common controls
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

using namespace fg;

static const UINT WM_TRAY = WM_APP + 1, WM_REFRESH = WM_APP + 2;
enum : UINT { ID_PAUSE = 1, ID_OPEN, ID_ABOUT, ID_EXIT, ID_ADD = 100, ID_DEL = 300 };   // + position
static const wchar_t kTrayClass[] = L"StayBehindTray";
static const UINT kMaxListed = 100;   // entries of the pause list shown in its menu
static NOTIFYICONDATAW g_nid{ sizeof(g_nid) };
static UINT g_taskbarCreated;
static HICON g_blue, g_red, g_yellow;   // resources 1, 2, 3: active, off (game / anti-cheat), paused

// English, or Italian when Windows is in Italian
const wchar_t* T(const wchar_t* en, const wchar_t* it)
{
    static const bool italian = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_ITALIAN;
    return italian ? it : en;
}

// "OK policy=normal paused=0", or empty if the agent is not running (game open, service stopped, ...)
std::wstring Send(const wchar_t* cmd)
{
    wchar_t reply[128] = L""; DWORD n = 0;
    if (!CallNamedPipeW(kPipeName, (void*)cmd, (DWORD)(wcslen(cmd) * sizeof(wchar_t)), reply, sizeof(reply) - sizeof(wchar_t),
                        &n, NMPWAIT_USE_DEFAULT_WAIT)) return L"";
    reply[n / sizeof(wchar_t)] = 0;
    return reply;
}

AgentState AskAgent()
{
    const std::wstring s = Send(L"STATUS");
    auto has = [&](const wchar_t* w) { return s.find(w) != std::wstring::npos; };
    return { !s.empty(), has(L"paused=1"), has(L"policy=strict"), has(L"debug=1") };
}

static std::wstring State(const wchar_t* key)   // written by the service; empty = none
{
    wchar_t g[260] = L"";
    GetPrivateProfileStringW(L"StayBehind", key, L"", g, 260, StatePath().c_str());
    return g;
}
static std::wstring RunningGame() { return State(L"game"); }

// "show who plays sound": only this icon uses it, so it is a setting of the user and not in config.ini
static const wchar_t kUserKey[] = L"Software\\StayBehind", kAudioValue[] = L"ShowSound";
bool AudioWanted()
{
    DWORD on = 0, n = sizeof(on);
    return RegGetValueW(HKEY_CURRENT_USER, kUserKey, kAudioValue, RRF_RT_REG_DWORD, nullptr, &on, &n) == ERROR_SUCCESS && on;
}
static bool GameOpen() { return !RunningGame().empty(); }   // next to a game nothing is looked at
static void ApplyAudio() { if (AudioWanted()) AudioStart(GameOpen); else AudioStop(); }
void WantAudio(bool wanted)
{
    const DWORD on = wanted;
    RegSetKeyValueW(HKEY_CURRENT_USER, kUserKey, kAudioValue, REG_DWORD, &on, sizeof(on));
    ApplyAudio();
}

// programs with a window on screen, one per exe path, for the pause list (pid to send, path)
static BOOL CALLBACK AddApp(HWND h, LPARAM lp)
{
    auto& apps = *reinterpret_cast<std::vector<std::pair<DWORD, std::wstring>>*>(lp);
    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) || (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) ||
        !GetWindowTextLengthW(h)) return TRUE;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    std::wstring path = Lower(ExePath(pid));
    if (path.empty() || pid == GetCurrentProcessId() || apps.size() >= ID_DEL - ID_ADD) return TRUE;
    for (auto& a : apps) if (a.second == path) return TRUE;
    apps.push_back({ pid, path });
    return TRUE;
}

const NOTIFYICONDATAW& Icon() { return g_nid; }

// colour from the files only (no pipe): red = a game / anti-cheat is open, StayBehind is off; yellow = paused;
// blue = active
static void UpdateTip()
{
    std::wstring game = RunningGame(), tip;
    if (!game.empty()) { g_nid.hIcon = g_red; tip = std::wstring(T(L"StayBehind: off (", L"StayBehind: spento (")) + game + L")"; }
    else if (GetPrivateProfileIntW(L"StayBehind", L"agent", 1, StatePath().c_str()) == 0) {   // written by the service
        g_nid.hIcon = g_red; tip = T(L"StayBehind: off after an error (see the log)", L"StayBehind: spento per un errore (vedi log)");
    }
    else if (LoadConfig().paused) { g_nid.hIcon = g_yellow; tip = T(L"StayBehind: paused", L"StayBehind: in pausa"); }
    else if (std::wstring by = State(L"paused_by"); !by.empty()) {
        g_nid.hIcon = g_yellow; tip = T(L"StayBehind: paused (", L"StayBehind: in pausa (") + by + T(L" is open)", L" aperto)");
    }
    else {
        g_nid.hIcon = g_blue;
        tip = LoadConfig().strict ? T(L"StayBehind: on (strict mode)", L"StayBehind: attivo (modalit\u00e0 rigorosa)") : T(L"StayBehind: on", L"StayBehind: attivo");
    }
    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
    g_nid.uFlags = NIF_TIP | NIF_ICON;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// event-driven: the service (state.ini) and the agent (config.ini, pause) write in this folder
static DWORD WINAPI Watch(void* wnd)
{
    HANDLE h = FindFirstChangeNotificationW(DataDir().c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    if (h == INVALID_HANDLE_VALUE) return 1;
    while (WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0) {
        PostMessageW((HWND)wnd, WM_REFRESH, 0, 0);
        FindNextChangeNotification(h);
    }
    return 0;
}

static HRESULT CALLBACK AboutLink(HWND, UINT n, WPARAM, LPARAM l, LONG_PTR)
{
    if (n == TDN_HYPERLINK_CLICKED) ShellExecuteW(nullptr, L"open", reinterpret_cast<const wchar_t*>(l), nullptr, nullptr, SW_SHOWNORMAL);
    return S_OK;
}

void ShowAbout(HWND wnd)
{
    static bool open = false;   // one at a time: the menu stays usable while it is up
    if (open) return;
    open = true;
    std::wstring title = std::wstring(L"StayBehind! ") + kVersion;
    std::wstring body = std::wstring(T(
        L"Windows decides what jumps to the front. StayBehind! lets you decide.\n\n"
        L"New windows wait their turn behind the one you are working in, and blink politely until you look at them. "
        L"Your typing goes where you are typing. Always.\n\n"
        L"Experimental software: it can have bugs, and it is not digitally signed yet.\n\n"
        L"Made in Italy with stubbornness and a lot of Monster Energy by Massimo Mazzariol.",
        L"Windows decide cosa salta davanti. StayBehind! lascia decidere a te.\n\n"
        L"Le finestre nuove aspettano il loro turno dietro quella su cui stai lavorando, e lampeggiano educatamente "
        L"finch\u00e9 non le guardi. Quello che scrivi va dove stai scrivendo. Sempre.\n\n"
        L"Software sperimentale: pu\u00f2 avere difetti, e non ha ancora una firma digitale.\n\n"
        L"Fatto in Italia con testardaggine e tanto Monster Energy da Massimo Mazzariol."));
    std::wstring footer = std::wstring(L"<a href=\"") + kProjectUrl + L"\">" + kProjectUrl + L"</a>  \u00b7  " +
                          T(L"Free software, Apache 2.0", L"Software libero, Apache 2.0");
    TASKDIALOGCONFIG c{ sizeof(c) };
    c.hwndParent = wnd;
    c.hInstance = GetModuleHandleW(nullptr);
    c.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    c.dwCommonButtons = TDCBF_OK_BUTTON;
    c.pszWindowTitle = title.c_str();
    c.pszMainIcon = MAKEINTRESOURCEW(1);   // the blue icon
    c.pszMainInstruction = title.c_str();
    c.pszContent = body.c_str();
    c.pszFooter = footer.c_str();
    c.pfCallback = AboutLink;
    TaskDialogIndirect(&c, nullptr, nullptr, nullptr);
    open = false;
}

// ---- menu look ----
// dark menus when Windows apps are dark. shortcut: no documented call does this for a plain menu; uxtheme ordinal 135
// (SetPreferredAppMode, 1 = follow the system) is the one everybody uses. If it goes away the menu is just light again
bool DarkMenu()
{
    static const auto setMode = reinterpret_cast<int(WINAPI*)(int)>(
        reinterpret_cast<void*>(GetProcAddress(LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), MAKEINTRESOURCEA(135))));
    DWORD light = 1, n = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &n);
    if (setMode) setMode(1);
    return setMode && !light;
}

// a menu picture of the small icon size, drawn by draw() on a transparent bitmap; the caller deletes it
template <class F> static HBITMAP Picture(F draw)
{
    const int size = GetSystemMetrics(SM_CXSMICON);
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB };
    DWORD* px = nullptr;
    HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
    if (!b) return nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ old = SelectObject(dc, b);
    draw(dc, size);
    GdiFlush();
    SelectObject(dc, old);
    DeleteDC(dc);
    return b;
}

static HBITMAP Glyph(wchar_t c, bool dark)   // from the Windows icon font
{
    HBITMAP b = Picture([&](HDC dc, int size) {
        for (const wchar_t* face : { L"Segoe Fluent Icons", L"Segoe MDL2 Assets" }) {   // Windows 11, 10
            HFONT f = CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
            HGDIOBJ old = SelectObject(dc, f);
            wchar_t got[LF_FACESIZE] = L""; GetTextFaceW(dc, LF_FACESIZE, got);
            const bool found = !_wcsicmp(got, face);
            if (found) {
                SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
                RECT r{ 0, 0, size, size };
                DrawTextW(dc, &c, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
            }
            SelectObject(dc, old); DeleteObject(f);
            if (found) break;
        }
    });
    // white on black = how much of each pixel is covered: that becomes the alpha of the text colour (premultiplied)
    DIBSECTION d{};
    if (b && GetObjectW(b, sizeof(d), &d)) {
        auto* px = static_cast<DWORD*>(d.dsBm.bmBits);
        const DWORD text = dark ? RGB(255, 255, 255) : GetSysColor(COLOR_MENUTEXT);
        for (int i = 0; i < d.dsBm.bmWidth * d.dsBm.bmHeight; ++i) {
            const DWORD a = px[i] & 0xFF;
            px[i] = a << 24 | GetRValue(text) * a / 255 << 16 | GetGValue(text) * a / 255 << 8 | GetBValue(text) * a / 255;
        }
    }
    return b;
}

size_t Suggestions()
{
    const auto allowed = LoadConfig().allowApps;
    const auto tries = LoadTries(TriesPath());
    return std::count_if(tries.begin(), tries.end(), [&](const Try& t) {
        return Suggested(t) && std::find(allowed.begin(), allowed.end(), t.path) == allowed.end(); });
}

// ticked = on the list (click removes it), then the open programs (click adds one)
void PauseMenu(HWND wnd, POINT at)
{
    const std::vector<std::wstring> list = LoadConfig().pauseApps;
    std::vector<std::pair<DWORD, std::wstring>> apps;
    EnumWindows(AddApp, reinterpret_cast<LPARAM>(&apps));
    HMENU m = CreatePopupMenu();
    for (size_t i = 0; i < list.size() && i < kMaxListed; ++i) AppendMenuW(m, MF_STRING | MF_CHECKED, ID_DEL + (UINT)i, FileOf(list[i]).c_str());
    if (!list.empty()) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < apps.size(); ++i)
        if (std::find(list.begin(), list.end(), apps[i].second) == list.end())
            AppendMenuW(m, MF_STRING, ID_ADD + (UINT)i, FileOf(apps[i].second).c_str());
    const UINT id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN, at.x, at.y, 0, wnd, nullptr);
    DestroyMenu(m);
    wchar_t cmd[40];
    if (id >= ID_DEL && id < ID_DEL + kMaxListed) { swprintf_s(cmd, L"UNPAUSEAPP %u", id - ID_DEL); Send(cmd); }
    else if (id >= ID_ADD && id < ID_DEL) { swprintf_s(cmd, L"PAUSEAPP %lu", apps[id - ID_ADD].first); Send(cmd); }
}

static void ShowMenu(HWND wnd)   // short: everything else is in the window
{
    const bool dark = DarkMenu();
    std::vector<HBITMAP> pictures;
    HMENU m = CreatePopupMenu();
    auto item = [&](UINT id, const wchar_t* text, HBITMAP b, bool on = true) {
        AppendMenuW(m, MF_STRING | (on ? 0 : MF_GRAYED), id, text);
        if (!b) return;
        MENUITEMINFOW mi{ sizeof(mi) }; mi.fMask = MIIM_BITMAP; mi.hbmpItem = b;
        SetMenuItemInfoW(m, id, FALSE, &mi);
        pictures.push_back(b);
    };
    const AgentState s = AskAgent();
    UpdateTip();
    std::wstring game = RunningGame();
    std::wstring off = game.empty() ? std::wstring(T(L"Not running (service stopped)", L"Non attivo (servizio fermo)"))
                                    : T(L"Off: ", L"Spento: ") + game + T(L" is open", L" aperto");
    std::wstring open = T(L"Open StayBehind", L"Apri StayBehind");
    if (const size_t n = Suggestions()) open += L" (" + std::to_wstring(n) + (n == 1 ? T(L" suggestion)", L" consiglio)") : T(L" suggestions)", L" consigli)"));
    // title: the icon and its state; a click opens "About"
    item(ID_ABOUT, g_nid.szTip, Picture([](HDC dc, int size) { DrawIconEx(dc, 0, 0, g_nid.hIcon, size, size, 0, nullptr, DI_NORMAL); }));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(ID_OPEN, open.c_str(), Glyph(L'\uE81C', dark));   // history
    SetMenuDefaultItem(m, ID_OPEN, FALSE);   // bold: what a left click on the icon does
    // shows what a click does (agent down: greyed, says why)
    item(ID_PAUSE, !s.up ? off.c_str() : s.paused ? T(L"Resume", L"Riprendi") : T(L"Pause", L"Pausa"),
         Glyph(s.paused ? L'\uE768' : L'\uE769', dark), s.up);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    item(ID_EXIT, T(L"Quit (turns StayBehind off completely)", L"Esci (spegne StayBehind del tutto)"), Glyph(L'\uE7E8', dark));   // power
    MENUINFO look{ sizeof(look) }; look.fMask = MIM_STYLE; look.dwStyle = MNS_CHECKORBMP;
    SetMenuInfo(m, &look);
    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(wnd);   // required for the menu to close when clicking elsewhere
    UINT id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, wnd, nullptr);
    DestroyMenu(m);
    for (HBITMAP b : pictures) DeleteObject(b);
    switch (id) {
    case ID_OPEN: OpenMainWindow(); break;
    case ID_PAUSE: Send(s.paused ? L"RESUME" : L"PAUSE"); UpdateTip(); break;
    case ID_ABOUT: ShowAbout(wnd); break;
    // no QUIT: the agent follows this process and quits once it is gone, so the service sees the icon already
    // closed and leaves StayBehind off
    case ID_EXIT: DestroyWindow(wnd); break;
    }
}

static void AddIcon(HWND wnd)
{
    g_nid.hWnd = wnd; g_nid.uID = 1; g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_blue;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    wcscpy_s(g_nid.szTip, L"StayBehind");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    UpdateTip();
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_TRAY && LOWORD(l) == WM_RBUTTONUP) { ShowMenu(h); return 0; }
    if (m == WM_TRAY && LOWORD(l) == WM_LBUTTONUP) { SetForegroundWindow(h); OpenMainWindow(); return 0; }   // first a window as old as the icon: the strict policy keeps new ones behind
    if (m == g_taskbarCreated) { AddIcon(h); AudioStop(); ApplyAudio(); return 0; }   // Explorer restarted: icon and colours back
    if (m == WM_REFRESH) { UpdateTip(); RefreshMainWindow(); return 0; }
    if (m == WM_DESTROY) { Shell_NotifyIconW(NIM_DELETE, &g_nid); PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static bool AgentRunning()
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(s, &pe); ok && !found; ok = Process32NextW(s, &pe)) found = !_wcsicmp(pe.szExeFile, kAgentExe);
    CloseHandle(s);
    return found;
}

// "/close", run by the installer: the open icon closes as with Quit, and the agent with it, before Windows Installer looks
// for files in use
static int CloseRunning()
{
    HWND w = FindWindowW(kTrayClass, nullptr);
    if (!w) return 0;
    PostMessageW(w, WM_CLOSE, 0, 0);
    // shortcut: looks again every 50 ms, a user process cannot wait on the agent (SYSTEM); it runs only during a setup
    for (const ULONGLONG end = GetTickCount64() + kAgentStopCapMs; GetTickCount64() < end; Sleep(50))
        if (!IsWindow(w) && !AgentRunning()) return 0;
    return 1;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int)
{
    if (!wcscmp(cmdLine, L"/close")) return CloseRunning();
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // sharp icon and menu on scaled screens
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\StayBehindTray");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    if (HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kStartEvent)) { SetEvent(ev); CloseHandle(ev); }   // undo an earlier Quit
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    HICON* icons[] = { &g_blue, &g_red, &g_yellow };
    for (int i = 0; i < 3; ++i)   // tray size, not 32 scaled
        *icons[i] = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(i + 1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                      GetSystemMetrics(SM_CYSMICON), 0);
    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = inst; wc.lpszClassName = kTrayClass;
    RegisterClassW(&wc);
    // hidden top-level window (not HWND_MESSAGE: message-only windows miss the TaskbarCreated broadcast)
    HWND wnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"StayBehind", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    AddIcon(wnd);
    Send(L"HELLO");   // the agent follows this process: icon closed (any way) = StayBehind off
    CloseHandle(CreateThread(nullptr, 0, Watch, wnd, 0, nullptr));
    ApplyAudio();
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (HWND w = MainWindow(); w && IsDialogMessageW(w, &msg)) continue;   // Tab, arrows, Esc
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
    AudioStop();
    CloseHandle(single);
    return 0;
}
