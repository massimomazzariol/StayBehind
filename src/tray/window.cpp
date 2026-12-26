// The icon's window: who came forward or tried to (from agent.log), the programs, the options. See ARCHITECTURE.md.
// Like the icon it only reads files and sends fixed commands to the agent.
#include "../common/common.h"
#include <shellapi.h>
#include <objidl.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include "tray.h"
#include "events.h"
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "gdi32.lib")

using namespace fg;

static const UINT WM_LOGS = WM_APP + 1;
static const wchar_t kMainClass[] = L"StayBehindMain";
// sizes at 100% scale
static const int kWidth = 1040, kHeight = 640, kMinWidth = 760, kMinHeight = 480, kMargin = 16, kGap = 8, kRow = 32,
                 kTabWidth = 116, kCard = 68, kCardLine = 16, kSwitchWidth = 40, kSwitchHeight = 20, kRound = 6, kMinFlex = 140, kButtonPad = 32, kFindHeight = 24, kListRow = 26;

static constexpr int PAGE_LOG = 0, PAGE_APPS = 1, PAGE_OPTIONS = 2, PAGES = 3;
enum : UINT { ID_TABS = 10, ID_FIND = 20, ID_TRIESONLY, ID_LIST, ID_LET, ID_PAUSEAPPS, ID_HINT,
              ID_ACTIVE = 30, ID_STRICT, ID_SOUND, ID_DEBUGMODE, ID_LOGS, ID_ABOUTBOX };

struct Look { COLORREF back, card, hot, line, text, dim, accent, amber, green, thumb; };
static const Look kDark { RGB(32, 32, 32), RGB(43, 43, 43), RGB(54, 54, 54), RGB(66, 66, 66), RGB(255, 255, 255), RGB(170, 170, 170),
                          RGB(76, 160, 255), RGB(255, 190, 90), RGB(110, 205, 130), RGB(20, 20, 20) };
static const Look kLight{ RGB(243, 243, 243), RGB(255, 255, 255), RGB(234, 234, 234), RGB(214, 214, 214), RGB(26, 26, 26), RGB(96, 96, 96),
                          RGB(0, 95, 184), RGB(157, 93, 0), RGB(15, 123, 15), RGB(255, 255, 255) };

struct Column { const wchar_t *en, *it; int width; };   // width 0 = takes what is left
static const Column kLogColumns[] = { { L"When", L"Quando", 130 }, { L"Program", L"Programma", 170 }, { L"What happened", L"Cosa \u00e8 successo", 190 },
                                      { L"Window", L"Finestra", 0 }, { L"Why", L"Perch\u00e9", 270 } };
static const Column kAppColumns[] = { { L"Program", L"Programma", 170 }, { L"Now", L"Adesso", 200 }, { L"Tries", L"Tentativi", 80 },
                                      { L"You opened it", L"Aperto da te", 100 }, { L"Last time", L"Ultima volta", 130 }, { L"Folder", L"Cartella", 0 } };

struct Option { UINT id; const wchar_t *en, *it, *enMore, *itMore; };   // more: one or more lines, the card grows with them
static const Option kOptions[] = {
    { ID_ACTIVE, L"StayBehind on", L"StayBehind attivo",
      L"Off = paused: windows can jump in front again, as in plain Windows.",
      L"Spento = in pausa: le finestre possono di nuovo passare davanti, come in Windows normale." },
    { ID_STRICT, L"Strict mode: what I start opens behind too", L"Modalit\u00e0 rigorosa: anche quello che avvio io si apre dietro",
      L"Example: you start a heavy program, it takes 20 seconds to open and you just wait.\n"
      L"Off: it opens in front. If you go back to writing meanwhile, it opens behind.\n"
      L"On: it opens behind in both cases and flashes in the taskbar, until you click it.",
      L"Esempio: avvii un programma pesante, ci mette 20 secondi ad aprirsi e tu aspetti.\n"
      L"Spenta: si apre davanti. Se intanto torni a scrivere altrove, si apre dietro.\n"
      L"Accesa: si apre dietro in tutti e due i casi e lampeggia nella barra, finch\u00e9 non ci clicchi." },
    { ID_SOUND, L"Show who plays sound", L"Mostra chi suona",
      L"A yellow line and a light on the taskbar icon of the program you are hearing.",
      L"Una riga gialla e una luce sull'icona, nella barra, del programma che stai sentendo." },
    { ID_DEBUGMODE, L"Debug mode", L"Modalit\u00e0 debug",
      L"Writes more in the log. Only needed to report a problem.",
      L"Scrive pi\u00f9 cose nel log. Serve solo per segnalare un problema." } };

