// StayBehindTest: checks the real rules of agent.cpp (included whole, its entry point renamed) on real processes and
// hidden windows. It installs no hook and never moves the focus. Exit code = number of failed checks.
#include "../common/common.cpp"
#define wWinMain AgentMain
#include "../agent/agent.cpp"
#undef wWinMain
#include "../tray/events.cpp"

static int g_failed = 0;
static void Expect(bool ok, const char* what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failed;
}

static PROCESS_INFORMATION Run(const wchar_t* mode)   // another copy of this program
{
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(self) + L"\" " + mode;
    STARTUPINFOW si{ sizeof(si) };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(self, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) exit(1);   // 1 is never a process id (see the stub)
    CloseHandle(pi.hThread);
    return pi;
}

static HWND Window(const wchar_t* cls)   // hidden
{
    WNDCLASSW wc{}; wc.lpfnWndProc = DefWindowProcW; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = cls;
    RegisterClassW(&wc);
    return CreateWindowExW(0, cls, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
}

static void TestSibling(HWND mine)
{
    g_lastInputShell = true;
    g_lastInput = Now();
    PROCESS_INFORMATION helper = Run(L"wait");
    Expect(!SiblingLaunchedFromShell(mine), "a process started by the app itself (browser tab) is not a launch");
    TerminateProcess(helper.hProcess, 0);
    WaitForSingleObject(helper.hProcess, INFINITE);
    CloseHandle(helper.hProcess);

    // a second copy whose starter is gone, as when a file is opened through a stub
    PROCESS_INFORMATION stub = Run(L"stub");
    WaitForSingleObject(stub.hProcess, INFINITE);
    DWORD copy = 0; GetExitCodeProcess(stub.hProcess, &copy);
    CloseHandle(stub.hProcess);
    Expect(SiblingLaunchedFromShell(mine), "a second copy started from outside the app is a launch");
    if (HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, copy)) { TerminateProcess(p, 0); CloseHandle(p); }
}

static void TestSwitch(HWND mine)
{
    HWND switcher = Window(L"ForegroundStaging"), other = Window(L"StayBehindTestOther");
    auto accept = [&](HWND from, HWND before) {
        g_user = from; g_beforeShell = before; g_lastInputShell = true;
        Accept(mine, L"test");
        return g_lastInputShell.load();
    };
    g_lastInput = Now();
    Expect(!accept(switcher, other), "Alt+Tab / taskbar to an open window ends the launch permission");
    Expect(accept(switcher, mine), "Start closing, focus back where it was: the launch is still awaited");
    Expect(accept(other, nullptr), "Run box closing: the launch is still awaited");
    g_lastInput = 1;   // the input came before this process started
    Expect(accept(switcher, other), "a newly launched app keeps the permission for its next window");
}

static void TestTries()
{
    const std::wstring a = L"c:\\test folder\\\u00e0pp.exe", b = L"c:\\b.exe";
    const ULONGLONG step = kSameTry + 1;
    ULONGLONG now = Now();
    g_tries.clear();
    NoteTry(a, now); NoteTry(a, now + 1);
    Expect(g_tries.size() == 1 && g_tries[0].tries == 1, "a program that insists counts as one try");
    NoteReached(a, now + 2); NoteReached(a, now + 3);
    Expect(g_tries[0].reached == 1, "going to it soon after counts once");
    for (int i = 0; i < 3; ++i) { NoteTry(a, now += step); NoteReached(a, now + 1); NoteTry(b, now += step); NoteReached(a, now + 1); }
    Expect(Suggested(g_tries[0]), "a program you open every time is suggested");
    Expect(g_tries[1].tries == 3 && !g_tries[1].reached && !Suggested(g_tries[1]), "a program you leave behind is not");
    NoteTry(b, now += step); NoteReached(a, now + 1); NoteReached(b, now + 2);
    Expect(!g_tries[1].reached, "going somewhere else first is not wanting it");

    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    const std::wstring file = std::wstring(tmp) + L"StayBehindTestTries" + std::to_wstring(GetCurrentProcessId()) + L".txt";
    SaveTries(file, g_tries);
    const auto back = LoadTries(file);
    Expect(back.size() == 2 && back[0].path == a && back[0].reached == g_tries[0].reached && back[1].last == g_tries[1].last && back[1].id == g_tries[1].id,
           "the list of tries is read back as written (spaces and accents too)");
    DeleteFileW(file.c_str());
    NoteTry(b, now + kTryKeep + step);
    Expect(g_tries.size() == 1 && g_tries[0].path == b, "a program quiet for a week is forgotten");
    g_tries.clear();
}

