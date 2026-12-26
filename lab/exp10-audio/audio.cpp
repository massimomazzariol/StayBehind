// exp10: does src/tray/audio.cpp really colour the taskbar button of a program that plays, and take the colour away?
// Opens a small window of its own, plays a soft tone (very quiet, louder, then jumping between the two) and counts the yellow
// pixels of the taskbar, then follows the light over its own icon while the tone jumps. Also prints the CPU used. Needs an
// unlocked screen. Exit code 0 = line and light came and went, and the light pulsed without sudden changes.
#include "../../src/tray/audio.cpp"
#include <mmsystem.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atlimage.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "winmm.lib")

static const DWORD kPlayMs = 4000, kSettleMs = 1500, kCpuMs = 10000;
static const int kRate = 48000, kToneHz = 220, kQuiet = 130, kLouder = 1000;   // of 32767; kQuiet is just above kSilence
static const int kJumpsPerSecond = 4, kQuietSeconds = 6, kLouderSeconds = 4, kSeconds = 26;
static const int kMinPixels = 20;
static const DWORD kWatchLightMs = 4000, kSampleMs = 33, kTraceMs = 9000;
static const double kMinPulse = 5, kMaxJump = 0.35;   // light: difference red - blue, mean of the button; largest change between two samples, part of the pulse   // Windows 11 draws a thin line under the icon (about 45 px here), in the lowest quarter of the bar

static void Pump(DWORD ms)   // the window answers while we wait
{
    for (const ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(10)) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    }
}

static ULONGLONG CpuMs(DWORD pid)   // 0 = not readable
{
    FILETIME a, b, k{}, u{};
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) { GetProcessTimes(p, &a, &b, &k, &u); CloseHandle(p); }
    auto ms = [](FILETIME f) { return (static_cast<ULONGLONG>(f.dwHighDateTime) << 32 | f.dwLowDateTime) / 10000; };
    return ms(k) + ms(u);
}

static int Yellow(const std::wstring& png)   // -1 = the screen cannot be read; png: where to save what was seen, empty = nowhere
{
    RECT r{};
    HWND bar = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!bar || !GetWindowRect(bar, &r)) return -1;
    const int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
    DWORD* px = nullptr;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0);
    int n = -1;
    if (b) {
        HGDIOBJ old = SelectObject(dc, b);
        if (BitBlt(dc, 0, 0, w, h, screen, r.left, r.top, SRCCOPY)) {
            GdiFlush();
            n = static_cast<int>(std::count_if(px + w * (h - h / 4), px + w * h, [](DWORD p) {
                const int red = p >> 16 & 255, green = p >> 8 & 255, blue = p & 255;
                return red > 130 && green > 100 && blue < 90 && red - blue > 80 && abs(red - green) < 90;
            }));
        }
        SelectObject(dc, old);
        if (n >= 0 && !png.empty()) { CImage i; i.Attach(b); i.Save(png.c_str()); i.Detach(); }
        DeleteObject(b);
    }
    DeleteDC(dc); ReleaseDC(nullptr, screen);
    return n;
}

static double Light(const RECT& r)   // how yellow the button is
{
    const int w = r.right - r.left, h = r.bottom - r.top;
    BITMAPINFO bi{}; bi.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
    DWORD* px = nullptr; double sum = 0;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    if (HBITMAP b = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&px), nullptr, 0)) {
        HGDIOBJ old = SelectObject(dc, b);
        BitBlt(dc, 0, 0, w, h, screen, r.left, r.top, SRCCOPY); GdiFlush();
        for (int i = 0; i < w * h; ++i) sum += static_cast<int>(px[i] >> 16 & 255) - static_cast<int>(px[i] & 255);
        SelectObject(dc, old); DeleteObject(b);
    }
    DeleteDC(dc); ReleaseDC(nullptr, screen);
    return sum / (w * h);
}