// the agent's reasons (Allowed in agent.cpp), for people. One that is missing here is shown as the agent wrote it
static const struct { const wchar_t *log, *en, *it; } kReasons[] = {
    { L"user clicked it", L"You clicked it", L"Ci hai cliccato tu" },
    { L"user clicked the prompt", L"You clicked it", L"Ci hai cliccato tu" },
    { L"user navigation", L"You picked it (taskbar, Alt+Tab)", L"L'hai scelta tu (barra, Alt+Tab)" },
    { L"user navigation (prompt)", L"You picked it (taskbar, Alt+Tab)", L"L'hai scelta tu (barra, Alt+Tab)" },
    { L"back from Start/Search", L"Start closed, back where you were", L"Chiuso Start, sei tornato dov'eri" },
    { L"user window minimized/hidden", L"The window before it was closed or hidden", L"La finestra di prima era chiusa o ridotta" },
    { L"no user window yet", L"No window was in use before it", L"Prima non c'era nessuna finestra in uso" },
    { L"shortcut pressed for this app", L"You pressed its shortcut", L"Hai premuto la sua scorciatoia" },
    { L"owned by/owner of the user window", L"Part of the window you were using", L"Fa parte della finestra che usavi" },
    { L"launched from the user window", L"You started it from the window in use", L"L'hai avviato dalla finestra in uso" },
    { L"launched from Start/desktop/taskbar", L"You started it", L"L'hai avviato tu" },
    { L"file opened from Explorer in an app already running", L"You opened one of its files", L"Hai aperto un suo file" },
    { L"started by the UAC prompt you approved", L"You approved it in the admin prompt", L"L'hai approvato nella richiesta di amministratore" },
    { L"same app as the user window", L"Same program you were using", L"Stesso programma che stavi usando" },
    { L"same app as the window you just closed", L"Same program you had just closed a window of", L"Stesso programma della finestra appena chiusa" },
    { L"prompt for an app you just launched from Start/Explorer", L"For a program you had just started", L"Per un programma che avevi appena avviato" },
    { L"prompt for what you just launched in your window", L"For something you had just started", L"Per qualcosa che avevi appena avviato" },
    { L"next step of the prompt you just answered", L"Next step of the prompt you answered", L"Passo successivo della richiesta a cui hai risposto" },
    { L"on your list of programs always let through", L"On your list: always let through", L"\u00c8 nella tua lista: passa sempre" } };

struct App { std::wstring path; bool allowed = false, pauses = false, suggested = false; Try tried; };

static HWND g_main, g_ctl[PAGES][8];      // g_ctl: the controls of each page, null = end
static HWND g_log, g_apps, g_letLog, g_letApp, g_hintLog, g_hintApp, g_find;
static HFONT g_font, g_bold;
static HBRUSH g_backBrush, g_cardBrush;
static const Look* g_look = &kLight;
static int g_page;
static std::unique_ptr<EventLog> g_events;
static std::vector<size_t> g_shown;       // rows of the log page: positions in g_events, oldest first
static std::vector<App> g_programs;       // rows of the programs page
static std::vector<std::wstring> g_allowed;
static std::atomic<HWND> g_logsTo;        // told when the log folder changes; null = window closed
static std::atomic<bool> g_logsPending;

HWND MainWindow() { return g_main; }

static int Px(int at100) { return MulDiv(at100, (int)GetDpiForWindow(g_main), USER_DEFAULT_SCREEN_DPI); }
static std::wstring Text(HWND h) { std::wstring s((size_t)GetWindowTextLengthW(h) + 1, 0); s.resize((size_t)GetWindowTextW(h, s.data(), (int)s.size())); return s; }

static std::wstring When(ULONGLONG t, bool local, bool seconds)   // as Windows writes it for this user
{
    FILETIME u{ (DWORD)t, (DWORD)(t >> 32) }; SYSTEMTIME st{}, utc{};
    if (!t || !FileTimeToSystemTime(&u, &st)) return L"";
    if (!local) { utc = st; SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st); }
    wchar_t day[32] = L"", hour[32] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"ddd d", day, ARRAYSIZE(day), nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, seconds ? 0 : TIME_NOSECONDS, &st, nullptr, hour, ARRAYSIZE(hour));
    return std::wstring(day) + L", " + hour;
}

static std::wstring What(const LogEvent& e)
{
    const wchar_t* s = L"";
    switch (e.kind) {
    case LogEvent::Front: s = T(L"Came to the front", L"Passata davanti"); break;
    case LogEvent::Behind: s = T(L"Kept behind", L"Tenuta dietro"); break;
    case LogEvent::SentBack: s = T(L"Sent back behind", L"Rimandata dietro"); break;
    case LogEvent::Prompt: s = T(L"Admin prompt, keys kept", L"Richiesta admin, tasti salvi"); break;
    case LogEvent::On: s = T(L"StayBehind started", L"StayBehind avviato"); break;
    case LogEvent::Off: s = T(L"StayBehind stopped", L"StayBehind spento"); break;
    case LogEvent::Paused: s = T(L"Paused by you", L"In pausa, da te"); break;
    case LogEvent::Resumed: s = T(L"Resumed by you", L"Ripreso, da te"); break;
    case LogEvent::LetOn: s = T(L"Always let through", L"Da ora passa sempre"); break;
    case LogEvent::LetOff: s = T(L"No longer let through", L"Non passa pi\u00f9 sempre"); break;
    }
    return e.count > 1 ? s + (L" (\u00d7" + std::to_wstring(e.count) + L")") : s;
}

static std::wstring Why(const LogEvent& e)
{
    if (e.Try()) return e.why.empty() ? T(L"You were in another window", L"Stavi usando un'altra finestra") : T(L"You were in: ", L"Stavi usando: ") + e.why;
    for (auto& r : kReasons) if (e.why == r.log) return T(r.en, r.it);
    return e.why;
}