static void TestLetThrough(HWND mine)
{
    g_strict = true;   // strict mode: no launch rule can answer first
    g_lastInputShell = false; g_tokenAny = false; g_navHeld = false; g_tokenWnd = nullptr; g_closedApp = 0;
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    PROCESS_INFORMATION other = Run(L"window");   // the "user window", in another process
    HWND user = nullptr;
    for (int i = 0; i < 100 && !IsWindowVisible(user); ++i) { Sleep(50); user = FindWindowW(L"StayBehindTestUser", nullptr); }
    g_allowApps.clear();
    Expect(!LetThrough(GetCurrentProcessId()), "a program not on the list is not let through");
    Expect(user && !Allowed(mine, user), "... and its window stays behind");
    g_allowApps = { Lower(self) };
    Expect(LetThrough(GetCurrentProcessId()) && user && Allowed(mine, user), "a program on the list always comes forward");
    HWND prompt = Window(kConsentClass);
    Expect(user && !Allowed(prompt, user), "never a UAC prompt, whatever the list says");
    DestroyWindow(prompt);
    TerminateProcess(other.hProcess, 0); CloseHandle(other.hProcess);
    g_allowApps.clear(); g_strict = false;
}

static std::string Content(const std::wstring& path)
{
    char b[16] = "";
    if (FILE* f = _wfsopen(path.c_str(), L"r", _SH_DENYNO)) { fgets(b, sizeof(b), f); fclose(f); }
    return b;
}

static void TestLogRotate()
{
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    g_logPath = std::wstring(tmp) + L"StayBehindTest" + std::to_wstring(GetCurrentProcessId()) + L".log";
    auto write = [](const std::wstring& p, const char* s) { if (FILE* f = _wfsopen(p.c_str(), L"w", _SH_DENYNO)) { fputs(s, f); fclose(f); } };
    write(g_logPath, "new"); write(g_logPath + L".1", "old");
    HANDLE held = CreateFileW(g_logPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    LogRotate(); LogRotate();
    Expect(Content(g_logPath + L".1") == "old", "log held by another program: the old logs stay");
    CloseHandle(held);
    LogRotate();
    Expect(Content(g_logPath + L".1") == "new" && Content(g_logPath + L".2") == "old", "log rotation keeps the order");
    for (const wchar_t* s : { L"", L".0", L".1", L".2", L".3" }) DeleteFileW((g_logPath + s).c_str());
    g_logPath.clear();
}

static bool Logged(const char* text)
{
    LogFlush();
    char line[1024]; bool found = false;
    if (FILE* f = _wfsopen(g_logPath.c_str(), L"r", _SH_DENYNO)) {
        while (!found && fgets(line, sizeof(line), f)) found = strstr(line, text) != nullptr;
        fclose(f);
    }
    return found;
}

static bool LoggedSoon(const char* text)   // written by the watcher thread; the cap is for a failed check
{
    for (int i = 0; i < 25 && !Logged(text); ++i) Sleep(kDiagSlowMs);
    return Logged(text);
}

static void TestDiagnostics()
{
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    g_logPath = std::wstring(tmp) + L"StayBehindTestDiag" + std::to_wstring(GetCurrentProcessId()) + L".log";
    LogStart();
    Log(L"first"); Log(L"second");
    Expect(Logged("first") && Logged("second"), "lines are on disk after a flush");
    g_debug = false;
    { Step s(L"debug off"); Sleep(2 * kDiagSlowMs); }
    Expect(!Logged("DIAG"), "debug mode off: even a slow step is not logged");
    g_debug = true;
    g_user = nullptr;   // reading the title of a window of this very process would wait for this thread, busy below
    { Step s(L"quick"); }
    Expect(!Logged("DIAG"), "a quick step leaves the log alone");
    g_holdStarted = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, HoldWatch, nullptr, 0, nullptr));
    { Step s(L"stuck call"); StartHolding(); Expect(LoggedSoon("Worker: stuck call"), "keys held for long: the log names the call they wait on"); g_holding = false; }
    Expect(Logged("slow step: stuck call"), "a slow step is logged with its time");
    Expect(LoggedSoon("no longer held"), "the end of a long hold is logged");
    Expect(!wcscmp(g_step, L"idle"), "after a step the worker is idle again");
    g_debug = false;
    DeleteFileW(g_logPath.c_str());
    g_logPath.clear();
}

// the icon's window reads agent.log: the lines the agent really writes must come back as events
static void TestEvents(HWND mine)
{
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    g_logPath = std::wstring(tmp) + L"StayBehindTestEvents" + std::to_wstring(GetCurrentProcessId()) + L".log";
    const wchar_t title[] = L"\u00e0 \"b\" [c] (d) hwnd=1";   // everything the format itself uses
    SetWindowTextW(mine, title);
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    EventLog log(g_logPath);
    g_paused = true;   // log only, no focus is moved
    Accept(mine, L"user clicked it");
    Log(L"protected app: x.exe (pid 1)");
    LogFlush(); log.Update();
    Expect(log.events.size() == 1 && log.events[0].kind == LogEvent::Front && log.events[0].exe == FileOf(self) &&
           log.events[0].title == title && log.events[0].why == L"user clicked it", "window: a program that came forward, with any title");
    RestoreAfterPrevented(mine); RestoreAfterPrevented(mine);
    LogFlush(); log.Update();
    Expect(log.events.size() == 2 && log.events[1].kind == LogEvent::Behind && log.events[1].count == 2 && log.events[1].title == title &&
           log.events[1].why == title, "window: a program kept behind twice in a row is one row");
    LogFlush(); LogRotate();
    Accept(mine, L"Windows shell");
    Log(L"INTRUSION #%d %s \"%s\" [%s] -> focus back to \"%s\"", 1, L"consent.exe", L"", kConsentClass, L"mine");
    LogFlush(); log.Update();
    Expect(log.events.size() == 3 && log.events[1].count == 2 && log.events[2].kind == LogEvent::Prompt && log.events[2].why == L"mine",
           "window: a new log file keeps the rows of the old one");
    for (const wchar_t* s : { L"", L".1" }) DeleteFileW((g_logPath + s).c_str());
    g_logPath.clear(); g_tries.clear(); g_paused = false; g_user = nullptr;
    SetWindowTextW(mine, L"");
}