static int Trace()   // the levels of what is playing now, one line per program, a number (thousandths) every kSampleMs
{
    ComPtr<IMMDeviceEnumerator> devices; ComPtr<IMMDevice> d; ComPtr<IAudioEndpointVolume> volume; float master = -1;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)))) return 2;
    if (SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &d)) &&
        SUCCEEDED(d->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(volume.GetAddressOf()))))
        volume->GetMasterVolumeLevelScalar(&master);
    printf("Windows volume %.2f, animations %s\n", master, Animations() ? "on" : "off");
    const Procs procs = Processes();
    LPWSTR chosen = nullptr; if (d) d->GetId(&chosen);
    ComPtr<IMMDeviceCollection> outputs; UINT n = 0;
    if (SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &outputs))) outputs->GetCount(&n);
    for (UINT i = 0; i < n; ++i) {   // every output: name, volume, mute, and the programs that opened it
        ComPtr<IMMDevice> o; ComPtr<IPropertyStore> props; ComPtr<IAudioEndpointVolume> v; ComPtr<IAudioSessionManager2> m; ComPtr<IAudioSessionEnumerator> e;
        LPWSTR id = nullptr; PROPVARIANT name; PropVariantInit(&name); float level = -1; BOOL mute = FALSE; int count = 0;
        if (FAILED(outputs->Item(i, &o))) continue;
        o->GetId(&id);
        if (SUCCEEDED(o->OpenPropertyStore(STGM_READ, &props))) props->GetValue(PKEY_Device_FriendlyName, &name);
        if (SUCCEEDED(o->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(v.GetAddressOf())))) { v->GetMasterVolumeLevelScalar(&level); v->GetMute(&mute); }
        wprintf(L"output%ls: %ls, volume %.2f%ls\n", id && chosen && !wcscmp(id, chosen) ? L" (default)" : L"", name.vt == VT_LPWSTR ? name.pwszVal : L"?", level, mute ? L", MUTED" : L"");
        if (SUCCEEDED(o->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(m.GetAddressOf()))) && SUCCEEDED(m->GetSessionEnumerator(&e))) e->GetCount(&count);
        for (int k = 0; k < count; ++k) {
            ComPtr<IAudioSessionControl> c; ComPtr<IAudioSessionControl2> c2; ComPtr<ISimpleAudioVolume> sv;
            DWORD pid = 0; float own = -1; BOOL off = FALSE; AudioSessionState state = AudioSessionStateInactive;
            if (FAILED(e->GetSession(k, &c)) || FAILED(c.As(&c2)) || FAILED(c.As(&sv))) continue;
            c2->GetProcessId(&pid); c->GetState(&state); sv->GetMasterVolume(&own); sv->GetMute(&off);
            auto it = procs.find(pid);
            wprintf(L"    %ls: volume %.2f%ls, %ls\n", it == procs.end() ? L"(ended)" : it->second.exe.c_str(), own, off ? L", MUTED" : L"", state == AudioSessionStateActive ? L"open" : L"not playing");
        }
        PropVariantClear(&name); CoTaskMemFree(id);
    }
    CoTaskMemFree(chosen);
    const std::vector<Sound> sounds = Playing(devices.Get());
    std::vector<std::vector<int>> seen(sounds.size());
    for (DWORD t = 0; t < kTraceMs; t += kSampleMs, Pump(kSampleMs))
        for (size_t i = 0; i < sounds.size(); ++i) seen[i].push_back(static_cast<int>(1000 * Peak(sounds[i].meter)));
    for (size_t i = 0; i < sounds.size(); ++i) {
        auto it = procs.find(sounds[i].pid);
        wprintf(L"%ls:", it == procs.end() ? L"?" : it->second.exe.c_str());
        Line line; std::vector<float> light; float real = 0, jump = 0;
        for (int v : seen[i]) {
            printf(" %d", v);
            real += v / 1000.0f * sounds[i].master / seen[i].size();
            light.push_back(Pulse(line, v / 1000.0f));
        }
        light.erase(light.begin(), light.begin() + light.size() / 3);   // the start is not the steady state
        for (size_t k = 1; k < light.size(); ++k) jump = (std::max)(jump, std::fabs(light[k] - light[k - 1]));
        std::sort(light.begin(), light.end());
        printf("\n  -> line %.0f%%, light: 5%% of the time below %.2f, 5%% above %.2f, largest change %.2f\n", 100 * real, light[light.size() / 20], light[light.size() * 19 / 20], jump);
    }
    return 0;
}

