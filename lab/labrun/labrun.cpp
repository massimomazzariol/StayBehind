// FocusGuard lab runner. Started ONCE elevated (one UAC "Yes" per batch), then fully unattended:
// for every case: pre-clean -> run -> post-clean. Output: lab\runs\<batch>-<timestamp>.log
//   labrun.exe exp01b
// - SYSTEM parts run in the user's session through PsExec (-s -i <session>)
// - "thief" processes run at Medium integrity with the token of the user's explorer.exe, so they
//   trigger a real UAC prompt exactly like a normal app would
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <share.h>
#include <string>
#include <vector>

// shortcut: fixed repo location (the lab PC), change both paths to run elsewhere
static const std::wstring kLab = L"C:\\temp\\StayBehind\\lab\\";
static const std::wstring kUacPark = kLab + L"exp01-uac-park\\bin3\\uacpark.exe";
static const std::wstring kSim = L"C:\\temp\\StayBehind\\sim\\bin\\focussim.exe";
static const std::wstring kGuard = kLab + L"fgproto\\bin\\fgproto.exe";
static const wchar_t* kLabExes[] = { L"uacpark.exe", L"focussim.exe", L"fgproto.exe" };   // never the user's logger
static FILE* g_out = nullptr;

static void Out(const std::wstring& s)
{
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t ts[16]; swprintf_s(ts, L"%02d:%02d:%02d ", st.wHour, st.wMinute, st.wSecond);
    wprintf(L"%s%s\n", ts, s.c_str());
    if (g_out) { fwprintf(g_out, L"%s%s\n", ts, s.c_str()); fflush(g_out); }
}

static std::vector<DWORD> Pids(const wchar_t* exe, DWORD session = (DWORD)-1)
{
    std::vector<DWORD> r;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{ sizeof(pe) };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, exe) || pe.th32ProcessID == GetCurrentProcessId()) continue;
        DWORD s = 0; ProcessIdToSessionId(pe.th32ProcessID, &s);
        if (session == (DWORD)-1 || s == session) r.push_back(pe.th32ProcessID);
    }
    CloseHandle(snap);
    return r;
}

static int Clean(const wchar_t* phase)
{
    int killed = 0;
    for (auto exe : kLabExes)
        for (DWORD pid : Pids(exe)) {
            HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
            if (p && TerminateProcess(p, 1)) ++killed;
            if (p) CloseHandle(p);
            Out(std::wstring(L"  ") + phase + L": killed " + exe + L" pid " + std::to_wstring(pid));
        }
    if (!Pids(L"consent.exe").empty()) Out(std::wstring(L"  ") + phase + L": WARNING a UAC prompt (consent.exe) is open - not touched (may be the user's)");
    return killed;
}

static HANDLE Spawn(std::wstring cmd, HANDLE token = nullptr)
{
    STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
    // no console window for the Medium-integrity test processes: it was a focus change of its own (exp05 skips)
    BOOL ok = token ? CreateProcessWithTokenW(token, 0, nullptr, cmd.data(), CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)
                    : CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (!ok) { Out(L"  spawn FAILED (" + std::to_wstring(GetLastError()) + L"): " + cmd); return nullptr; }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static HANDLE MediumToken(DWORD session)
{
    auto pids = Pids(L"explorer.exe", session);
    if (pids.empty()) return nullptr;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pids[0]), tok = nullptr, dup = nullptr;
    if (proc && OpenProcessToken(proc, TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY, &tok))
        DuplicateTokenEx(tok, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenPrimary, &dup);
    if (tok) CloseHandle(tok);
    if (proc) CloseHandle(proc);
    return dup;
}

static std::wstring ReadAll(const std::wstring& path)
{
    std::wstring s;
    // shared read: the parker keeps its log open for writing (_wfopen_s denied it -> 30 s wasted per case)
    FILE* f = _wfsopen(path.c_str(), L"r, ccs=UTF-8", _SH_DENYNO);
    if (!f) return s;
    wchar_t buf[1024];
    while (fgetws(buf, 1024, f)) s += buf;
    fclose(f);
    return s;
}