// a worker stuck in a call (here: no worker at all) must not take the keyboard away for good (live 2026-12-23, 9.3 s)
static void TestHoldEnds(HWND mine)
{
    static const DWORD kLongestHoldMs = 1500;   // about 1 s wanted, plus slack
    InitializeCriticalSection(&g_qcs);
    g_user = mine; g_holding = false; g_paused = false; g_navHeld = false;   // mine is hidden: never the one in front
    KBDLLHOOKSTRUCT k{}; k.vkCode = kNoKey;
    auto held = [&] { return KeyProc(HC_ACTION, WM_KEYDOWN, reinterpret_cast<LPARAM>(&k)) == 1; };
    Expect(held(), "a key typed while another window is in front is held");
    Sleep(kLongestHoldMs);
    Expect(!held(), "worker stuck: keys pass again after about a second");
    g_workerStuck = false; g_askedAt = 0; g_holding = false;
    g_consentFg = Window(kConsentClass); g_tokenWnd = nullptr;
    held();
    Sleep(kLongestHoldMs);
    Expect(held(), "worker stuck with a UAC prompt in front: typing never reaches the prompt");
    DestroyWindow(g_consentFg); g_consentFg = nullptr;

    // Alt pressed by a program while nothing is held, released during a hold: it must not stay down
    k.vkCode = VK_LMENU; k.flags = LLKHF_INJECTED;
    g_askedAt = 0; g_holding = false; g_workerStuck = true;   // stuck = nothing is held
    const bool downPassed = !held();
    g_workerStuck = false; g_holding = true; k.flags = LLKHF_INJECTED | LLKHF_UP;
    Expect(downPassed && !held(), "an Alt pressed before a hold can be released during it");
    g_askedAt = 0; g_holding = false; g_queue.clear(); g_user = nullptr;
}

static void TestHookDir()
{
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::wstring bin = std::wstring(self).substr(0, std::wstring(self).find_last_of(L'\\') + 1);
    auto write = [&](const wchar_t* f, const char* s) { if (FILE* o = _wfsopen((bin + f).c_str(), L"w", _SH_DENYNO)) { fputs(s, o); fclose(o); } };
    for (const wchar_t* f : { kHookDll, kHookDll32, kHookHost32 }) write(f, "old");
    const std::wstring first = HookDir();
    // an app still holds the old 32-bit DLL, and only that DLL is new
    HANDLE held = CreateFileW((first + kHookDll32).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    Sleep(50);   // a later file time
    write(kHookDll32, "new");
    const std::wstring second = HookDir();
    Expect(Content(second + kHookDll32) == "new", "only the 32-bit DLL is new: the new one is used");
    CloseHandle(held);
    for (auto& dir : { first, second, bin })   // bin: the fake files next to this test
        for (const wchar_t* f : { kHookDll, kHookDll32, kHookHost32 }) DeleteFileW((dir + f).c_str());
    for (auto& dir : { first, second, bin + L"run\\" }) if (dir != bin) RemoveDirectoryW(dir.c_str());
}

int wmain(int argc, wchar_t** argv)
{
    if (argc > 1 && !wcscmp(argv[1], L"wait")) { Sleep(30000); return 0; }   // ended by the test; the cap is for a crashed one
    if (argc > 1 && !wcscmp(argv[1], L"stub")) return (int)Run(L"wait").dwProcessId;
    if (argc > 1 && !wcscmp(argv[1], L"window")) {   // visible but empty and never active: the "user window" of a check
        ShowWindow(Window(L"StayBehindTestUser"), SW_SHOWNOACTIVATE); Sleep(30000); return 0;
    }
    HWND mine = Window(L"StayBehindTestApp");
    TestSibling(mine);
    TestSwitch(mine);
    TestTries();
    TestLetThrough(mine);
    TestLogRotate();
    TestDiagnostics();
    TestEvents(mine);
    TestHoldEnds(mine);
    TestHookDir();
    const std::wstring list(3000, L'x');   // read only: a key that is not in config.ini gives back its default
    Expect(Read(L"no_such_key", list.c_str()) == list, "a long list in config.ini is read whole");
    printf("%d failed\n", g_failed);
    return g_failed;
}
