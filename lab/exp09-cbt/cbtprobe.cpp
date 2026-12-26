// exp09 v4: does a thread-specific WH_CBT + WH_CALLWNDPROC hook (DLL only in the targeted processes) keep thieves
// from stealing AND from ever being shown above the user's window?
// Two independent checks: (1) frame-exact: DXGI Desktop Duplication reads every frame DWM presents, but ONLY the
// thief's rectangle (inside the lab VICTIM window: nothing of the user's screen); (2) human: thieves are bright
// magenta with a big number, the user notes which numbers they saw.
// Trials 1-8 = no hook (baseline), 9-16 = hook. Lab timings are fixed on purpose. FocusGuard is paused via its
// pipe if running, resumed at the end. Usage: cbtprobe <unused> <fgcbt.dll>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <atomic>
#include <cstdio>
#include <string>
#include <vector>

static const RECT kThief = { 200, 200, 200 + 520, 200 + 300 };   // physical pixels (the process is DPI aware)
static HWND g_victim;
static bool g_stole;
static std::atomic<int> g_trial{ -1 };
static std::atomic<bool> g_stopCapture{ false };
static int g_frames[17];         // per trial: presented frames in which the thief was visible
static int g_framesSeen = 0;     // capture sanity check

static void Pump(DWORD ms)
{
    DWORD end = GetTickCount() + ms;
    while ((int)(end - GetTickCount()) > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, end - GetTickCount(), QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
}

// ---------------- thief (child process) ----------------
static int g_number;
static LRESULT CALLBACK ThiefProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT r; GetClientRect(h, &r);
        HBRUSH b = CreateSolidBrush(RGB(255, 0, 255)); FillRect(dc, &r, b); DeleteObject(b);
        HFONT f = CreateFontW(220, 0, 0, 0, FW_BLACK, 0, 0, 0, 0, 0, 0, 0, 0, L"Segoe UI");
        HGDIOBJ old = SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        std::wstring n = std::to_wstring(g_number);
        DrawTextW(dc, n.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, old); DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int Thief(int n, int number)
{
    g_number = number;
    IsGUIThread(TRUE);   // like an app already open: hookable at once (run 1: a non-GUI thread cannot be hooked)
    Sleep(1500);         // be "in the background" first
    WNDCLASSW wc{}; wc.lpfnWndProc = ThiefProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"EXP09THIEF";
    RegisterClassW(&wc);
    RECT r = kThief;
    HWND h = CreateWindowExW(WS_EX_APPWINDOW /* taskbar button, like a real app */, wc.lpszClassName, (L"exp09 THIEF " + std::to_wstring(number)).c_str(),
                             WS_POPUP | WS_BORDER, r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                             wc.hInstance, nullptr);
    switch (n) {
    case 0: ShowWindow(h, SW_SHOW); break;
    case 1: ShowWindow(h, SW_SHOW); SetForegroundWindow(h); break;
    case 2: {
        ShowWindow(h, SW_SHOW);
        DWORD fgT = GetWindowThreadProcessId(GetForegroundWindow(), nullptr), me = GetCurrentThreadId();
        if (fgT != me) AttachThreadInput(me, fgT, TRUE);
        SetForegroundWindow(h); BringWindowToTop(h);
        if (fgT != me) AttachThreadInput(me, fgT, FALSE);
        break;
    }
    case 3: {
        ShowWindow(h, SW_SHOW);
        INPUT in[2]{}; in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_MENU; in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        SetForegroundWindow(h);
        break;
    }
    case 4: ShowWindow(h, SW_SHOW); SwitchToThisWindow(h, TRUE); break;
    case 5: SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW); SetForegroundWindow(h); break;
    case 7: ShowWindow(h, SW_SHOWMINIMIZED); Pump(200); ShowWindow(h, SW_RESTORE); break;
    }
    Pump(2500);
    DestroyWindow(h);
    return 0;
}