static std::wstring Status(const App& a)
{
    std::wstring s = a.allowed ? T(L"Always let through", L"Passa sempre") : a.suggested ? T(L"Kept behind, let it through?", L"Dietro, consigliato: fai passare")
                   : a.tried.tries ? T(L"Kept behind", L"Tenuto dietro") : L"";
    if (a.pauses) s += (s.empty() ? L"" : L", ") + std::wstring(T(L"pauses StayBehind", L"mette in pausa"));
    return s;
}

static std::wstring Cell(bool log, int row, int col)
{
    if (log) {
        if (row >= (int)g_shown.size()) return L"";
        const LogEvent& e = g_events->events[g_shown[g_shown.size() - 1 - row]];   // latest first
        switch (col) { case 0: return When(e.last, true, true); case 1: return e.exe; case 2: return What(e); case 3: return e.title; default: return Why(e); }
    }
    if (row >= (int)g_programs.size()) return L"";
    const App& a = g_programs[row];
    switch (col) {
    case 0: return FileOf(a.path);
    case 1: return Status(a);
    case 2: return a.tried.tries ? std::to_wstring(a.tried.tries) : L"";
    case 3: return a.tried.tries ? std::to_wstring(a.tried.reached) : L"";
    case 4: return When(a.tried.last, false, false);
    default: return a.path.substr(0, a.path.find_last_of(L'\\'));
    }
}