int wmain(int argc, wchar_t** argv)   // [folder]: also saves the taskbar there, before / during / after; "trace": see Trace()
{
    if (argc > 1 && !wcscmp(argv[1], L"trace")) { CoInitializeEx(nullptr, COINIT_MULTITHREADED); return Trace(); }
    auto shot = [&](const wchar_t* name) { return Yellow(argc > 1 ? std::wstring(argv[1]) + L"\\" + name : std::wstring()); };
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HWND wnd = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"StayBehind sound check", WS_OVERLAPPEDWINDOW, 40, 40, 320, 120,
                               nullptr, nullptr, nullptr, nullptr);
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    std::vector<short> tone(static_cast<size_t>(kRate) * kSeconds);
    for (size_t i = 0; i < tone.size(); ++i) {
        const size_t s = i / kRate;
        const bool louder = s >= kQuietSeconds && (s < kQuietSeconds + kLouderSeconds || i * kJumpsPerSecond / kRate % 2);
        tone[i] = static_cast<short>((louder ? kLouder : kQuiet) * sin(6.283185 * kToneHz * i / kRate));
    }
    WAVEFORMATEX f{ WAVE_FORMAT_PCM, 1, kRate, kRate * 2, 2, 16, 0 };
    HWAVEOUT out = nullptr;
    WAVEHDR head{}; head.lpData = reinterpret_cast<LPSTR>(tone.data()); head.dwBufferLength = static_cast<DWORD>(tone.size() * sizeof(short));
    if (waveOutOpen(&out, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { printf("no sound output\n"); return 2; }
    waveOutPrepareHeader(out, &head, sizeof(head));
    waveOutWrite(out, &head, sizeof(head));
    Pump(kSettleMs);
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)))) return 2;
    const Procs procs = Processes();
    const std::vector<Sound> playing = Playing(devices.Get());
    for (const auto& [pid, meter, master] : playing) {
        if (Peak(meter) < kSilence) continue;
        auto it = procs.find(pid);
        wprintf(L"plays: %ls, has a taskbar window: %ls\n", it == procs.end() ? L"?" : it->second.exe.c_str(), WindowOf(pid, procs, {}) ? L"yes" : L"no");
    }
    if (playing.empty()) printf("nothing is playing\n");
    DWORD shell = 0; GetWindowThreadProcessId(FindWindowW(L"Shell_TrayWnd", nullptr), &shell);
    auto cpu = [&](const char* when) {
        const ULONGLONG own = CpuMs(GetCurrentProcessId()), explorer = CpuMs(shell);
        Pump(kCpuMs);
        printf("CPU %s, in %lu ms: this program %llu ms, Explorer %llu ms\n", when, kCpuMs, CpuMs(GetCurrentProcessId()) - own, CpuMs(shell) - explorer);
    };
    Glow mine(wnd); mine.Look(GetTickCount64());   // only to know where our button is
    if (IsRectEmpty(&mine.at)) { printf("our taskbar button was not found\n"); return 2; }
    const double dark = Light(mine.at);
    const int before = shot(L"before.png");
    AudioStart([] { return false; });
    Pump(kPlayMs);
    const int quiet = shot(L"quiet.png");
    Pump(kPlayMs);
    const int louder = shot(L"louder.png");
    double low = 1e9, high = -1e9, jump = 0, last = Light(mine.at);
    for (DWORD t = 0; t < kWatchLightMs; t += kSampleMs) {
        Pump(kSampleMs);
        const double l = Light(mine.at);
        low = (std::min)(low, l); high = (std::max)(high, l); jump = (std::max)(jump, fabs(l - last)); last = l;
    }
    cpu("light moving");
    AudioStop();
    Pump(kSettleMs);
    const int after = shot(L"after.png");
    const double gone = Light(mine.at);
    printf("light: before %.1f, pulsing %.1f to %.1f, largest change between two samples %.1f, after %.1f\n", dark, low, high, jump, gone);
    cpu("option off");
    printf("yellow pixels: before %d, quiet %d, louder %d, after %d; thread ended: %s\n", before, quiet, louder, after, g_thread ? "NO" : "yes");
    waveOutReset(out); waveOutUnprepareHeader(out, &head, sizeof(head)); waveOutClose(out);
    DestroyWindow(wnd);
    return before >= 0 && louder - before >= kMinPixels && louder - after >= kMinPixels && low > dark && high - low >= kMinPulse &&
           jump <= kMaxJump * (high - low) && fabs(gone - dark) < kMinPulse && !g_thread ? 0 : 1;
}