// ---------------- frame-exact capture of the thief rectangle only ----------------
static DWORD WINAPI Capture(void*)
{
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev,
                                 nullptr, &ctx))) { wprintf(L"  capture: no D3D11 device\n"); return 1; }
    IDXGIDevice* dxdev = nullptr; IDXGIAdapter* ad = nullptr; IDXGIOutput* out = nullptr; IDXGIOutput1* out1 = nullptr;
    IDXGIOutputDuplication* dup = nullptr;
    dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    if (dxdev) dxdev->GetAdapter(&ad);
    if (ad) ad->EnumOutputs(0, &out);
    if (out) out->QueryInterface(__uuidof(IDXGIOutput1), (void**)&out1);
    HRESULT hr = out1 ? out1->DuplicateOutput(dev, &dup) : E_FAIL;
    if (FAILED(hr)) { wprintf(L"  capture: DuplicateOutput failed 0x%08lx (human check only)\n", hr); return 1; }

    const UINT w = kThief.right - kThief.left, hgt = kThief.bottom - kThief.top;
    D3D11_TEXTURE2D_DESC sd{}; sd.Width = w; sd.Height = hgt; sd.MipLevels = 1; sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr; dev->CreateTexture2D(&sd, nullptr, &staging);
    D3D11_BOX box{ (UINT)kThief.left, (UINT)kThief.top, 0, (UINT)kThief.right, (UINT)kThief.bottom, 1 };

    while (!g_stopCapture) {
        DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource* res = nullptr;
        if (FAILED(dup->AcquireNextFrame(100, &fi, &res))) continue;
        if (fi.LastPresentTime.QuadPart) {
            ++g_framesSeen;
            ID3D11Texture2D* tex = nullptr;
            res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);
            ctx->CopySubresourceRegion(staging, 0, 0, 0, 0, tex, 0, &box);
            D3D11_MAPPED_SUBRESOURCE map;
            if (SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map))) {
                int magenta = 0;
                for (UINT y = 0; y < hgt; y += 4)
                    for (UINT x = 0; x < w; x += 4) {
                        const BYTE* p = (const BYTE*)map.pData + y * map.RowPitch + x * 4;   // B G R A
                        if (p[0] > 200 && p[1] < 60 && p[2] > 200) ++magenta;
                    }
                ctx->Unmap(staging, 0);
                int t = g_trial;
                if (t >= 0 && magenta > 50) ++g_frames[t];   // > 50 samples = clearly a magenta area, not noise
            }
            tex->Release();
        }
        res->Release();
        dup->ReleaseFrame();
    }
    return 0;
}

// ---------------- probe ----------------
static void CALLBACK OnEvent(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD)
{
    if (!h || obj != OBJID_WINDOW || h == g_victim) return;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) g_stole = true;
}