// ---- data ----
static int Selected(HWND list) { return ListView_GetNextItem(list, -1, LVNI_SELECTED); }
static void Select(HWND list, int row)
{
    ListView_SetItemState(list, -1, 0, LVIS_SELECTED);
    if (row >= 0) ListView_SetItemState(list, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

static const App* SelectedApp()   // of the page on screen: a log line has a name only, its path comes from the programs
{
    const bool log = g_page == PAGE_LOG;
    const int row = Selected(log ? g_log : g_apps);
    if (row < 0) return nullptr;
    if (!log) return row < (int)g_programs.size() ? &g_programs[row] : nullptr;
    const std::wstring name = Lower(Cell(true, row, 1));
    for (auto& a : g_programs) if (FileOf(a.path) == name && (a.allowed || a.tried.id)) return &a;
    return nullptr;
}

static void Place(HWND h, int x, int y, int w, int hh) { SetWindowPos(h, nullptr, x, y, w, hh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS); }

static void UpdateButton()   // "always let through" and the line beside it, for the selected row
{
    const bool log = g_page == PAGE_LOG;
    HWND button = log ? g_letLog : g_letApp, hint = log ? g_hintLog : g_hintApp;
    const App* a = SelectedApp();
    const bool can = a && (a->allowed || a->tried.id);
    const std::wstring text = can && a->allowed ? T(L"Stop letting it through", L"Non farlo pi\u00f9 passare") : T(L"Always let it through", L"Fai passare sempre");
    std::wstring line = Selected(log ? g_log : g_apps) < 0 ? T(L"Pick a program to always let it through.", L"Scegli un programma per farlo passare sempre.")
        : !can ? T(L"Only for programs that tried to jump in front this week.", L"Solo per i programmi che questa settimana hanno provato a passare davanti.")
        : a->allowed ? FileOf(a->path) + T(L" comes to the front whenever it wants, keyboard included.", L" passa davanti quando vuole, e si prende anche la tastiera.")
        : a->suggested ? FileOf(a->path) + T(L": you nearly always open it right after. Worth letting through.", L": lo apri quasi sempre subito dopo. Conviene farlo passare.")
        : FileOf(a->path) + T(L" is kept behind when it opens by itself.", L" resta dietro quando si apre da solo.");
    if (Text(button) != text) { SetWindowTextW(button, text.c_str()); InvalidateRect(button, nullptr, TRUE); }
    if (Text(hint) != line) SetWindowTextW(hint, line.c_str());
    if (!!IsWindowEnabled(button) != can) EnableWindow(button, can);
}

static void ShowRows(HWND list, size_t n)
{
    ListView_SetItemCountEx(list, (int)n, LVSICF_NOSCROLL);
    InvalidateRect(list, nullptr, FALSE);
}

static void FilterLog()
{
    const int row = Selected(g_log);   // stays on the same event while new ones come in
    const size_t kept = row >= 0 && row < (int)g_shown.size() ? g_shown[g_shown.size() - 1 - row] : SIZE_MAX;
    const std::wstring find = Lower(Text(g_find));
    const bool only = SendMessageW(GetDlgItem(g_main, ID_TRIESONLY), BM_GETCHECK, 0, 0) == BST_CHECKED;
    g_shown.clear();
    int again = -1;
    for (size_t i = 0; i < g_events->events.size(); ++i) {
        const LogEvent& e = g_events->events[i];
        if (only && !e.Try()) continue;
        if (!find.empty() && Lower(e.exe).find(find) == std::wstring::npos && Lower(e.title).find(find) == std::wstring::npos) continue;
        if (i == kept) again = (int)g_shown.size();
        g_shown.push_back(i);
    }
    ShowRows(g_log, g_shown.size());
    Select(g_log, again < 0 ? -1 : (int)g_shown.size() - 1 - again);
    UpdateButton();
}

static void LoadPrograms()
{
    const int row = Selected(g_apps);
    const std::wstring kept = row >= 0 && row < (int)g_programs.size() ? g_programs[row].path : L"";
    const Config c = LoadConfig();
    g_allowed = c.allowApps;
    g_programs.clear();
    auto find = [](const std::wstring& path) -> App& {
        for (auto& a : g_programs) if (a.path == path) return a;
        g_programs.push_back({ path });
        return g_programs.back();
    };
    for (auto& t : LoadTries(TriesPath())) find(t.path).tried = t;
    for (auto& p : c.allowApps) find(p).allowed = true;
    for (auto& p : c.pauseApps) find(p).pauses = true;
    for (auto& a : g_programs) a.suggested = !a.allowed && Suggested(a.tried);
    std::stable_sort(g_programs.begin(), g_programs.end(), [](const App& a, const App& b) {
        return a.suggested != b.suggested ? a.suggested : a.tried.last > b.tried.last; });
    ShowRows(g_apps, g_programs.size());
    int again = -1;
    for (size_t i = 0; i < g_programs.size(); ++i) if (g_programs[i].path == kept) again = (int)i;
    Select(g_apps, again);
    UpdateButton();
}

static void LoadOptions()
{
    const AgentState s = AskAgent();
    auto set = [&](UINT id, bool on, bool can) {
        HWND h = GetDlgItem(g_main, id);
        SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
        if (!!IsWindowEnabled(h) != can) EnableWindow(h, can);
        InvalidateRect(h, nullptr, FALSE);
    };
    set(ID_ACTIVE, s.up && !s.paused, s.up);
    set(ID_STRICT, s.strict, s.up);
    set(ID_SOUND, AudioWanted(), true);
    set(ID_DEBUGMODE, s.debug, s.up);
    EnableWindow(GetDlgItem(g_main, ID_PAUSEAPPS), s.up);
}

void RefreshMainWindow()
{
    if (!g_main) return;
    LoadPrograms();
    LoadOptions();
    InvalidateRect(g_main, nullptr, FALSE);   // icon and state at the top
}

static void ToggleLet()
{
    const App* a = SelectedApp();
    if (!a) return;
    const auto at = std::find(g_allowed.begin(), g_allowed.end(), a->path);
    const std::wstring cmd = a->allowed ? L"UNALLOWAPP " + std::to_wstring(at - g_allowed.begin()) : L"ALLOWTRY " + std::to_wstring(a->tried.id);
    Send(cmd.c_str());
    RefreshMainWindow();
}

// the agent adds a line or a try: event-driven, and only while the window is open something is read
static DWORD WINAPI WatchLogs(void*)
{
    HANDLE h = FindFirstChangeNotificationW(LogDir().c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME);
    if (h == INVALID_HANDLE_VALUE) return 1;
    while (WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0) {
        if (HWND w = g_logsTo; w && !g_logsPending.exchange(true) && !PostMessageW(w, WM_LOGS, 0, 0)) g_logsPending = false;
        FindNextChangeNotification(h);
    }
    return 0;
}

// ---- look ----
static Gdiplus::Color Paint(COLORREF c) { return Gdiplus::Color(GetRValue(c), GetGValue(c), GetBValue(c)); }

static void Rounded(HDC dc, RECT r, int radius, COLORREF fill, COLORREF line)
{
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const int d = radius * 2, w = r.right - r.left - 1, h = r.bottom - r.top - 1;
    Gdiplus::GraphicsPath p;
    p.AddArc(r.left, r.top, d, d, 180, 90); p.AddArc(r.left + w - d, r.top, d, d, 270, 90);
    p.AddArc(r.left + w - d, r.top + h - d, d, d, 0, 90); p.AddArc(r.left, r.top + h - d, d, d, 90, 90);
    p.CloseFigure();
    Gdiplus::SolidBrush b(Paint(fill)); g.FillPath(&b, &p);
    Gdiplus::Pen pen(Paint(line)); g.DrawPath(&pen, &p);
}

static void Switch(HDC dc, int x, int y, bool on, bool enabled)
{
    const int w = Px(kSwitchWidth), h = Px(kSwitchHeight), thumb = h * 3 / 5, in = (h - thumb) / 2;
    const COLORREF color = !enabled ? g_look->line : on ? g_look->accent : g_look->dim;
    Rounded(dc, { x, y, x + w, y + h }, (h - 1) / 2, on ? color : g_look->card, color);
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush b(Paint(on ? g_look->thumb : color));
    g.FillEllipse(&b, on ? x + w - in - thumb - 1 : x + in, y + in, thumb - 1, thumb - 1);
}

static void Write(HDC dc, const std::wstring& s, RECT r, COLORREF c, bool bold, UINT how = DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS)
{
    HGDIOBJ old = SelectObject(dc, bold ? g_bold : g_font);
    SetBkMode(dc, TRANSPARENT); SetTextColor(dc, c);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, how | DT_NOPREFIX);
    SelectObject(dc, old);
}

// real check boxes, radio buttons and buttons (keyboard and screen readers work), only painted here
static void DrawButton(const NMCUSTOMDRAW& d)
{
    const HWND h = d.hdr.hwndFrom;
    const UINT id = (UINT)d.hdr.idFrom;
    RECT r; GetClientRect(h, &r);
    HDC dc = CreateCompatibleDC(d.hdc);
    HBITMAP bmp = CreateCompatibleBitmap(d.hdc, r.right, r.bottom);
    HGDIOBJ old = SelectObject(dc, bmp);
    FillRect(dc, &r, g_backBrush);
    const bool on = SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED, enabled = IsWindowEnabled(h), hot = d.uItemState & CDIS_HOT,
               pressed = d.uItemState & CDIS_SELECTED;
    const COLORREF text = enabled ? g_look->text : g_look->dim;
    const std::wstring name = Text(h);
    const Option* o = std::find_if(std::begin(kOptions), std::end(kOptions), [&](auto& x) { return x.id == id; });
    if (id >= ID_TABS && id < ID_TABS + PAGES) {
        Write(dc, name, r, on || hot ? text : g_look->dim, on, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (on) { const int w = Px(28), y = r.bottom - Px(4), x = (r.right - w) / 2; Rounded(dc, { x, y, x + w, y + Px(3) + 1 }, Px(3) / 2, g_look->accent, g_look->accent); }
    }
    else if (o != std::end(kOptions)) {
        Rounded(dc, r, Px(kRound), hot ? g_look->hot : g_look->card, g_look->line);
        const int right = r.right - Px(kMargin) - Px(kSwitchWidth), mid = Px(kCard) / 2;
        Write(dc, name, { Px(kMargin), Px(10), right - Px(kGap), mid + Px(1) }, text, true);
        Write(dc, T(o->enMore, o->itMore), { Px(kMargin), mid + Px(4), right - Px(kGap), r.bottom - Px(6) }, g_look->dim, false, DT_END_ELLIPSIS);
        Switch(dc, right, (r.bottom - Px(kSwitchHeight)) / 2, on, enabled);
    }
    else if (id == ID_TRIESONLY) {
        Switch(dc, 0, (r.bottom - Px(kSwitchHeight)) / 2, on, enabled);
        Write(dc, name, { Px(kSwitchWidth) + Px(kGap), 0, r.right, r.bottom }, text, false);
    }
    else {
        Rounded(dc, r, Px(kRound), pressed ? g_look->back : hot && enabled ? g_look->hot : g_look->card, g_look->line);
        Write(dc, name, r, text, false, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if ((d.uItemState & CDIS_FOCUS) && !(SendMessageW(h, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        RECT f = r; InflateRect(&f, -Px(3), -Px(3));
        SetTextColor(dc, g_look->text); SetBkColor(dc, g_look->back);
        DrawFocusRect(dc, &f);
    }
    BitBlt(d.hdc, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old); DeleteObject(bmp); DeleteDC(dc);
}

static LRESULT DrawRow(NMLVCUSTOMDRAW& d)   // colour of "what happened" / "now"
{
    if (d.nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (d.nmcd.dwDrawStage == CDDS_ITEMPREPAINT) return CDRF_NOTIFYSUBITEMDRAW;
    if (d.nmcd.dwDrawStage != (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) return CDRF_DODEFAULT;
    const bool log = d.nmcd.hdr.hwndFrom == g_log;
    const size_t row = d.nmcd.dwItemSpec;
    d.clrText = g_look->text;
    if (log && row < g_shown.size()) {
        const LogEvent& e = g_events->events[g_shown[g_shown.size() - 1 - row]];
        if (d.iSubItem == 2) d.clrText = e.Try() ? g_look->amber : e.kind == LogEvent::Front ? g_look->green : g_look->dim;
        else if (d.iSubItem != 1) d.clrText = d.iSubItem == 3 ? g_look->text : g_look->dim;
    }
    if (!log && row < g_programs.size()) {
        const App& a = g_programs[row];
        if (d.iSubItem == 1) d.clrText = a.allowed ? g_look->green : a.suggested ? g_look->accent : g_look->amber;
        else if (d.iSubItem) d.clrText = g_look->dim;
    }
    return CDRF_NEWFONT;
}

static LRESULT CALLBACK ListProc(HWND h, UINT m, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR)   // its header has no dark look of its own
{
    if (m == WM_NOTIFY && reinterpret_cast<NMHDR*>(l)->code == NM_CUSTOMDRAW) {
        auto& d = *reinterpret_cast<NMCUSTOMDRAW*>(l);
        if (d.dwDrawStage == CDDS_PREPAINT) { FillRect(d.hdc, &d.rc, g_cardBrush); return CDRF_NOTIFYITEMDRAW; }
        if (d.dwDrawStage == CDDS_ITEMPREPAINT) {
            wchar_t t[64] = L""; HDITEMW i{}; i.mask = HDI_TEXT; i.pszText = t; i.cchTextMax = ARRAYSIZE(t);
            Header_GetItem(d.hdr.hwndFrom, d.dwItemSpec, &i);
            FillRect(d.hdc, &d.rc, g_cardBrush);
            RECT r = d.rc; r.left += Px(6);
            Write(d.hdc, t, r, g_look->dim, false);
            return CDRF_SKIPDEFAULT;
        }
    }
    return DefSubclassProc(h, m, w, l);
}

static void ApplyLook()
{
    const bool dark = DarkMenu();
    g_look = dark ? &kDark : &kLight;
    if (g_backBrush) DeleteObject(g_backBrush);
    if (g_cardBrush) DeleteObject(g_cardBrush);
    g_backBrush = CreateSolidBrush(g_look->back); g_cardBrush = CreateSolidBrush(g_look->card);
    const BOOL on = dark;
    DwmSetWindowAttribute(g_main, DWMWA_USE_IMMERSIVE_DARK_MODE, &on, sizeof(on));
    // shortcut: the dark theme names are not documented, everybody uses them; if they go away only the scroll bars turn light
    for (HWND list : { g_log, g_apps }) {
        SetWindowTheme(list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        SetWindowTheme(ListView_GetHeader(list), dark ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
        ListView_SetBkColor(list, g_look->card); ListView_SetTextBkColor(list, g_look->card); ListView_SetTextColor(list, g_look->text);
    }
    SetWindowTheme(g_find, dark ? L"DarkMode_CFD" : L"CFD", nullptr);
    RedrawWindow(g_main, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void MakeFonts()
{
    NONCLIENTMETRICSW n{ sizeof(n) };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(n), &n, 0, GetDpiForWindow(g_main));
    HFONT font = CreateFontIndirectW(&n.lfMessageFont);
    n.lfMessageFont.lfWeight = FW_SEMIBOLD;
    HFONT bold = CreateFontIndirectW(&n.lfMessageFont);
    EnumChildWindows(g_main, [](HWND h, LPARAM f) -> BOOL { SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE); return TRUE; }, (LPARAM)font);
    if (g_font) DeleteObject(g_font);
    if (g_bold) DeleteObject(g_bold);
    g_font = font; g_bold = bold;
}

// ---- layout ----
template <size_t N> static void Columns(HWND list, const Column (&c)[N], bool reset)   // the one without a width takes the rest
{
    RECT r; GetClientRect(list, &r);
    int left = r.right, flex = 0;
    for (int i = 0; i < (int)N; ++i) {
        if (!c[i].width) { flex = i; continue; }
        if (reset) ListView_SetColumnWidth(list, i, Px(c[i].width));
        left -= ListView_GetColumnWidth(list, i);
    }
    ListView_SetColumnWidth(list, flex, std::max(left, Px(kMinFlex)));
}

static int Wide(HWND h)   // of its text
{
    HDC dc = GetDC(h); HGDIOBJ old = SelectObject(dc, g_font);
    const std::wstring s = Text(h); SIZE z{}; GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &z);
    SelectObject(dc, old); ReleaseDC(h, dc);
    return z.cx;
}

static void Layout(bool resetColumns)
{
    RECT c; GetClientRect(g_main, &c);
    const int m = Px(kMargin), gap = Px(kGap), row = Px(kRow), w = c.right - 2 * m, top = m + row + gap, bottom = c.bottom - m - row;
    for (int i = 0; i < PAGES; ++i) Place(GetDlgItem(g_main, ID_TABS + i), m + i * Px(kTabWidth), m, Px(kTabWidth), row);
    // widest text the button can have, so it does not move when that changes
    const int let = Px(kButtonPad) + std::max({ Wide(g_letLog), Wide(g_letApp), Px(150) }), pause = Px(kButtonPad) + Wide(GetDlgItem(g_main, ID_PAUSEAPPS)),
              only = Px(kSwitchWidth) + 2 * gap + Wide(GetDlgItem(g_main, ID_TRIESONLY));
    Place(g_find, m, top + (row - Px(4) - Px(kFindHeight)) / 2, std::max(w - only - m, Px(kMinFlex)), Px(kFindHeight));
    Place(GetDlgItem(g_main, ID_TRIESONLY), c.right - m - only, top, only, row - Px(4));
    Place(g_log, m, top + row + gap, w, bottom - top - row - 2 * gap);
    Place(g_hintLog, m, bottom, w - let - gap, row);
    Place(g_letLog, c.right - m - let, bottom, let, row);
    Place(g_apps, m, top, w, bottom - top - gap);
    Place(g_hintApp, m, bottom, w - let - pause - 2 * gap, row);
    Place(GetDlgItem(g_main, ID_PAUSEAPPS), c.right - m - let - gap - pause, bottom, pause, row);
    Place(g_letApp, c.right - m - let, bottom, let, row);
    int y = top;
    for (auto& o : kOptions) {
        const std::wstring more = T(o.enMore, o.itMore);
        const int tall = Px(kCard) + (int)std::count(more.begin(), more.end(), L'\n') * Px(kCardLine);
        Place(GetDlgItem(g_main, o.id), m, y, w, tall);
        y += tall + gap;
    }
    int x = m;
    for (UINT id : { ID_LOGS, ID_ABOUTBOX }) { HWND h = GetDlgItem(g_main, id); const int bw = Px(kButtonPad) + Wide(h); Place(h, x, y + gap, bw, row); x += bw + gap; }
    for (HWND list : { g_log, g_apps }) {   // an empty picture is the only way to set the height of a row
        HIMAGELIST tall = ImageList_Create(1, Px(kListRow), ILC_COLOR32, 0, 0);
        if (HIMAGELIST old = ListView_SetImageList(list, tall, LVSIL_SMALL)) ImageList_Destroy(old);   // the list frees the last one
    }
    Columns(g_log, kLogColumns, resetColumns);
    Columns(g_apps, kAppColumns, resetColumns);
    InvalidateRect(g_main, nullptr, TRUE);
}

static void ShowPage(int page)
{
    g_page = page;
    for (int p = 0; p < PAGES; ++p) for (HWND h : g_ctl[p]) if (h) ShowWindow(h, p == page ? SW_SHOWNA : SW_HIDE);
    for (int p = 0; p < PAGES; ++p) SendMessageW(GetDlgItem(g_main, ID_TABS + p), BM_SETCHECK, p == page ? BST_CHECKED : BST_UNCHECKED, 0);
    Columns(g_log, kLogColumns, false); Columns(g_apps, kAppColumns, false);   // the scroll bar may have come or gone
    if (page != PAGE_OPTIONS) UpdateButton();
}

static HWND Add(int page, const wchar_t* cls, const wchar_t* text, DWORD style, UINT id)
{
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | style, 0, 0, 0, 0, g_main, (HMENU)(UINT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    for (HWND& slot : g_ctl[page]) if (!slot) { slot = h; break; }
    return h;
}

template <size_t N> static HWND AddList(int page, const wchar_t* name, const Column (&c)[N])
{
    HWND h = Add(page, WC_LISTVIEWW, name, WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, ID_LIST);
    ListView_SetExtendedListViewStyle(h, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
    for (int i = 0; i < (int)N; ++i) {
        LVCOLUMNW v{}; v.mask = LVCF_TEXT; v.pszText = const_cast<wchar_t*>(T(c[i].en, c[i].it));
        ListView_InsertColumn(h, i, &v);
    }
    SetWindowSubclass(h, ListProc, 0, 0);
    return h;
}

static void Create()
{
    memset(g_ctl, 0, sizeof(g_ctl));
    const wchar_t* tabs[PAGES] = { T(L"Log", L"Registro"), T(L"Programs", L"Programmi"), T(L"Options", L"Opzioni") };
    for (int i = 0; i < PAGES; ++i)
        CreateWindowExW(0, WC_BUTTONW, tabs[i], WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | (i ? 0 : WS_GROUP | WS_TABSTOP), 0, 0, 0, 0, g_main,
                        (HMENU)(UINT_PTR)(ID_TABS + i), GetModuleHandleW(nullptr), nullptr);
    g_find = Add(PAGE_LOG, WC_EDITW, L"", WS_GROUP | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL, ID_FIND);
    Edit_SetCueBannerTextFocused(g_find, T(L"Search a program or a window", L"Cerca un programma o una finestra"), TRUE);
    Add(PAGE_LOG, WC_BUTTONW, T(L"Only who tried by itself", L"Solo chi ci ha provato da solo"), WS_TABSTOP | BS_AUTOCHECKBOX, ID_TRIESONLY);
    g_log = AddList(PAGE_LOG, T(L"Log", L"Registro"), kLogColumns);
    g_hintLog = Add(PAGE_LOG, WC_STATICW, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, ID_HINT);
    g_letLog = Add(PAGE_LOG, WC_BUTTONW, T(L"Stop letting it through", L"Non farlo pi\u00f9 passare"), WS_TABSTOP, ID_LET);
    g_apps = AddList(PAGE_APPS, T(L"Programs", L"Programmi"), kAppColumns);
    g_hintApp = Add(PAGE_APPS, WC_STATICW, L"", SS_CENTERIMAGE | SS_ENDELLIPSIS | SS_NOPREFIX, ID_HINT);
    Add(PAGE_APPS, WC_BUTTONW, T(L"Pause while open...", L"Pausa quando \u00e8 aperto..."), WS_TABSTOP, ID_PAUSEAPPS);
    g_letApp = Add(PAGE_APPS, WC_BUTTONW, T(L"Stop letting it through", L"Non farlo pi\u00f9 passare"), WS_TABSTOP, ID_LET);
    for (auto& o : kOptions) Add(PAGE_OPTIONS, WC_BUTTONW, T(o.en, o.it), WS_TABSTOP | BS_AUTOCHECKBOX, o.id);
    Add(PAGE_OPTIONS, WC_BUTTONW, T(L"Open log folder", L"Apri cartella log"), WS_TABSTOP, ID_LOGS);
    Add(PAGE_OPTIONS, WC_BUTTONW, T(L"About", L"Informazioni"), WS_TABSTOP, ID_ABOUTBOX);
    MakeFonts();
    ApplyLook();
    Layout(true);
    g_events = std::make_unique<EventLog>(LogDir() + L"\\agent.log");
    LoadPrograms();
    g_events->Update();
    FilterLog();
    LoadOptions();
    ShowPage(PAGE_LOG);
}

static void Clicked(UINT id)
{
    HWND h = GetDlgItem(g_main, id);
    const bool on = SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
    switch (id) {
    case ID_TRIESONLY: FilterLog(); return;
    case ID_LET: ToggleLet(); return;
    case ID_PAUSEAPPS: { RECT r; GetWindowRect(h, &r); PauseMenu(g_main, { r.left, r.top }); break; }
    case ID_ACTIVE: Send(on ? L"RESUME" : L"PAUSE"); break;
    case ID_STRICT: Send(on ? L"POLICY strict" : L"POLICY normal"); break;
    case ID_SOUND: WantAudio(on); break;
    case ID_DEBUGMODE: Send(on ? L"DEBUG on" : L"DEBUG off"); break;
    case ID_LOGS: ShellExecuteW(nullptr, L"open", LogDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL); return;
    case ID_ABOUTBOX: ShowAbout(g_main); return;
    case IDCANCEL: DestroyWindow(g_main); return;   // Esc
    default: if (id >= ID_TABS && id < ID_TABS + PAGES) ShowPage((int)(id - ID_TABS)); return;
    }
    RefreshMainWindow();   // what the agent really did, not what was clicked
}

static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_COMMAND:
        if (HIWORD(w) == EN_CHANGE && LOWORD(w) == ID_FIND) { if (g_events) FilterLog(); }
        else if (HIWORD(w) == BN_CLICKED) Clicked(LOWORD(w));
        return 0;
    case WM_NOTIFY: {
        auto& n = *reinterpret_cast<NMHDR*>(l);
        const bool list = n.hwndFrom == g_log || n.hwndFrom == g_apps;
        if (n.code == NM_CUSTOMDRAW) {
            if (list) return DrawRow(*reinterpret_cast<NMLVCUSTOMDRAW*>(l));
            auto& d = *reinterpret_cast<NMCUSTOMDRAW*>(l);
            if (d.dwDrawStage != CDDS_PREPAINT) return CDRF_DODEFAULT;
            DrawButton(d);
            return CDRF_SKIPDEFAULT;
        }
        if (list && n.code == LVN_GETDISPINFOW) {
            auto& i = reinterpret_cast<NMLVDISPINFOW*>(l)->item;
            if (i.mask & LVIF_TEXT) wcsncpy_s(i.pszText, i.cchTextMax, Cell(n.hwndFrom == g_log, i.iItem, i.iSubItem).c_str(), _TRUNCATE);
        }
        if (list && n.code == LVN_ITEMCHANGED) UpdateButton();
        return 0;
    }
    case WM_LOGS:
        g_logsPending = false;   // before reading: a change from now on asks again
        LoadPrograms();
        g_events->Update();
        FilterLog();
        return 0;
    case WM_CTLCOLORSTATIC: SetTextColor((HDC)w, g_look->dim); SetBkColor((HDC)w, g_look->back); return (LRESULT)g_backBrush;
    case WM_CTLCOLORBTN: return (LRESULT)g_backBrush;
    case WM_CTLCOLOREDIT: SetTextColor((HDC)w, g_look->text); SetBkColor((HDC)w, g_look->card); return (LRESULT)g_cardBrush;
    case WM_ERASEBKGND: { RECT r; GetClientRect(h, &r); FillRect((HDC)w, &r, g_backBrush); return 1; }
    case WM_PAINT: {   // the state, at the right of the tabs
        PAINTSTRUCT p; HDC dc = BeginPaint(h, &p);
        RECT r; GetClientRect(h, &r);
        r = { Px(kMargin) + PAGES * Px(kTabWidth), Px(kMargin), r.right - Px(kMargin), Px(kMargin) + Px(kRow) };
        FillRect(dc, &r, g_backBrush);
        const std::wstring s = Icon().szTip;
        RECT z{}; HGDIOBJ old = SelectObject(dc, g_font); DrawTextW(dc, s.c_str(), -1, &z, DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX); SelectObject(dc, old);
        const int icon = Px(16), x = std::max<int>(r.left + icon + Px(kGap), r.right - z.right);
        DrawIconEx(dc, x - icon - Px(kGap), r.top + (Px(kRow) - icon) / 2, Icon().hIcon, icon, icon, 0, nullptr, DI_NORMAL);
        Write(dc, s, { x, r.top, r.right, r.bottom }, g_look->dim, false);
        EndPaint(h, &p);
        return 0;
    }
    case WM_SIZE: if (g_font && w != SIZE_MINIMIZED) Layout(false); return 0;
    case WM_GETMINMAXINFO: if (g_main) reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = { Px(kMinWidth), Px(kMinHeight) }; return 0;
    case WM_DPICHANGED: {
        const RECT& r = *reinterpret_cast<RECT*>(l);
        MakeFonts();
        SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout(true);
        return 0;
    }
    case WM_SETTINGCHANGE: if (g_font && l && !wcscmp(reinterpret_cast<wchar_t*>(l), L"ImmersiveColorSet")) ApplyLook(); return 0;   // light / dark
    case WM_DESTROY:   // closed = nothing read, nothing kept
        g_logsTo = nullptr; g_logsPending = false; g_main = nullptr;
        return 0;
    case WM_NCDESTROY:
        g_events.reset(); g_shown = {}; g_programs = {};
        for (HFONT* f : { &g_font, &g_bold }) { DeleteObject(*f); *f = nullptr; }
        for (HBRUSH* b : { &g_backBrush, &g_cardBrush }) { DeleteObject(*b); *b = nullptr; }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void OpenMainWindow()
{
    if (g_main) { if (IsIconic(g_main)) ShowWindow(g_main, SW_RESTORE); SetForegroundWindow(g_main); return; }
    static const bool ready = [] {
        ULONG_PTR token; Gdiplus::GdiplusStartupInput in;
        Gdiplus::GdiplusStartup(&token, &in, nullptr);
        INITCOMMONCONTROLSEX c{ sizeof(c), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES }; InitCommonControlsEx(&c);
        WNDCLASSW wc{}; wc.lpfnWndProc = MainProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = kMainClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        CloseHandle(CreateThread(nullptr, 0, WatchLogs, nullptr, 0, nullptr));
        return RegisterClassW(&wc) != 0;
    }();
    if (!ready) return;
    g_main = CreateWindowExW(0, kMainClass, L"StayBehind!", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    if (!g_main) return;
    SetWindowPos(g_main, nullptr, 0, 0, Px(kWidth), Px(kHeight), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    Create();
    g_logsTo = g_main;
    ShowWindow(g_main, SW_SHOWNORMAL);
    SetForegroundWindow(g_main);
    SetFocus(g_log);
}