// one exp01 case: SYSTEM parker + Medium UAC thief
static void UacCase(const std::wstring& mode, int hold, int deny, DWORD session, HANDLE medium, const std::wstring& tag)
{
    Out(L"--- case " + tag + L": mode=" + mode + L" hold=" + std::to_wstring(hold) + L"s deny_after=" + std::to_wstring(deny) + L"s");
    Clean(L"pre-clean");
    std::wstring log = kLab + L"runs\\" + tag + L"-uacpark.log";
    std::wstring shots = kLab + L"runs\\" + tag;
    CreateDirectoryW(shots.c_str(), nullptr);
    DeleteFileW(log.c_str());
    HANDLE park = Spawn(L"PsExec.exe -accepteula -nobanner -s -i " + std::to_wstring(session) + L" \"" + kUacPark + L"\" "
                        + mode + L" " + std::to_wstring(hold) + L" " + std::to_wstring(deny) + L" \"" + log + L"\" \"" + shots + L"\"");
    if (!park) return;
    for (int i = 0; i < 60 && ReadAll(log).find(L"waiting for consent") == std::wstring::npos; ++i) Sleep(500);
    if (ReadAll(log).find(L"integrity=System") == std::wstring::npos) Out(L"  WARNING parker not running as System");

    HANDLE thief = Spawn(L"\"" + kSim + L"\" thief 8", medium);
    DWORD w = WaitForSingleObject(park, (hold + deny + 90) * 1000);
    Out(w == WAIT_OBJECT_0 ? L"  parker finished" : L"  parker TIMEOUT");
    if (thief) { WaitForSingleObject(thief, 15000); CloseHandle(thief); }
    CloseHandle(park);
    Clean(L"post-clean");
    Out(L"  log:\n" + ReadAll(log));
}

// starts the guard as System in the user's session; returns the PsExec handle
static HANDLE StartGuard(DWORD session, const std::wstring& log, const std::wstring& shots, int deny, const std::wstring& trust,
                         const std::wstring& mode = L"full", const std::wstring& policy = L"normal")
{
    DeleteFileW(log.c_str());
    if (shots != L"-") CreateDirectoryW(shots.c_str(), nullptr);
    HANDLE g = Spawn(L"PsExec.exe -accepteula -nobanner -s -i " + std::to_wstring(session) + L" \"" + kGuard + L"\" \"" + log
                     + L"\" \"" + shots + L"\" " + std::to_wstring(deny) + L" " + trust + L" " + mode + L" " + policy);
    for (int i = 0; g && i < 60 && ReadAll(log).find(L"fgproto ready") == std::wstring::npos; ++i) Sleep(500);
    if (ReadAll(log).find(L"fgproto ready") == std::wstring::npos) Out(L"  WARNING guard did not report ready");
    return g;
}

static void StopGuard(HANDLE g, const std::wstring& log)
{
    Clean(L"post-clean");   // terminates fgproto (hooks go away with the process)
    if (g) { WaitForSingleObject(g, 10000); CloseHandle(g); }
    Out(L"  guard log:\n" + ReadAll(log));
}

// runs the simulator at Medium integrity and returns its printed table
static std::wstring RunSim(const std::wstring& args, HANDLE medium, const std::wstring& outFile)
{
    DeleteFileW(outFile.c_str());
    HANDLE s = Spawn(L"cmd.exe /c \"\"" + kSim + L"\" " + args + L" > \"" + outFile + L"\" 2>&1\"", medium);
    if (s) { WaitForSingleObject(s, 180000); CloseHandle(s); }
    return ReadAll(outFile);
}