static LRESULT CALLBACK VictimProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_ERASEBKGND) { RECT r; GetClientRect(h, &r); HBRUSH b = CreateSolidBrush(RGB(40, 40, 40));
                              FillRect((HDC)w, &r, b); DeleteObject(b); return 1; }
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
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);   // physical pixels everywhere
    if (argc >= 4 && !wcscmp(argv[1], L"--thief")) return Thief(_wtoi(argv[2]), _wtoi(argv[3]));
    if (argc < 3) { wprintf(L"usage: cbtprobe <unused> <fgcbt.dll>\n"); return 2; }
    HMODULE dll = LoadLibraryW(argv[2]);
    auto cbt = dll ? (HOOKPROC)GetProcAddress(dll, "CbtProc") : nullptr;
    auto cwp = dll ? (HOOKPROC)GetProcAddress(dll, "CwpProc") : nullptr;
    auto setVictim = dll ? (void (*)(HWND))GetProcAddress(dll, "SetVictim") : nullptr;
    if (!cbt || !cwp || !setVictim) { wprintf(L"cannot load %s (%lu)\n", argv[2], GetLastError()); return 2; }
    wprintf(L"FocusGuard: %s\n", Pipe(L"PAUSE").c_str());

    WNDCLASSW wc{}; wc.lpfnWndProc = VictimProc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"CBTPROBE";
    RegisterClassW(&wc);
    g_victim = CreateWindowExW(0, wc.lpszClassName, L"exp09 VICTIM - watch here: note the magenta numbers you see",
                               WS_OVERLAPPEDWINDOW, 100, 100, 900, 600, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(g_victim, SW_SHOW);
    SetForegroundWindow(g_victim);
    HWINEVENTHOOK hk = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnEvent, 0, 0,
                                       WINEVENT_OUTOFCONTEXT);
    HANDLE cap = CreateThread(nullptr, 0, Capture, nullptr, 0, nullptr);
    Pump(800);
    wprintf(L"victim in front: %s\n", GetForegroundWindow() == g_victim ? L"yes" : L"NO");

    const wchar_t* names[] = { L"0 ShowWindow", L"1 SetForegroundWindow", L"2 AttachThreadInput", L"3 fake Alt",
                               L"4 SwitchToThisWindow", L"5 TOPMOST", L"", L"7 minimize/restore" };
    const int techs[] = { 0, 1, 2, 3, 4, 5, 7 };
    // ablation: "cbtonly" = hook mode without the undocumented z-order fix (only the documented HCBT_ACTIVATE veto)
    bool cbtOnly = argc >= 4 && !wcscmp(argv[3], L"cbtonly");
    if (cbtOnly) wprintf(L"ablation: CBT only, no z-order fix\n");
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    struct Row { int number; const wchar_t* mode; const wchar_t* name; bool stole; bool hooked; };
    std::vector<Row> rows;
    int number = 0;
    for (int mode = 0; mode < 2; ++mode)
        for (int n : techs) {
            ++number;
            TakeBack();
            setVictim(mode ? g_victim : nullptr);
            g_stole = false;
            g_trial = number;
            STARTUPINFOW si{ sizeof(si) }; PROCESS_INFORMATION pi{};
            std::wstring cmd = L"\"" + std::wstring(self) + L"\" --thief " + std::to_wstring(n) + L" " + std::to_wstring(number);
            if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
                continue;
            HHOOK h1 = nullptr, h2 = nullptr;
            if (mode) {   // hook as soon as the thief thread is GUI
                ULONGLONG t0 = GetTickCount64();
                while (!(h1 = SetWindowsHookExW(WH_CBT, cbt, dll, pi.dwThreadId)) && GetTickCount64() - t0 < 1000) {}
                if (h1 && !cbtOnly) h2 = SetWindowsHookExW(WH_CALLWNDPROC, cwp, dll, pi.dwThreadId);
            }
            Pump(4800);   // thief: 1.5 s wait + 2.5 s shown
            g_trial = -1;
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 0);   // only our own child
            if (h1) UnhookWindowsHookEx(h1);
            if (h2) UnhookWindowsHookEx(h2);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            rows.push_back({ number, mode ? L"HOOK" : L"none", names[n], g_stole, mode == 0 || (h1 && (h2 || cbtOnly)) });
        }
    g_stopCapture = true;
    WaitForSingleObject(cap, 2000);
    setVictim(nullptr);
    UnhookWinEvent(hk);
    DestroyWindow(g_victim);

    wprintf(L"\nframes captured in total: %d (0 = capture did not work, use the human check)\n\n", g_framesSeen);
    wprintf(L"%-3s | %-5s | %-22s | %-6s | %-5s | %s\n", L"#", L"mode", L"thief", L"hooked", L"stole", L"frames visible");
    for (auto& r : rows)
        wprintf(L"%-3d | %-5s | %-22s | %-6s | %-5s | %d\n", r.number, r.mode, r.name, r.hooked ? L"yes" : L"NO",
                r.stole ? L"YES" : L"no", g_frames[r.number]);
    wprintf(L"\nFocusGuard: %s\n", Pipe(L"RESUME").c_str());
    return 0;
}