int wmain(int argc, wchar_t** argv)
{
    std::wstring batch = argc >= 2 ? argv[1] : L"exp01b";
    CreateDirectoryW((kLab + L"runs").c_str(), nullptr);
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t stamp[32]; swprintf_s(stamp, L"%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring outPath = kLab + L"runs\\" + batch + L"-" + stamp + L".log";
    _wfopen_s(&g_out, outPath.c_str(), L"w, ccs=UTF-8");

    DWORD session = 0; ProcessIdToSessionId(GetCurrentProcessId(), &session);
    HANDLE medium = MediumToken(session);
    Out(L"=== labrun batch=" + batch + L" session=" + std::to_wstring(session) + L" medium_token=" + (medium ? L"ok" : L"MISSING"));
    if (!medium) return 1;
    Clean(L"batch pre-clean");

    if (batch == L"exp01b") {
        std::wstring b = std::wstring(L"exp01b-") + stamp;
        UacCase(L"hide", 240, 3, session, medium, b + L"-hide240");
        UacCase(L"offscreen", 20, 3, session, medium, b + L"-offscreen20");
        UacCase(L"minimize", 20, 3, session, medium, b + L"-minimize20");
    } else if (batch == L"exp02") {
        std::wstring b = std::wstring(L"exp02-") + stamp;
        UacCase(L"deactivate", 10, 3, session, medium, b + L"-deactivate");
        UacCase(L"deactivate-notop", 10, 3, session, medium, b + L"-deactivate-notop");
    } else if (batch == L"exp03" || batch == L"exp05" || batch == L"exp06") {   // exp06 = exp03 + exp05 (regression check)
      if (batch != L"exp05") {
        std::wstring b = kLab + L"runs\\exp03-" + stamp;
        Out(L"--- case A baseline: 8 techniques WITHOUT guard");
        Clean(L"pre-clean");
        Out(L"\n" + RunSim(L"", medium, b + L"-A-baseline.txt"));
        Clean(L"post-clean");

        Out(L"--- case B: 8 techniques WITH fgproto (System)");
        Clean(L"pre-clean");
        HANDLE g = StartGuard(session, b + L"-B-guard.log", L"-", 0, L"FocusSimVictim");
        Out(L"\n" + RunSim(L"", medium, b + L"-B-guard.txt"));
        StopGuard(g, b + L"-B-guard.log");

        Out(L"--- case C (exp02b): UAC prompt WITH fgproto, auto-No after 6 s, screenshots prompt+taskbar only");
        Clean(L"pre-clean");
        g = StartGuard(session, b + L"-C-uac.log", b + L"-C-shots", 6, L"-");
        HANDLE t = Spawn(L"\"" + kSim + L"\" thief 8", medium);
        if (t) { WaitForSingleObject(t, 60000); CloseHandle(t); }
        StopGuard(g, b + L"-C-uac.log");
        if (!Pids(L"consent.exe").empty()) {   // exp06: a test prompt left open blocks the user's screen: stop at once
            Out(L"ABORT: a UAC prompt is still open after the UAC case - batch stopped; answer it with No");
            if (g_out) fclose(g_out);
            return 3;
        }
      }
      if (batch != L"exp03") {   // statistics: 10 alternating A/B rounds
        std::wstring b = kLab + L"runs\\exp05-" + stamp;
        for (int i = 1; i <= 10; ++i) {
            std::wstring r = std::to_wstring(i);
            Out(L"--- round " + r + L" A (no guard)");
            Clean(L"pre-clean");
            Out(L"\n" + RunSim(L"", medium, b + L"-A" + r + L".txt"));
            Clean(L"post-clean");
            Out(L"--- round " + r + L" B (guard)");
            HANDLE g = StartGuard(session, b + L"-B" + r + L".log", L"-", 0, L"FocusSimVictim");
            Out(L"\n" + RunSim(L"", medium, b + L"-B" + r + L".txt"));
            StopGuard(g, b + L"-B" + r + L".log");
        }
        // the "real 10" Explorer case was dropped: Windows 11 opened the folder as a tab in the user's own
        // Explorer window (no focus change, nothing measured) and left tabs behind; run `focussim real N` by hand
      }
    } else if (batch == L"exp04") {   // slow double-click: permission expires when the user moves elsewhere
        std::wstring b = kLab + L"runs\\exp04-" + stamp;
        Out(L"--- A baseline: no guard");
        Clean(L"pre-clean");
        Out(L"\n" + RunSim(L"exp04", medium, b + L"-A-baseline.txt"));
        Clean(L"post-clean");
        Out(L"--- B: with fgproto (LAUNCHER and VICTIM count as clicked by the user)");
        Clean(L"pre-clean");
        HANDLE g = StartGuard(session, b + L"-B-guard.log", L"-", 0, L"FocusSimVictim;FocusSimLauncher");
        Out(L"\n" + RunSim(L"exp04", medium, b + L"-B-guard.txt"));
        StopGuard(g, b + L"-B-guard.log");
        Out(L"--- C: with fgproto, launch policy strict (expected: slowapp ALWAYS behind, also when the user waits)");
        g = StartGuard(session, b + L"-C-guard-strict.log", L"-", 0, L"FocusSimVictim;FocusSimLauncher", L"full", L"strict");
        Out(L"\n" + RunSim(L"exp04", medium, b + L"-C-guard-strict.txt"));
        StopGuard(g, b + L"-C-guard-strict.log");
    } else if (batch == L"exp03b") {   // ablation: which part of the guard lets thieves through?
        std::wstring b = kLab + L"runs\\exp03b-" + stamp;
        Out(L"--- A baseline: no guard");
        Clean(L"pre-clean");
        Out(L"\n" + RunSim(L"", medium, b + L"-A-baseline.txt"));
        Clean(L"post-clean");
        for (const wchar_t* mode : { L"events", L"observe", L"full" }) {
            Out(std::wstring(L"--- guard mode=") + mode);
            Clean(L"pre-clean");
            std::wstring t = b + L"-" + mode;
            HANDLE g = StartGuard(session, t + L".log", L"-", 0, L"FocusSimVictim", mode);
            Out(L"\n" + RunSim(L"", medium, t + L".txt"));
            StopGuard(g, t + L".log");
        }
    } else {
        Out(L"unknown batch");
    }

    Clean(L"batch post-clean");
    CloseHandle(medium);
    Out(L"=== done -> " + outPath);
    if (g_out) fclose(g_out);
    return 0;
}
